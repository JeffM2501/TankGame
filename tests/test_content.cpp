// Content by hash: the server's package and manifest, the client cache,
// downloading over a lossy link at a limited rate, and the ways a download or
// a request can go wrong.

#include "core/Paths.h"
#include "game/ClientSession.h"
#include "game/ClientSettings.h"
#include "game/Content.h"
#include "game/ControlsHelp.h"
#include "game/Protocol.h"
#include "game/ServerRoom.h"
#include "net/Net.h"
#include "sim/Defs.h"
#include "sim/MapBinary.h"

#include <doctest/doctest.h>

#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>

using namespace tg;
using namespace tg::game;

namespace
{

struct Data
{
    std::filesystem::path dataDir;
    sim::Defs defs;
    sim::CompiledMap map;
    std::shared_ptr<const ContentPackage> package;
    ContentHash contentHash;
};

const Data& GetData()
{
    static const Data d = []
    {
        Data out;
        const auto dir = FindDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        out.dataDir = *dir;
        std::string error;
        auto defs = sim::LoadDefs(out.dataDir, &error);
        REQUIRE_MESSAGE(defs, error);
        out.defs = std::move(*defs);
        const auto file = out.dataDir / "maps" / "proving_ground.json";
        auto compiled = sim::CompileMapFile(file, &error);
        REQUIRE_MESSAGE(compiled, error);
        out.map = std::move(*compiled);
        auto package = BuildContentPackage(out.map, "proving_ground", sim::ModelDirForMap(file), &error);
        REQUIRE_MESSAGE(package, error);
        out.package = std::make_shared<const ContentPackage>(std::move(*package));
        out.contentHash = *HashGameContent(out.dataDir, out.defs, out.map);
        return out;
    }();
    return d;
}

// A fresh, empty cache folder for one test.
std::filesystem::path FreshCache(const std::string& name)
{
    const auto dir = std::filesystem::temp_directory_path() / ("tankgame_test_cache_" + name);
    std::filesystem::remove_all(dir);
    return dir;
}

// Delays packets; drops unreliable ones (reliable ones are never lost, as with ENet).
class FakeLink
{
public:
    FakeLink(int delayTicks, int lossPercent) : m_delay(delayTicks), m_loss(lossPercent)
    {
    }

    void Send(int now, std::vector<std::uint8_t> bytes, bool reliable)
    {
        m_rng = m_rng * 1664525u + 1013904223u;
        if (!reliable && static_cast<int>((m_rng >> 8) % 100) < m_loss)
        {
            ++dropped;
            return;
        }
        m_queue.push_back({now + m_delay, std::move(bytes)});
    }

    template <class Fn>
    void Deliver(int now, Fn&& fn)
    {
        while (!m_queue.empty() && m_queue.front().first <= now)
        {
            fn(m_queue.front().second);
            m_queue.pop_front();
        }
    }

    int dropped = 0;

private:
    int m_delay;
    int m_loss;
    std::uint32_t m_rng = 4242;
    std::deque<std::pair<int, std::vector<std::uint8_t>>> m_queue;
};

net::Hello MakeHello(const std::string& name = "loader")
{
    net::Hello h;
    h.protocolVersion = net::PROTOCOL_VERSION;
    h.playerName = name;
    h.loadout = {"medium", "blaster", "", {}, ""};
    return h;
}

RoomConfig GetRoomConfig()
{
    RoomConfig config;
    config.mapName = "proving_ground";
    config.contentHash = GetData().contentHash;
    config.content = GetData().package;
    return config;
}

ContentDownload::LocalSource NothingLocal()
{
    return [](const net::ManifestEntry&) -> std::optional<std::vector<std::uint8_t>>
    {
        return std::nullopt;
    };
}

// The chunks of one manifest entry, as a server sends them.
std::vector<net::ContentChunk> ChunksOf(std::uint16_t entry)
{
    const auto& file = GetData().package->files[entry];
    std::vector<net::ContentChunk> chunks;
    for (std::size_t offset = 0; offset < file.size(); offset += net::CONTENT_CHUNK_BYTES)
    {
        net::ContentChunk c;
        c.entry = entry;
        c.offset = offset;
        const std::size_t n = std::min(net::CONTENT_CHUNK_BYTES, file.size() - offset);
        c.data.assign(file.begin() + static_cast<std::ptrdiff_t>(offset),
                      file.begin() + static_cast<std::ptrdiff_t>(offset + n));
        chunks.push_back(std::move(c));
    }
    return chunks;
}

std::optional<net::Reject> RejectIn(const std::vector<OutgoingPacket>& packets)
{
    for (const auto& p : packets)
    {
        if (const auto r = net::DecodeReject(p.bytes))
        {
            return r;
        }
    }
    return std::nullopt;
}

} // namespace

