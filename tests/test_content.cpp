// Content by hash: the server's package and manifest, the client cache,
// downloading over a lossy link at a limited rate, and the ways a download or
// a request can go wrong.

#include "core/Paths.h"
#include "game/ClientSession.h"
#include "game/ClientSettings.h"
#include "game/Content.h"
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

namespace {

struct Data {
    std::filesystem::path dataDir;
    sim::Defs defs;
    sim::CompiledMap map;
    std::shared_ptr<const ContentPackage> package;
    ContentHash contentHash;
};

const Data& data()
{
    static const Data d = [] {
        Data out;
        const auto dir = findDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        out.dataDir = *dir;
        std::string error;
        auto defs = sim::loadDefs(out.dataDir, &error);
        REQUIRE_MESSAGE(defs, error);
        out.defs = std::move(*defs);
        const auto file = out.dataDir / "maps" / "proving_ground.json";
        auto compiled = sim::compileMapFile(file, &error);
        REQUIRE_MESSAGE(compiled, error);
        out.map = std::move(*compiled);
        auto package = buildContentPackage(out.map, "proving_ground", sim::modelDirForMap(file), &error);
        REQUIRE_MESSAGE(package, error);
        out.package = std::make_shared<const ContentPackage>(std::move(*package));
        out.contentHash = *hashGameContent(out.dataDir, out.defs, out.map);
        return out;
    }();
    return d;
}

// A fresh, empty cache folder for one test.
std::filesystem::path freshCache(const std::string& name)
{
    const auto dir = std::filesystem::temp_directory_path() / ("tankgame_test_cache_" + name);
    std::filesystem::remove_all(dir);
    return dir;
}

// Delays packets; drops unreliable ones (reliable ones are never lost, as with ENet).
class FakeLink {
public:
    FakeLink(int delayTicks, int lossPercent) : m_delay(delayTicks), m_loss(lossPercent) {}

    void send(int now, std::vector<std::uint8_t> bytes, bool reliable)
    {
        m_rng = m_rng * 1664525u + 1013904223u;
        if (!reliable && static_cast<int>((m_rng >> 8) % 100) < m_loss) {
            ++dropped;
            return;
        }
        m_queue.push_back({now + m_delay, std::move(bytes)});
    }