TEST_CASE("The server's content package lists the map and its models")
{
    const Data& d = GetData();
    const ContentPackage& p = *d.package;
    REQUIRE(p.manifest.size() == 1 + d.map.map.assets.size());
    CHECK(p.manifest[0].kind == net::ManifestEntry::Kind::MAP);
    CHECK(p.manifest[0].name == "proving_ground");
    CHECK(p.manifest[0].hash == d.map.hash);
    CHECK(p.files[0] == d.map.bytes);
    for (std::size_t i = 1; i < p.manifest.size(); ++i)
    {
        CHECK(p.manifest[i].kind == net::ManifestEntry::Kind::MODEL);
        CHECK(p.manifest[i].name == d.map.map.assets[i - 1].name);
        CHECK(p.files[i].size() == p.manifest[i].size);
        CHECK(HashBytes(p.files[i]) == p.manifest[i].hash);
    }
    CHECK(CheckManifest(p.manifest).empty());

    // A model file that isn't the one the map was compiled with stops the server.
    auto stale = d.map;
    stale.map.assets[0].hash.bytes[0] ^= 1;
    std::string error;
    CHECK_FALSE(BuildContentPackage(stale, "proving_ground", d.dataDir / "models", &error));
    CHECK(error.find("not the one the map was compiled with") != std::string::npos);

    // Manifests a client won't accept.
    auto bad = p.manifest;
    CHECK_FALSE(CheckManifest({}).empty());
    std::swap(bad[0], bad[1]);
    CHECK_FALSE(CheckManifest(bad).empty()); // map not first
    bad = p.manifest;
    bad[1].kind = net::ManifestEntry::Kind::MAP;
    CHECK_FALSE(CheckManifest(bad).empty()); // two maps
    bad = p.manifest;
    bad[1].name = "../../secrets";
    CHECK_FALSE(CheckManifest(bad).empty());
    bad = p.manifest;
    bad[2].name = bad[1].name;
    CHECK_FALSE(CheckManifest(bad).empty()); // twice
    bad = p.manifest;
    bad[1].size = net::MAX_CONTENT_FILE_BYTES + 1;
    CHECK(CheckManifest(bad).find("too large") != std::string::npos);
    bad = p.manifest;
    for (std::size_t i = 1; i < bad.size(); ++i)
    {
        bad[i].size = net::MAX_CONTENT_FILE_BYTES;
    }
    CHECK(CheckManifest(bad).find("content is too large") != std::string::npos);
}

TEST_CASE("A client downloads what it lacks over a lossy link, at the server's rate")
{
    const Data& d = GetData();
    RoomConfig config = GetRoomConfig();
    // Slow, so the download spans about four seconds, whatever the shipped props weigh.
    config.contentBytesPerSecond =
        std::max<std::uint32_t>(32 * 1024, static_cast<std::uint32_t>(d.package->TotalBytes() / 4));
    ServerRoom room(d.defs, d.map.map, config);
    ClientSession client(d.defs, MakeHello());
    const ContentCache cache(FreshCache("download"));
    std::unique_ptr<ContentDownload> download;

    FakeLink up(5, 10);
    FakeLink down(5, 10);
    constexpr std::uint32_t CLIENT_ID = 4;
    room.OnConnect(CLIENT_ID);
    up.Send(0, client.HelloPacket(), true);

    int welcomedAt = -1, downloadedAt = -1, joinedAt = -1;
    std::uint64_t contentBytes = 0;
    std::deque<std::pair<int, std::size_t>> recent; // (tick, content bytes) over the last second
    std::size_t worstSecond = 0;
    for (int now = 0; now < 60 * 10 && joinedAt < 0; ++now)
    {
        up.Deliver(now,
                   [&](const auto& bytes)
                   {
                       room.OnPacket(CLIENT_ID, bytes);
                   });
        down.Deliver(now,
                     [&](const auto& bytes)
                     {
                         if (!download || !download->OnPacket(bytes))
                         {
                             client.OnPacket(bytes);
                         }
                     });

        if (client.GetState() == ClientSession::State::WELCOMED && !download)
        {
            welcomedAt = now;
            CHECK(client.GetWelcome().manifest == d.package->manifest);
            download = std::make_unique<ContentDownload>(client.GetWelcome().manifest, NothingLocal(), &cache);
            const auto request = download->begin();
            REQUIRE(request);
            REQUIRE_FALSE(request->empty());
            CHECK(download->FilesToDownload() == d.package->manifest.size());
            CHECK(download->BytesToDownload() == d.package->TotalBytes());
            up.Send(now, *request, true);
            CHECK(room.GetWorld().Tanks().empty()); // no tank while loading
        }
        if (download && download->Done() && downloadedAt < 0)
        {
            downloadedAt = now;
            REQUIRE_FALSE(download->Failed());
            CHECK(download->Progress() == 1.0f);
            std::string error;
            const auto map = sim::LoadCompiledMap(download->File(0), &error);
            REQUIRE_MESSAGE(map, error);
            CHECK(HashGameContent(d.dataDir, d.defs, *map) == client.GetWelcome().contentHash);
            CHECK(room.GetWorld().Tanks().empty());
            up.Send(now, client.Start(map->map), true);
        }
        if (client.GetState() == ClientSession::State::PLAYING)
        {
            joinedAt = now;
        }
        REQUIRE_FALSE((download && download->Failed()));

        room.Tick();
        std::size_t thisTick = 0;
        for (auto& packet : room.TakeOutgoing())
        {
            if (net::PeekType(packet.bytes) == net::MessageType::CONTENT_CHUNK)
            {
                CHECK(packet.reliable);
                thisTick += packet.bytes.size();
            }
            const bool loading = client.GetState() == ClientSession::State::CONNECTING ||
                                 client.GetState() == ClientSession::State::WELCOMED;
            const bool snapshot = PeekSnapshotHeader(packet.bytes).has_value();
            CHECK_FALSE((loading && snapshot)); // nothing to see while loading
            down.Send(now, std::move(packet.bytes), packet.reliable);
        }
        contentBytes += thisTick;
        recent.emplace_back(now, thisTick);
        while (recent.front().first <= now - 60)
        {
            recent.pop_front();
        }
        std::size_t second = 0;
        for (const auto& [tick, bytes] : recent)
        {
            second += bytes;
        }
        worstSecond = std::max(worstSecond, second);
    }

    REQUIRE(joinedAt > 0);
    MESSAGE("welcomed at tick ", welcomedAt, ", downloaded ", contentBytes, " bytes by tick ", downloadedAt,
            ", joined at tick ", joinedAt, "; worst second ", worstSecond, " bytes");
    CHECK(download->BytesDownloaded() == d.package->TotalBytes());
    // The rate limit: a second's worth plus a small burst and the message framing.
    CHECK(worstSecond <= config.contentBytesPerSecond + 4 * net::CONTENT_CHUNK_BYTES + 1024);
    CHECK(downloadedAt - welcomedAt >=
          60 * static_cast<int>(d.package->TotalBytes() / config.contentBytesPerSecond) - 60);
    REQUIRE(room.GetWorld().Tanks().size() == 1);
    CHECK(client.LocalTankId() == room.GetWorld().Tanks()[0].id);
    CHECK(room.TankOf(CLIENT_ID) == client.LocalTankId());

    // Everything is cached now: the next visit downloads nothing.
    ContentDownload again(d.package->manifest, NothingLocal(), &cache);
    const auto request = again.begin();
    REQUIRE(request);
    CHECK(request->empty());
    CHECK(again.Done());
    CHECK(again.File(0) == d.map.bytes);
    REQUIRE(again.GetModel("props/tower"));
    CHECK(*again.GetModel("props/tower") == d.package->files[1 + 5]); // props/tower is the last model
    std::filesystem::remove_all(cache.Dir());
}