    template <class Fn>
    void deliver(int now, Fn&& fn)
    {
        while (!m_queue.empty() && m_queue.front().first <= now) {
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

net::Hello hello(const std::string& name = "loader")
{
    net::Hello h;
    h.protocolVersion = net::kProtocolVersion;
    h.playerName = name;
    h.loadout = {"medium", "blaster", "", {}, ""};
    return h;
}

RoomConfig roomConfig()
{
    RoomConfig config;
    config.mapName = "proving_ground";
    config.contentHash = data().contentHash;
    config.content = data().package;
    return config;
}

ContentDownload::LocalSource nothingLocal()
{
    return [](const net::ManifestEntry&) -> std::optional<std::vector<std::uint8_t>> { return std::nullopt; };
}

// The chunks of one manifest entry, as a server sends them.
std::vector<net::ContentChunk> chunksOf(std::uint16_t entry)
{
    const auto& file = data().package->files[entry];
    std::vector<net::ContentChunk> chunks;
    for (std::size_t offset = 0; offset < file.size(); offset += net::kContentChunkBytes) {
        net::ContentChunk c;
        c.entry = entry;
        c.offset = offset;
        const std::size_t n = std::min(net::kContentChunkBytes, file.size() - offset);
        c.data.assign(file.begin() + static_cast<std::ptrdiff_t>(offset),
                      file.begin() + static_cast<std::ptrdiff_t>(offset + n));
        chunks.push_back(std::move(c));
    }
    return chunks;
}

std::optional<net::Reject> rejectIn(const std::vector<OutgoingPacket>& packets)
{
    for (const auto& p : packets)
        if (const auto r = net::decodeReject(p.bytes))
            return r;
    return std::nullopt;
}

} // namespace

TEST_CASE("The server's content package lists the map and its models")
{
    const Data& d = data();
    const ContentPackage& p = *d.package;
    REQUIRE(p.manifest.size() == 1 + d.map.map.assets.size());
    CHECK(p.manifest[0].kind == net::ManifestEntry::Kind::Map);
    CHECK(p.manifest[0].name == "proving_ground");
    CHECK(p.manifest[0].hash == d.map.hash);
    CHECK(p.files[0] == d.map.bytes);
    for (std::size_t i = 1; i < p.manifest.size(); ++i) {
        CHECK(p.manifest[i].kind == net::ManifestEntry::Kind::Model);
        CHECK(p.manifest[i].name == d.map.map.assets[i - 1].name);
        CHECK(p.files[i].size() == p.manifest[i].size);
        CHECK(hashBytes(p.files[i]) == p.manifest[i].hash);
    }
    CHECK(checkManifest(p.manifest).empty());

    // A model file that isn't the one the map was compiled with stops the server.
    auto stale = d.map;
    stale.map.assets[0].hash.bytes[0] ^= 1;
    std::string error;
    CHECK_FALSE(buildContentPackage(stale, "proving_ground", d.dataDir / "models", &error));
    CHECK(error.find("not the one the map was compiled with") != std::string::npos);

    // Manifests a client won't accept.
    auto bad = p.manifest;
    CHECK_FALSE(checkManifest({}).empty());
    std::swap(bad[0], bad[1]);
    CHECK_FALSE(checkManifest(bad).empty()); // map not first
    bad = p.manifest;
    bad[1].kind = net::ManifestEntry::Kind::Map;
    CHECK_FALSE(checkManifest(bad).empty()); // two maps
    bad = p.manifest;
    bad[1].name = "../../secrets";
    CHECK_FALSE(checkManifest(bad).empty());
    bad = p.manifest;
    bad[2].name = bad[1].name;
    CHECK_FALSE(checkManifest(bad).empty()); // twice
    bad = p.manifest;
    bad[1].size = net::kMaxContentFileBytes + 1;
    CHECK(checkManifest(bad).find("too large") != std::string::npos);
    bad = p.manifest;
    for (std::size_t i = 1; i < bad.size(); ++i)
        bad[i].size = net::kMaxContentFileBytes;
    CHECK(checkManifest(bad).find("content is too large") != std::string::npos);
}

TEST_CASE("A client downloads what it lacks over a lossy link, at the server's rate")
{
    const Data& d = data();
    RoomConfig config = roomConfig();
    // Slow, so the download spans about four seconds, whatever the shipped props weigh.
    config.contentBytesPerSecond =
        std::max<std::uint32_t>(32 * 1024, static_cast<std::uint32_t>(d.package->totalBytes() / 4));
    ServerRoom room(d.defs, d.map.map, config);
    ClientSession client(d.defs, hello());
    const ContentCache cache(freshCache("download"));
    std::unique_ptr<ContentDownload> download;

    FakeLink up(5, 10);
    FakeLink down(5, 10);
    constexpr std::uint32_t kClientId = 4;
    room.onConnect(kClientId);
    up.send(0, client.helloPacket(), true);

    int welcomedAt = -1, downloadedAt = -1, joinedAt = -1;
    std::uint64_t contentBytes = 0;
    std::deque<std::pair<int, std::size_t>> recent; // (tick, content bytes) over the last second
    std::size_t worstSecond = 0;
    for (int now = 0; now < 60 * 10 && joinedAt < 0; ++now) {
        up.deliver(now, [&](const auto& bytes) { room.onPacket(kClientId, bytes); });
        down.deliver(now, [&](const auto& bytes) {
            if (!download || !download->onPacket(bytes))
                client.onPacket(bytes);
        });

        if (client.state() == ClientSession::State::Welcomed && !download) {
            welcomedAt = now;
            CHECK(client.welcome().manifest == d.package->manifest);
            download = std::make_unique<ContentDownload>(client.welcome().manifest, nothingLocal(), &cache);
            const auto request = download->begin();
            REQUIRE(request);
            REQUIRE_FALSE(request->empty());
            CHECK(download->filesToDownload() == d.package->manifest.size());
            CHECK(download->bytesToDownload() == d.package->totalBytes());
            up.send(now, *request, true);
            CHECK(room.world().tanks().empty()); // no tank while loading
        }
        if (download && download->done() && downloadedAt < 0) {
            downloadedAt = now;
            REQUIRE_FALSE(download->failed());
            CHECK(download->progress() == 1.0f);
            std::string error;
            const auto map = sim::loadCompiledMap(download->file(0), &error);
            REQUIRE_MESSAGE(map, error);
            CHECK(hashGameContent(d.dataDir, d.defs, *map) == client.welcome().contentHash);
            CHECK(room.world().tanks().empty());
            up.send(now, client.start(map->map), true);
        }
        if (client.state() == ClientSession::State::Playing)
            joinedAt = now;
        REQUIRE_FALSE((download && download->failed()));

        room.tick();
        std::size_t thisTick = 0;
        for (auto& packet : room.takeOutgoing()) {
            if (net::peekType(packet.bytes) == net::MessageType::ContentChunk) {
                CHECK(packet.reliable);
                thisTick += packet.bytes.size();
            }
            const bool loading = client.state() == ClientSession::State::Connecting ||
                                 client.state() == ClientSession::State::Welcomed;
            const bool snapshot = peekSnapshotHeader(packet.bytes).has_value();
            CHECK_FALSE((loading && snapshot)); // nothing to see while loading
            down.send(now, std::move(packet.bytes), packet.reliable);
        }
        contentBytes += thisTick;
        recent.emplace_back(now, thisTick);
        while (recent.front().first <= now - 60)
            recent.pop_front();
        std::size_t second = 0;
        for (const auto& [tick, bytes] : recent)
            second += bytes;
        worstSecond = std::max(worstSecond, second);
    }

    REQUIRE(joinedAt > 0);
    MESSAGE("welcomed at tick ", welcomedAt, ", downloaded ", contentBytes, " bytes by tick ", downloadedAt,
            ", joined at tick ", joinedAt, "; worst second ", worstSecond, " bytes");
    CHECK(download->bytesDownloaded() == d.package->totalBytes());
    // The rate limit: a second's worth plus a small burst and the message framing.
    CHECK(worstSecond <= config.contentBytesPerSecond + 4 * net::kContentChunkBytes + 1024);
    CHECK(downloadedAt - welcomedAt >= 60 * static_cast<int>(d.package->totalBytes() / config.contentBytesPerSecond) - 60);
    REQUIRE(room.world().tanks().size() == 1);
    CHECK(client.localTankId() == room.world().tanks()[0].id);
    CHECK(room.tankOf(kClientId) == client.localTankId());

    // Everything is cached now: the next visit downloads nothing.
    ContentDownload again(d.package->manifest, nothingLocal(), &cache);
    const auto request = again.begin();
    REQUIRE(request);
    CHECK(request->empty());
    CHECK(again.done());
    CHECK(again.file(0) == d.map.bytes);
    REQUIRE(again.model("props/tower"));
    CHECK(*again.model("props/tower") == d.package->files[1 + 5]); // props/tower is the last model
    std::filesystem::remove_all(cache.dir());
}

TEST_CASE("Own data counts only when it is exactly the server's")
{
    const Data& d = data();
    // A local source with the real files, except one model edited.
    const auto local = [&](const net::ManifestEntry& e) -> std::optional<std::vector<std::uint8_t>> {
        if (e.kind == net::ManifestEntry::Kind::Map)
            return sim::compileMapFile(d.dataDir / "maps" / (e.name + ".json"))->bytes;
        std::ifstream in(sim::modelFile(d.dataDir / "models", e.name), std::ios::binary);
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (e.name == "props/crate")
            bytes.back() ^= 1;
        return bytes;
    };
    ContentDownload download(d.package->manifest, local, nullptr);
    const auto request = download.begin();
    REQUIRE(request);
    const auto decoded = net::decodeContentRequest(*request);
    REQUIRE(decoded);
    REQUIRE(decoded->entries.size() == 1);
    const std::uint16_t crate = decoded->entries[0];
    CHECK(d.package->manifest[crate].name == "props/crate");
    CHECK(download.bytesToDownload() == d.package->manifest[crate].size);
    CHECK_FALSE(download.done());
    for (const auto& chunk : chunksOf(crate))
        CHECK(download.onPacket(net::encode(chunk)));
    CHECK(download.done());
    CHECK(*download.model("props/crate") == d.package->files[crate]);
    CHECK_FALSE(download.onPacket(net::encode(net::Ready{}))); // not content: the caller passes it on
}

TEST_CASE("Corrupt, oversized and unexpected downloads fail")
{
    const Data& d = data();
    const auto start = [&](const ContentCache* cache) {
        auto download = std::make_unique<ContentDownload>(d.package->manifest, nothingLocal(), cache);
        REQUIRE(download->begin());
        return download;
    };

    SUBCASE("a corrupt file is not accepted or cached")
    {
        const ContentCache cache(freshCache("corrupt"));
        auto download = start(&cache);
        auto chunks = chunksOf(0);
        chunks.back().data.back() ^= 0x40;
        for (const auto& c : chunks)
            download->onPacket(net::encode(c));
        CHECK(download->failed());
        CHECK(download->error().find("corrupt") != std::string::npos);
        CHECK_FALSE(cache.read(d.package->manifest[0]));
        std::filesystem::remove_all(cache.dir());
    }
    SUBCASE("more bytes than the manifest says")
    {
        auto download = start(nullptr);
        auto chunks = chunksOf(0);
        chunks.back().data.push_back(0);
        for (const auto& c : chunks)
            download->onPacket(net::encode(c));
        CHECK(download->failed());
        CHECK(download->error().find("more bytes") != std::string::npos);
    }
    SUBCASE("out of order")
    {
        auto download = start(nullptr);
        auto chunks = chunksOf(0);
        REQUIRE(chunks.size() == 1);
        chunks[0].offset = 1;
        download->onPacket(net::encode(chunks[0]));
        CHECK(download->error().find("out of order") != std::string::npos);
    }
    SUBCASE("an entry not requested, or not next")
    {
        auto download = start(nullptr);
        download->onPacket(net::encode(chunksOf(2)[0])); // entry 0 comes first
        CHECK(download->error().find("not requested") != std::string::npos);
    }
    SUBCASE("a malformed chunk")
    {
        auto download = start(nullptr);
        auto bytes = net::encode(chunksOf(0)[0]);
        bytes.pop_back();
        download->onPacket(bytes);
        CHECK(download->error().find("malformed") != std::string::npos);
    }
    SUBCASE("a manifest over the limits is refused before anything downloads")
    {
        auto manifest = d.package->manifest;
        manifest[1].size = net::kMaxContentFileBytes + 1;
        ContentDownload download(manifest, nothingLocal(), nullptr);
        CHECK_FALSE(download.begin());
        CHECK(download.failed());
        CHECK(download.error().find("too large") != std::string::npos);
    }
    SUBCASE("a damaged cache file is a miss, and is removed")
    {
        const ContentCache cache(freshCache("damaged"));
        const auto& entry = d.package->manifest[1];
        REQUIRE(cache.store(entry, d.package->files[1]));
        CHECK(cache.read(entry) == d.package->files[1]);
        {
            std::ofstream out(cache.pathOf(entry), std::ios::binary | std::ios::trunc);
            out << "not a model";
        }
        CHECK_FALSE(cache.read(entry));
        CHECK_FALSE(std::filesystem::exists(cache.pathOf(entry)));
        std::filesystem::remove_all(cache.dir());
    }
    // Chunks too big for the wire format don't decode at all.
    net::ContentChunk huge;
    huge.data.resize(net::kContentChunkBytes + 1);
    CHECK_FALSE(net::decodeContentChunk(net::encode(huge)));
}

TEST_CASE("The server refuses bad content requests and clients that never load")
{
    const Data& d = data();
    const auto welcomed = [&](ServerRoom& room, std::uint32_t id) {
        ClientSession client(d.defs, hello());
        room.onConnect(id);
        room.onPacket(id, client.helloPacket());
        const auto packets = room.takeOutgoing();
        REQUIRE(packets.size() == 1);
        REQUIRE(net::decodeWelcome(packets[0].bytes));
    };

    SUBCASE("an entry that isn't in the manifest")
    {
        ServerRoom room(d.defs, d.map.map, roomConfig());
        welcomed(room, 1);
        room.onPacket(1, net::encode(net::ContentRequest{{static_cast<std::uint16_t>(d.package->manifest.size())}}));
        const auto packets = room.takeOutgoing();
        const auto reject = rejectIn(packets);
        REQUIRE(reject);
        CHECK(reject->reason.find("isn't in the manifest") != std::string::npos);
        CHECK(packets.back().disconnectAfter);
    }
    SUBCASE("asking for everything again and again")
    {
        RoomConfig config = roomConfig();
        config.contentBytesPerSecond = 100 * 1024 * 1024; // send it all at once
        ServerRoom room(d.defs, d.map.map, config);
        welcomed(room, 1);
        std::vector<std::uint16_t> all;
        for (std::size_t i = 0; i < d.package->manifest.size(); ++i)
            all.push_back(static_cast<std::uint16_t>(i));
        std::optional<net::Reject> reject;
        for (int i = 0; i < 4 && !reject; ++i) {
            room.onPacket(1, net::encode(net::ContentRequest{all}));
            for (int t = 0; t < 2; ++t)
                room.tick();
            reject = rejectIn(room.takeOutgoing());
        }
        REQUIRE(reject);
        CHECK(reject->reason.find("too many") != std::string::npos);
    }
    SUBCASE("taking too long to load")
    {
        RoomConfig config = roomConfig();
        config.loadTimeout = 1.0f;
        ServerRoom room(d.defs, d.map.map, config);
        welcomed(room, 1);
        CHECK(room.playerCount() == 1); // its place is kept while it loads
        std::optional<net::Reject> reject;
        for (int t = 0; t < 70 && !reject; ++t) {
            room.tick();
            reject = rejectIn(room.takeOutgoing());
        }
        REQUIRE(reject);
        CHECK(reject->reason.find("too long") != std::string::npos);
        CHECK(room.world().tanks().empty());
    }
    SUBCASE("content and Ready before the Welcome are ignored; Ready gives one tank")
    {
        ServerRoom room(d.defs, d.map.map, roomConfig());
        room.onConnect(1);
        room.onPacket(1, net::encode(net::ContentRequest{{0}}));
        room.onPacket(1, net::encode(net::Ready{}));
        room.tick();
        CHECK(room.takeOutgoing().empty());
        CHECK(room.world().tanks().empty());
        room.onConnect(2);
        welcomed(room, 3);
        room.onPacket(3, net::encode(net::Ready{}));
        room.onPacket(3, net::encode(net::Ready{})); // a second Ready changes nothing
        const auto packets = room.takeOutgoing();
        REQUIRE(packets.size() == 1);
        const auto joined = net::decodeJoined(packets[0].bytes);
        REQUIRE(joined);
        CHECK(room.world().tanks().size() == 1);
        CHECK(joined->tankId == room.tankOf(3));
    }
}

TEST_CASE("Content messages round-trip")
{
    const net::ContentRequest request{{0, 3, 4096}};
    const auto r = net::decodeContentRequest(net::encode(request));
    REQUIRE(r);
    CHECK(r->entries == request.entries);
    net::ContentChunk chunk;
    chunk.entry = 7;
    chunk.offset = 123456789;
    chunk.data = {1, 2, 3, 4};
    const auto c = net::decodeContentChunk(net::encode(chunk));
    REQUIRE(c);
    CHECK(c->entry == 7);
    CHECK(c->offset == 123456789);
    CHECK(c->data == chunk.data);
    CHECK(net::decodeReady(net::encode(net::Ready{})));
    const auto j = net::decodeJoined(net::encode(net::Joined{12, 3456}));
    REQUIRE(j);
    CHECK(j->tankId == 12);
    CHECK(j->serverTick == 3456);
    auto padded = net::encode(net::Ready{});
    padded.push_back(0);
    CHECK_FALSE(net::decodeReady(padded));
}

TEST_CASE("Client settings remember the name, servers and crosshair")
{
    const auto dir = std::filesystem::temp_directory_path() / "tg_client_settings";
    std::filesystem::remove_all(dir);
    const auto file = dir / "nested" / "settings.json";

    std::string error;
    CHECK(tg::game::loadClientSettings(file, &error) == tg::game::ClientSettings{}); // missing: the defaults

    tg::game::ClientSettings s;
    s.playerName = "jeffm";
    s.reticleOnHit = false;
    s.reticleDistance = 80.0f;
    s.offlineMap = "twin_bases";
    s.offlineMode = "ctf";
    s.blockedNames = {"Spammer", "Bot 3"};
    s.hideFiltered = true;
    s.knownServers = {{"example.org:5154", std::string(64, 'a')}, {"127.0.0.1:27650", std::string(64, 'b')}};
    s.centralUrl = "https://central.example.org";
    s.graphicsQuality = "low";
    s.effectOverrides = {{"ssao", true}, {"bloom", false}};
    s.masterVolume = 0.5f;
    s.enginesVolume = 0.3f;
    tg::game::rememberServer(s, "example.org");
    tg::game::rememberServer(s, "127.0.0.1:27650");
    tg::game::rememberServer(s, "example.org"); // back to the top, once
    CHECK(s.recentServers == std::vector<std::string>{"example.org", "127.0.0.1:27650"});
    for (int i = 0; i < 20; ++i)
        tg::game::rememberServer(s, std::format("host{}", i));
    CHECK(s.recentServers.size() == tg::game::kMaxRecentServers);
    CHECK(s.recentServers.front() == "host19");

    REQUIRE(tg::game::saveClientSettings(file, s)); // makes the folders
    CHECK(tg::game::loadClientSettings(file, &error) == s);

    // An unknown graphics quality falls back to high.
    {
        std::ofstream out(file, std::ios::trunc);
        out << R"({ "graphicsQuality": "ultra" })";
    }
    CHECK(tg::game::loadClientSettings(file, &error).graphicsQuality == "high");

    // A broken file gives the defaults and says why.
    {
        std::ofstream out(file, std::ios::trunc);
        out << "{ not json";
    }
    error.clear();
    CHECK(tg::game::loadClientSettings(file, &error) == tg::game::ClientSettings{});
    CHECK_FALSE(error.empty());
    std::filesystem::remove_all(dir);
}