TEST_CASE("Own data that stands in for the server's file counts, though its hash differs")
{
    const Data& d = GetData();
    const auto local = [](const net::ManifestEntry&) -> std::optional<std::vector<std::uint8_t>>
    {
        return std::vector<std::uint8_t>{1, 2, 3};
    };
    const auto crate = [](const net::ManifestEntry& e)
    {
        return e.name == "props/crate";
    };
    ContentDownload download(d.package->manifest, local, nullptr, crate);
    const auto request = download.begin();
    REQUIRE(request);
    const auto decoded = net::DecodeContentRequest(*request);
    REQUIRE(decoded);
    CHECK(decoded->entries.size() == d.package->manifest.size() - 1); // all the others are asked for
    for (const std::uint16_t i : decoded->entries)
    {
        CHECK(d.package->manifest[i].name != "props/crate");
    }
}

TEST_CASE("Own data counts only when it is exactly the server's")
{
    const Data& d = GetData();
    // A local source with the real files, except one model edited.
    const auto local = [&](const net::ManifestEntry& e) -> std::optional<std::vector<std::uint8_t>>
    {
        if (e.kind == net::ManifestEntry::Kind::MAP)
        {
            return sim::CompileMapFile(d.dataDir / "maps" / (e.name + ".json"))->bytes;
        }
        std::ifstream in(sim::ModelFile(d.dataDir / "models", e.name), std::ios::binary);
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (e.name == "props/crate")
        {
            bytes.back() ^= 1;
        }
        return bytes;
    };
    ContentDownload download(d.package->manifest, local, nullptr);
    const auto request = download.begin();
    REQUIRE(request);
    const auto decoded = net::DecodeContentRequest(*request);
    REQUIRE(decoded);
    REQUIRE(decoded->entries.size() == 1);
    const std::uint16_t crate = decoded->entries[0];
    CHECK(d.package->manifest[crate].name == "props/crate");
    CHECK(download.BytesToDownload() == d.package->manifest[crate].size);
    CHECK_FALSE(download.Done());
    for (const auto& chunk : ChunksOf(crate))
    {
        CHECK(download.OnPacket(net::Encode(chunk)));
    }
    CHECK(download.Done());
    CHECK(*download.GetModel("props/crate") == d.package->files[crate]);
    CHECK_FALSE(download.OnPacket(net::Encode(net::Ready{}))); // not content: the caller passes it on
}

TEST_CASE("Corrupt, oversized and unexpected downloads fail")
{
    const Data& d = GetData();
    const auto start = [&](const ContentCache* cache)
    {
        auto download = std::make_unique<ContentDownload>(d.package->manifest, NothingLocal(), cache);
        REQUIRE(download->begin());
        return download;
    };

    SUBCASE("a corrupt file is not accepted or cached")
    {
        const ContentCache cache(FreshCache("corrupt"));
        auto download = start(&cache);
        auto chunks = ChunksOf(0);
        chunks.back().data.back() ^= 0x40;
        for (const auto& c : chunks)
        {
            download->OnPacket(net::Encode(c));
        }
        CHECK(download->Failed());
        CHECK(download->Error().find("corrupt") != std::string::npos);
        CHECK_FALSE(cache.Read(d.package->manifest[0]));
        std::filesystem::remove_all(cache.Dir());
    }
    SUBCASE("more bytes than the manifest says")
    {
        auto download = start(nullptr);
        auto chunks = ChunksOf(0);
        chunks.back().data.push_back(0);
        for (const auto& c : chunks)
        {
            download->OnPacket(net::Encode(c));
        }
        CHECK(download->Failed());
        CHECK(download->Error().find("more bytes") != std::string::npos);
    }
    SUBCASE("out of order")
    {
        auto download = start(nullptr);
        auto chunks = ChunksOf(0);
        REQUIRE(chunks.size() == 1);
        chunks[0].offset = 1;
        download->OnPacket(net::Encode(chunks[0]));
        CHECK(download->Error().find("out of order") != std::string::npos);
    }
    SUBCASE("an entry not requested, or not next")
    {
        auto download = start(nullptr);
        download->OnPacket(net::Encode(ChunksOf(2)[0])); // entry 0 comes first
        CHECK(download->Error().find("not requested") != std::string::npos);
    }
    SUBCASE("a malformed chunk")
    {
        auto download = start(nullptr);
        auto bytes = net::Encode(ChunksOf(0)[0]);
        bytes.pop_back();
        download->OnPacket(bytes);
        CHECK(download->Error().find("malformed") != std::string::npos);
    }
    SUBCASE("a manifest over the limits is refused before anything downloads")
    {
        auto manifest = d.package->manifest;
        manifest[1].size = net::MAX_CONTENT_FILE_BYTES + 1;
        ContentDownload download(manifest, NothingLocal(), nullptr);
        CHECK_FALSE(download.begin());
        CHECK(download.Failed());
        CHECK(download.Error().find("too large") != std::string::npos);
    }
    SUBCASE("a damaged cache file is a miss, and is removed")
    {
        const ContentCache cache(FreshCache("damaged"));
        const auto& entry = d.package->manifest[1];
        REQUIRE(cache.Store(entry, d.package->files[1]));
        CHECK(cache.Read(entry) == d.package->files[1]);
        {
            std::ofstream out(cache.PathOf(entry), std::ios::binary | std::ios::trunc);
            out << "not a model";
        }
        CHECK_FALSE(cache.Read(entry));
        CHECK_FALSE(std::filesystem::exists(cache.PathOf(entry)));
        std::filesystem::remove_all(cache.Dir());
    }
    // Chunks too big for the wire format don't decode at all.
    net::ContentChunk huge;
    huge.data.resize(net::CONTENT_CHUNK_BYTES + 1);
    CHECK_FALSE(net::DecodeContentChunk(net::Encode(huge)));
}

TEST_CASE("The server refuses bad content requests and clients that never load")
{
    const Data& d = GetData();
    const auto welcomed = [&](ServerRoom& room, std::uint32_t id)
    {
        ClientSession client(d.defs, MakeHello());
        room.OnConnect(id);
        room.OnPacket(id, client.HelloPacket());
        const auto packets = room.TakeOutgoing();
        REQUIRE(packets.size() == 1);
        REQUIRE(net::DecodeWelcome(packets[0].bytes));
    };

    SUBCASE("an entry that isn't in the manifest")
    {
        ServerRoom room(d.defs, d.map.map, GetRoomConfig());
        welcomed(room, 1);
        room.OnPacket(1, net::Encode(net::ContentRequest{{static_cast<std::uint16_t>(d.package->manifest.size())}}));
        const auto packets = room.TakeOutgoing();
        const auto reject = RejectIn(packets);
        REQUIRE(reject);
        CHECK(reject->reason.find("isn't in the manifest") != std::string::npos);
        CHECK(packets.back().disconnectAfter);
    }
    SUBCASE("asking for everything again and again")
    {
        RoomConfig config = GetRoomConfig();
        config.contentBytesPerSecond = 100 * 1024 * 1024; // send it all at once
        ServerRoom room(d.defs, d.map.map, config);
        welcomed(room, 1);
        std::vector<std::uint16_t> all;
        for (std::size_t i = 0; i < d.package->manifest.size(); ++i)
        {
            all.push_back(static_cast<std::uint16_t>(i));
        }
        std::optional<net::Reject> reject;
        for (int i = 0; i < 4 && !reject; ++i)
        {
            room.OnPacket(1, net::Encode(net::ContentRequest{all}));
            for (int t = 0; t < 2; ++t)
            {
                room.Tick();
            }
            reject = RejectIn(room.TakeOutgoing());
        }
        REQUIRE(reject);
        CHECK(reject->reason.find("too many") != std::string::npos);
    }
    SUBCASE("taking too long to load")
    {
        RoomConfig config = GetRoomConfig();
        config.loadTimeout = 1.0f;
        ServerRoom room(d.defs, d.map.map, config);
        welcomed(room, 1);
        CHECK(room.PlayerCount() == 1); // its place is kept while it loads
        std::optional<net::Reject> reject;
        for (int t = 0; t < 70 && !reject; ++t)
        {
            room.Tick();
            reject = RejectIn(room.TakeOutgoing());
        }
        REQUIRE(reject);
        CHECK(reject->reason.find("too long") != std::string::npos);
        CHECK(room.GetWorld().Tanks().empty());
    }
    SUBCASE("content and Ready before the Welcome are ignored; Ready gives one tank")
    {
        ServerRoom room(d.defs, d.map.map, GetRoomConfig());
        room.OnConnect(1);
        room.OnPacket(1, net::Encode(net::ContentRequest{{0}}));
        room.OnPacket(1, net::Encode(net::Ready{}));
        room.Tick();
        CHECK(room.TakeOutgoing().empty());
        CHECK(room.GetWorld().Tanks().empty());
        room.OnConnect(2);
        welcomed(room, 3);
        room.OnPacket(3, net::Encode(net::Ready{}));
        room.OnPacket(3, net::Encode(net::Ready{})); // a second Ready changes nothing
        const auto packets = room.TakeOutgoing();
        REQUIRE(packets.size() == 1);
        const auto joined = net::DecodeJoined(packets[0].bytes);
        REQUIRE(joined);
        CHECK(room.GetWorld().Tanks().size() == 1);
        CHECK(joined->tankId == room.TankOf(3));
    }
}

TEST_CASE("Content messages round-trip")
{
    const net::ContentRequest request{{0, 3, 4096}};
    const auto r = net::DecodeContentRequest(net::Encode(request));
    REQUIRE(r);
    CHECK(r->entries == request.entries);
    net::ContentChunk chunk;
    chunk.entry = 7;
    chunk.offset = 123456789;
    chunk.data = {1, 2, 3, 4};
    const auto c = net::DecodeContentChunk(net::Encode(chunk));
    REQUIRE(c);
    CHECK(c->entry == 7);
    CHECK(c->offset == 123456789);
    CHECK(c->data == chunk.data);
    REQUIRE(net::DecodeReady(net::Encode(net::Ready{})));
    CHECK_FALSE(net::DecodeReady(net::Encode(net::Ready{}))->waitToSpawn);
    CHECK(net::DecodeReady(net::Encode(net::Ready{true}))->waitToSpawn);
    const auto j = net::DecodeJoined(net::Encode(net::Joined{12, 3456}));
    REQUIRE(j);
    CHECK(j->tankId == 12);
    CHECK(j->serverTick == 3456);
    auto padded = net::Encode(net::Ready{});
    padded.push_back(0);
    CHECK_FALSE(net::DecodeReady(padded));
}

TEST_CASE("The list of controls: up in the first match until it is learned, then on its key")
{
    tg::game::ControlsHelp help;
    CHECK_FALSE(help.Open());

    // The first match: gone a moment after driving, aiming and firing, and only then.
    help.StartMatch(false);
    CHECK(help.Open());
    CHECK_FALSE(help.Update(100.0f));
    help.Drove();
    help.Fired();
    help.Aimed(-0.4f);
    CHECK_FALSE(help.HasAimed()); // a nudge isn't aiming
    CHECK_FALSE(help.Update(100.0f));
    help.Aimed(0.4f); // either way counts
    CHECK(help.HasAimed());
    CHECK_FALSE(help.Update(1.0f));
    CHECK(help.Open());
    CHECK(help.Update(2.0f)); // learned
    CHECK_FALSE(help.Open());
    CHECK_FALSE(help.Update(100.0f)); // said once

    // Later: the key alone, and it stays through play.
    help.StartMatch(true);
    CHECK_FALSE(help.Open());
    CHECK_FALSE(help.Toggle());
    CHECK(help.Open());
    help.Drove();
    help.Aimed(9.0f);
    help.Fired();
    CHECK_FALSE(help.HasDriven()); // nothing is ticked off
    CHECK_FALSE(help.Update(100.0f));
    CHECK(help.Open());
    CHECK_FALSE(help.Toggle());
    CHECK_FALSE(help.Open());

    // Putting it away in the first match counts as learned; leaving the match doesn't.
    help.StartMatch(false);
    help.Close();
    CHECK_FALSE(help.Open());
    help.StartMatch(false);
    CHECK(help.Toggle());
    CHECK_FALSE(help.Open());
}

TEST_CASE("Controls: every action has its own keys, and a key does one thing")
{
    using namespace tg::game;
    using enum ControlAction;
    const auto& list = ControlList();
    for (std::size_t i = 0; i < list.size(); ++i)
    {
        CAPTURE(list[i].id);
        CHECK(static_cast<std::size_t>(list[i].action) == i);
        for (const int key : list[i].defaults)
        {
            CHECK((key == NO_INPUT || (IsBindable(key) && Controls().ActionFor(key) == list[i].action)));
        }
    }

    Controls c;
    CHECK(c.ActionFor(MOUSE_INPUT + 1) == FIRE);
    CHECK_FALSE(c.ActionFor(NO_INPUT));
    // W moves from driving to firing; the Up arrow still drives.
    CHECK(c.Bind(FIRE, 1, 26) == FORWARD);
    CHECK(c.ActionFor(26) == FIRE);
    CHECK(c.Keys(FORWARD) == std::array<int, 2>{NO_INPUT, 82});
    // Between an action's own slots it only moves.
    CHECK_FALSE(c.Bind(FIRE, 0, 26));
    CHECK(c.Keys(FIRE) == std::array<int, 2>{26, NO_INPUT});
    // Clearing, and inputs that can't be used.
    CHECK_FALSE(c.Bind(FIRE, 0, NO_INPUT));
    CHECK_FALSE(c.ActionFor(26));
    const Controls before = c;
    for (const int bad : {ESCAPE_INPUT, -1, SCANCODE_INPUTS, MOUSE_INPUT, MOUSE_INPUT + MAX_MOUSE_BUTTON + 1})
    {
        CHECK_FALSE(c.Bind(FIRE, 0, bad));
        CHECK(c == before);
    }
}

TEST_CASE("Client settings remember the name, servers and crosshair")
{
    const auto dir = std::filesystem::temp_directory_path() / "tg_client_settings";
    std::filesystem::remove_all(dir);
    const auto file = dir / "nested" / "settings.json";

    std::string error;
    CHECK(tg::game::LoadClientSettings(file, &error) == tg::game::ClientSettings{}); // missing: the defaults

    tg::game::ClientSettings s;
    s.playerName = "jeffm";
    s.reticleOnHit = false;
    s.reticleDistance = 80.0f;
    s.offlineMap = "twin_bases";
    s.offlineMode = "ctf";
    s.botMap = "twin_bases";
    s.botMode = "ffa";
    s.botSkill = "hard";
    s.botCount = 11;
    s.blockedNames = {"Spammer", "Bot 3"};
    s.hideFiltered = true;
    s.knownServers = {{"example.org:5154", std::string(64, 'a')}, {"127.0.0.1:27650", std::string(64, 'b')}};
    s.centralUrl = "https://central.example.org";
    s.graphicsQuality = "low";
    s.controlsLearned = true;
    s.crashSeen = "client-20261227-141252-1.crash.txt";
    s.effectOverrides = {{"ssao", true}, {"bloom", false}};
    s.masterVolume = 0.5f;
    s.enginesVolume = 0.3f;
    s.mouseSensitivity = 0.65f;
    s.invertMouse = true;
    s.fullscreen = true;
    s.vsync = false;
    s.fieldOfView = 85.0f;
    s.controls.Bind(tg::game::ControlAction::FIRE, 1, 9);                  // F as well as the left button
    s.controls.Bind(tg::game::ControlAction::CHAT, 1, tg::game::NO_INPUT); // only one key
    tg::game::RememberServer(s, "example.org");
    tg::game::RememberServer(s, "127.0.0.1:27650");
    tg::game::RememberServer(s, "example.org"); // back to the top, once
    CHECK(s.recentServers == std::vector<std::string>{"example.org", "127.0.0.1:27650"});
    for (int i = 0; i < 20; ++i)
    {
        tg::game::RememberServer(s, std::format("host{}", i));
    }
    CHECK(s.recentServers.size() == tg::game::MAX_RECENT_SERVERS);
    CHECK(s.recentServers.front() == "host19");

    REQUIRE(tg::game::SaveClientSettings(file, s)); // makes the folders
    CHECK(tg::game::LoadClientSettings(file, &error) == s);

    // An unknown graphics quality falls back to the default (high; medium in a browser).
    {
        std::ofstream out(file, std::ios::trunc);
        out << R"({ "graphicsQuality": "ultra" })";
    }
    CHECK(tg::game::LoadClientSettings(file, &error).graphicsQuality == tg::game::DEFAULT_GRAPHICS_QUALITY);

    // Out-of-range numbers are brought into range.
    {
        std::ofstream out(file, std::ios::trunc);
        out << R"({ "mouseSensitivity": 900, "fieldOfView": 1, "fullscreen": "yes" })";
    }
    CHECK(tg::game::LoadClientSettings(file, &error).mouseSensitivity == tg::game::MAX_MOUSE_SENSITIVITY);
    CHECK(tg::game::LoadClientSettings(file, &error).fieldOfView == tg::game::MIN_FIELD_OF_VIEW);
    CHECK_FALSE(tg::game::LoadClientSettings(file, &error).fullscreen);

    // The match against bots: anything unknown gives the usual one.
    {
        std::ofstream out(file, std::ios::trunc);
        out << R"({ "botMode": "lobby", "botSkill": "training", "botCount": 4000 })";
    }
    CHECK(tg::game::LoadClientSettings(file, &error).botMode == "tdm");
    CHECK(tg::game::LoadClientSettings(file, &error).botSkill == "easy");
    CHECK(tg::game::LoadClientSettings(file, &error).botCount == tg::game::MAX_BOTS);

    // Keys: the file's come first, one input does one thing, and actions the
    // file doesn't name get their usual keys unless those are taken.
    {
        using enum tg::game::ControlAction;
        std::ofstream(file, std::ios::trunc) << R"({ "controls": {
            "forward": [43], "reverse": [43, 41], "turnLeft": "A", "fire": [99999999999, -4],
            "active": [1002, 600], "nonsense": [7] } })";
        const tg::game::Controls c = tg::game::LoadClientSettings(file, &error).controls;
        using Keys = std::array<int, 2>;
        CHECK(c.Keys(FORWARD) == Keys{43, 0});
        CHECK(c.Keys(REVERSE) == Keys{0, 0}); // taken by forward, and Esc can't be used
        CHECK(c.Keys(TURN_LEFT) == Keys{4, 80});
        CHECK(c.Keys(FIRE) == Keys{0, 0});
        CHECK(c.Keys(ACTIVE) == Keys{tg::game::MOUSE_INPUT + 2, 0});
        CHECK(c.Keys(LOADOUT) == Keys{0, 0}); // Tab drives forward now
        CHECK(c.Keys(SCOREBOARD) == Keys{20, 0});
    }

    // A broken file gives the defaults and says why.
    {
        std::ofstream out(file, std::ios::trunc);
        out << "{ not json";
    }
    error.clear();
    CHECK(tg::game::LoadClientSettings(file, &error) == tg::game::ClientSettings{});
    CHECK_FALSE(error.empty());
    std::filesystem::remove_all(dir);
}
