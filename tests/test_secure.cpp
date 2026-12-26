// Phase 9: encrypted game traffic (net/Secure.h and the ENet transports).
// The crypto pieces on their own, the transports against well-behaved and
// misbehaving clients, and a mutation fuzz over the handshake and every
// message decoder.

#include "core/Paths.h"
#include "game/Snapshot.h"
#include "net/Messages.h"
#include "net/Net.h"
#include "net/Secure.h"
#include "net/Transport.h"
#include "sim/Defs.h"
#include "sim/MapBinary.h"
#include "sim/World.h"

#include <doctest/doctest.h>

#include <enet/enet.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>

using namespace tg;
using namespace tg::net;

namespace {

std::vector<std::uint8_t> bytesOf(std::string_view text)
{
    return {text.begin(), text.end()};
}

// A finished key exchange: the client's end and the server's.
struct Pair {
    SecureChannel client, server;
};

Pair handshake(const ServerIdentity& identity)
{
    ClientHandshake client;
    std::string error;
    auto accepted = acceptClient(identity, client.hello(), &error);
    REQUIRE_MESSAGE(accepted, error);
    PublicKey seen{};
    auto channel = client.finish(accepted->reply, identity.publicKey, &seen, &error);
    REQUIRE_MESSAGE(channel, error);
    CHECK(seen == identity.publicKey);
    return {std::move(*channel), std::move(accepted->channel)};
}

} // namespace

TEST_CASE("A key exchange gives both ends the same keys, one per direction")
{
    const ServerIdentity identity = makeIdentity();
    Pair p = handshake(identity);
    const auto up = bytesOf("fire!");
    const auto down = bytesOf("snapshot");
    const auto sealedUp = p.client.seal(kChannelUnreliable, up);
    CHECK(sealedUp.size() == up.size() + kSealOverhead);
    CHECK(p.server.open(kChannelUnreliable, sealedUp) == up);
    CHECK(p.client.open(kChannelReliable, p.server.seal(kChannelReliable, down)) == down);
    // Neither end can open its own packets: the directions have their own keys.
    CHECK_FALSE(p.client.open(kChannelReliable, p.client.seal(kChannelReliable, down)));
    // Two exchanges with the same server share nothing.
    Pair q = handshake(identity);
    CHECK_FALSE(q.server.open(kChannelUnreliable, p.client.seal(kChannelUnreliable, up)));
    // Empty messages are fine too.
    CHECK(p.server.open(kChannelUnreliable, p.client.seal(kChannelUnreliable, {})) == std::vector<std::uint8_t>{});
}

TEST_CASE("The client refuses a server that can't prove its key")
{
    const ServerIdentity identity = makeIdentity();
    const ServerIdentity other = makeIdentity();
    ClientHandshake client;
    std::string error;
    auto accepted = acceptClient(identity, client.hello(), &error);
    REQUIRE(accepted);
    const std::vector<std::uint8_t> reply = accepted->reply;
    REQUIRE(reply.size() == kServerHelloBytes);
    PublicKey seen{};

    SUBCASE("another key than the one expected")
    {
        CHECK_FALSE(client.finish(reply, other.publicKey, &seen, &error));
        CHECK(seen == identity.publicKey);
        CHECK(error.find("isn't the one expected") != std::string::npos);
    }
    SUBCASE("any changed byte breaks the signature")
    {
        for (std::size_t i = 4; i < reply.size(); ++i) {
            auto damaged = reply;
            damaged[i] ^= 0x20;
            CHECK_FALSE(client.finish(damaged, std::nullopt, &seen, &error));
        }
    }
    SUBCASE("another server's identity spliced in")
    {
        auto spliced = reply;
        std::copy(other.publicKey.begin(), other.publicKey.end(), spliced.begin() + 36);
        CHECK_FALSE(client.finish(spliced, std::nullopt, &seen, &error));
    }
    SUBCASE("an answer meant for another client")
    {
        ClientHandshake someoneElse;
        CHECK_FALSE(someoneElse.finish(reply, std::nullopt, &seen, &error));
    }
    SUBCASE("cut short, too long, or another version")
    {
        for (std::size_t n = 0; n < reply.size(); ++n)
            CHECK_FALSE(client.finish(std::span(reply).first(n), std::nullopt, &seen, &error));
        auto longer = reply;
        longer.push_back(0);
        CHECK_FALSE(client.finish(longer, std::nullopt, &seen, &error));
        auto version = reply;
        version[3] = kHandshakeVersion + 1;
        CHECK_FALSE(client.finish(version, std::nullopt, &seen, &error));
    }
    SUBCASE("the server refuses a malformed hello")
    {
        auto hello = client.hello();
        CHECK_FALSE(acceptClient(identity, std::span(hello).first(hello.size() - 1), &error));
        hello[0] ^= 1;
        CHECK_FALSE(acceptClient(identity, hello, &error));
        CHECK_FALSE(acceptClient(identity, {}, &error));
    }
}

TEST_CASE("Sealed packets that were altered, replayed, reordered, cut or misdirected are refused")
{
    const ServerIdentity identity = makeIdentity();
    Pair p = handshake(identity);
    const auto message = bytesOf("move forward, turn left");
    const auto first = p.client.seal(kChannelUnreliable, message);
    const auto second = p.client.seal(kChannelUnreliable, message);
    CHECK(first != second); // a new nonce for every packet

    SUBCASE("altered: every byte, every bit")
    {
        for (std::size_t i = 0; i < first.size(); ++i)
            for (int bit = 0; bit < 8; ++bit) {
                auto damaged = first;
                damaged[i] ^= static_cast<std::uint8_t>(1 << bit);
                CHECK_FALSE(p.server.open(kChannelUnreliable, damaged));
            }
        // Failures change nothing: the real packet still opens.
        CHECK(p.server.open(kChannelUnreliable, first) == message);
    }
    SUBCASE("replayed")
    {
        CHECK(p.server.open(kChannelUnreliable, first) == message);
        CHECK_FALSE(p.server.open(kChannelUnreliable, first));
    }
    SUBCASE("reordered: an older packet after a newer one")
    {
        CHECK(p.server.open(kChannelUnreliable, second) == message);
        CHECK_FALSE(p.server.open(kChannelUnreliable, first));
    }
    SUBCASE("lost packets in between are fine")
    {
        (void)p.client.seal(kChannelUnreliable, message);
        const auto fourth = p.client.seal(kChannelUnreliable, message);
        CHECK(p.server.open(kChannelUnreliable, fourth) == message);
    }
    SUBCASE("cut short or lengthened")
    {
        for (std::size_t n = 0; n < first.size(); ++n)
            CHECK_FALSE(p.server.open(kChannelUnreliable, std::span(first).first(n)));
        auto longer = first;
        longer.push_back(0);
        CHECK_FALSE(p.server.open(kChannelUnreliable, longer));
        CHECK(p.server.open(kChannelUnreliable, first) == message);
    }
    SUBCASE("on another channel, or a channel out of range")
    {
        CHECK_FALSE(p.server.open(kChannelReliable, first));
        CHECK_FALSE(p.server.open(kChannelRadar, first));
        CHECK_FALSE(p.server.open(200, first));
        CHECK(p.client.seal(200, message).empty());
    }
    SUBCASE("counter rewritten to look new")
    {
        CHECK(p.server.open(kChannelUnreliable, first) == message);
        auto again = first;
        again[0] = 0x7F; // a later counter, but the nonce no longer matches
        CHECK_FALSE(p.server.open(kChannelUnreliable, again));
    }
    SUBCASE("channels keep their own counters")
    {
        const auto reliable = p.client.seal(kChannelReliable, message);
        CHECK(p.server.open(kChannelUnreliable, second) == message);
        CHECK(p.server.open(kChannelReliable, reliable) == message);
    }
    SUBCASE("a moved-from channel holds no keys")
    {
        SecureChannel moved = std::move(p.server);
        CHECK_FALSE(p.server.valid()); // NOLINT(bugprone-use-after-move): checking exactly that
        CHECK_FALSE(p.server.open(kChannelUnreliable, first));
        CHECK(moved.open(kChannelUnreliable, first) == message);
    }
}

TEST_CASE("Address cookies: only the address they were made for, only for a while")
{
    const CookieMaker maker;
    const std::array<std::uint8_t, 6> address{127, 0, 0, 1, 0x12, 0x34};
    const std::array<std::uint8_t, 6> other{127, 0, 0, 2, 0x12, 0x34};
    const std::array<std::uint8_t, 6> otherPort{127, 0, 0, 1, 0x12, 0x35};
    const auto cookie = maker.make(address, 100);
    CHECK(maker.check(address, cookie, 100));
    CHECK(maker.check(address, cookie, 101)); // made in the last period
    CHECK_FALSE(maker.check(address, cookie, 102));
    CHECK_FALSE(maker.check(address, cookie, 99)); // from the future
    CHECK_FALSE(maker.check(other, cookie, 100));
    CHECK_FALSE(maker.check(otherPort, cookie, 100));
    CHECK_FALSE(CookieMaker().check(address, cookie, 100)); // another server (or a restart)
    auto damaged = cookie;
    damaged[5] ^= 1;
    CHECK_FALSE(maker.check(address, damaged, 100));
    CHECK_FALSE(maker.check(address, std::span(cookie).first(kCookieBytes - 1), 100));
    CHECK(maker.check(address, maker.make(address, 0), 0)); // the first period has no last one

    // The datagrams.
    const auto request = cookieRequest();
    CHECK(request.size() == kCookieRequestBytes);
    const auto reply = cookieMessage(kCookieReply, cookie);
    CHECK(reply.size() <= request.size()); // never amplifies
    CHECK(parseCookieDatagram(request)->kind == kCookieRequest);
    CHECK(parseCookieDatagram(reply)->cookie == cookie);
    CHECK(parseCookieDatagram(cookieMessage(kCookieEcho, cookie))->kind == kCookieEcho);
    CHECK_FALSE(parseCookieDatagram(std::span(request).first(kCookieRequestBytes - 1))); // unpadded
    CHECK_FALSE(parseCookieDatagram(std::span(reply).first(reply.size() - 1)));
    CHECK_FALSE(parseCookieDatagram(cookieMessage('X', cookie)));
    CHECK_FALSE(parseCookieDatagram(bytesOf("hello")));
    CHECK_FALSE(parseCookieDatagram({}));
}

TEST_CASE("A server keeps its identity key in a file")
{
    const auto dir = std::filesystem::temp_directory_path() / "tankgame_identity_test";
    std::filesystem::remove_all(dir);
    const auto file = dir / "keys" / "server.key";
    std::string error;
    bool created = false;
    const auto made = loadOrCreateIdentity(file, &error, &created);
    REQUIRE_MESSAGE(made, error);
    CHECK(created);
    CHECK(std::filesystem::file_size(file) == 64);
#ifndef _WIN32
    const auto perms = std::filesystem::status(file).permissions();
    CHECK((perms & (std::filesystem::perms::group_all | std::filesystem::perms::others_all)) ==
          std::filesystem::perms::none);
#endif
    const auto again = loadOrCreateIdentity(file, &error, &created);
    REQUIRE(again);
    CHECK_FALSE(created);
    CHECK(again->publicKey == made->publicKey);
    // The reloaded key still signs for the same identity.
    ClientHandshake client;
    auto accepted = acceptClient(*again, client.hello(), &error);
    REQUIRE(accepted);
    CHECK(client.finish(accepted->reply, made->publicKey, nullptr, &error));

    // A damaged file is an error, never quietly replaced.
    std::filesystem::resize_file(file, 63);
    CHECK_FALSE(loadOrCreateIdentity(file, &error));
    CHECK(error.find("not a server identity key") != std::string::npos);
    std::filesystem::remove_all(dir);

    // Fingerprints and hex.
    const std::string fp = fingerprint(made->publicKey);
    CHECK(fp.size() == 39); // eight groups of four, seven dashes
    CHECK(std::count(fp.begin(), fp.end(), '-') == 7);
    CHECK(fp != fingerprint(makeIdentity().publicKey));
    CHECK(publicKeyFromHex(toHex(made->publicKey)) == made->publicKey);
    CHECK_FALSE(publicKeyFromHex("abc"));
    CHECK_FALSE(publicKeyFromHex(std::string(64, 'g')));
}

// ---------------------------------------------------------------------------
// The transports
// ---------------------------------------------------------------------------

namespace {

std::uint16_t freePort()
{
    ENetAddress any{};
    any.host = ENET_HOST_ANY;
    any.port = 0;
    ENetHost* probe = enet_host_create(&any, 1, kChannelCount, 0, 0);
    REQUIRE(probe);
    const std::uint16_t port = probe->address.port;
    enet_host_destroy(probe);
    return port;
}

// A client that speaks raw ENet, to misbehave in ways ours won't.
std::vector<std::uint8_t> g_rawCookie;

int rawIntercept(ENetHost* host, ENetEvent*)
{
    const auto datagram = parseCookieDatagram({host->receivedData, host->receivedDataLength});
    if (!datagram)
        return 0;
    if (datagram->kind == kCookieReply)
        g_rawCookie.assign(datagram->cookie.begin(), datagram->cookie.end());
    return 1;
}

struct RawClient {
    ENetHost* host = nullptr;
    ENetPeer* peer = nullptr;
    ENetAddress server{};
    bool connected = false, disconnected = false;
    std::vector<std::vector<std::uint8_t>> received;

    explicit RawClient(std::uint16_t port)
    {
        host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
        REQUIRE(host);
        host->intercept = rawIntercept;
        enet_address_set_host(&server, "127.0.0.1");
        server.port = port;
    }
    ~RawClient() { enet_host_destroy(host); }
    RawClient(const RawClient&) = delete;
    RawClient& operator=(const RawClient&) = delete;

    void datagram(std::span<const std::uint8_t> bytes)
    {
        ENetBuffer buffer{};
        buffer.data = const_cast<std::uint8_t*>(bytes.data());
        buffer.dataLength = bytes.size();
        enet_socket_send(host->socket, &server, &buffer, 1);
    }
    void connect() { peer = enet_host_connect(host, &server, kChannelCount, 0); }
    void send(std::span<const std::uint8_t> bytes, std::uint8_t channel = kChannelReliable)
    {
        enet_peer_send(peer, channel, enet_packet_create(bytes.data(), bytes.size(), ENET_PACKET_FLAG_RELIABLE));
    }
    void poll()
    {
        ENetEvent ev;
        while (enet_host_service(host, &ev, 0) > 0) {
            if (ev.type == ENET_EVENT_TYPE_CONNECT)
                connected = true;
            else if (ev.type == ENET_EVENT_TYPE_DISCONNECT)
                disconnected = true;
            else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                received.emplace_back(ev.packet->data, ev.packet->data + ev.packet->dataLength);
                enet_packet_destroy(ev.packet);
            }
        }
    }
};

struct ServerHarness {
    EnetLibrary lib;
    std::uint16_t port = freePort();
    EnetServerTransport server;
    std::vector<TransportEvent> events;

    ServerHarness()
    {
        REQUIRE(lib.ok());
        REQUIRE(server.listen(port, 8, 8));
    }
    template <typename Done>
    void pumpUntil(Done done, std::initializer_list<RawClient*> raws, std::initializer_list<EnetClientTransport*> clients,
                   std::vector<TransportEvent>* clientEvents = nullptr, int rounds = 400)
    {
        std::vector<TransportEvent> scratch;
        for (int i = 0; i < rounds && !done(); ++i) {
            for (RawClient* r : raws)
                r->poll();
            for (EnetClientTransport* c : clients)
                c->poll(clientEvents ? *clientEvents : scratch);
            server.poll(events, 2);
            server.flush();
        }
    }
    [[nodiscard]] bool saw(TransportEvent::Type type) const
    {
        return std::any_of(events.begin(), events.end(), [&](const TransportEvent& e) { return e.type == type; });
    }
};

// The address check by hand; true once the server has answered and the echo is sent.
bool passAddressCheck(ServerHarness& h, RawClient& raw)
{
    g_rawCookie.clear();
    raw.datagram(cookieRequest());
    h.pumpUntil([] { return !g_rawCookie.empty(); }, {&raw}, {});
    if (g_rawCookie.empty())
        return false;
    raw.datagram(cookieMessage(kCookieEcho, g_rawCookie));
    h.pumpUntil([] { return false; }, {&raw}, {}, nullptr, 5);
    return true;
}

} // namespace

TEST_CASE("Our client and server connect encrypted, and the client learns the server's key")
{
    ServerHarness h;
    EnetClientTransport client;
    std::vector<TransportEvent> clientEvents;
    REQUIRE(client.connect("127.0.0.1", h.port));
    h.pumpUntil([&] { return client.connected() && h.saw(TransportEvent::Type::Connected); }, {}, {&client},
                &clientEvents);
    REQUIRE(client.connected());
    REQUIRE(h.saw(TransportEvent::Type::Connected));
    REQUIRE(client.serverIdentity());
    CHECK(*client.serverIdentity() == h.server.identityKey());

    const auto hello = encode(Hello{kProtocolVersion, "secret", {"medium", "blaster", "", {}, ""}, "Main"});
    client.send(hello, true);
    h.pumpUntil([&] { return h.saw(TransportEvent::Type::Packet); }, {}, {&client}, &clientEvents);
    REQUIRE(h.events.back().type == TransportEvent::Type::Packet);
    CHECK(h.events.back().bytes == hello);
    const std::uint32_t id = h.events.back().peerId;

    clientEvents.clear();
    const auto chat = encode(HudMessage{"welcome"});
    h.server.send(id, chat, true);
    h.pumpUntil([&] { return !clientEvents.empty(); }, {}, {&client}, &clientEvents);
    REQUIRE(clientEvents.size() == 1);
    CHECK(clientEvents[0].bytes == chat);

    SUBCASE("a client that expects another key gives up, saying why")
    {
        EnetClientTransport wary;
        std::vector<TransportEvent> waryEvents;
        REQUIRE(wary.connect("127.0.0.1", h.port, makeIdentity().publicKey));
        h.pumpUntil([&] { return !waryEvents.empty(); }, {}, {&client, &wary}, &waryEvents);
        REQUIRE_FALSE(waryEvents.empty());
        CHECK(waryEvents.back().type == TransportEvent::Type::Disconnected);
        CHECK(wary.serverIdentity() == std::nullopt);
        CHECK_FALSE(wary.connected());
    }
    SUBCASE("nobody at the address: the client gives up on its own")
    {
        EnetClientTransport lonely;
        std::vector<TransportEvent> lonelyEvents;
        REQUIRE(lonely.connect("127.0.0.1", freePort()));
        const auto start = std::chrono::steady_clock::now();
        while (lonelyEvents.empty() && std::chrono::steady_clock::now() - start < std::chrono::seconds(10))
            lonely.poll(lonelyEvents, 20);
        REQUIRE(lonelyEvents.size() == 1);
        CHECK(lonelyEvents[0].type == TransportEvent::Type::Disconnected);
        CHECK(lonelyEvents[0].reason == "no answer from the server");
    }
}

TEST_CASE("A connection from an address that skipped the cookie check is never answered")
{
    ServerHarness h;
    RawClient raw(h.port);
    raw.connect();
    h.pumpUntil([&] { return raw.connected; }, {&raw}, {}, nullptr, 150);
    CHECK_FALSE(raw.connected);
    CHECK(h.events.empty());

    SUBCASE("nor with a made-up cookie")
    {
        RawClient forger(h.port);
        forger.datagram(cookieMessage(kCookieEcho, std::array<std::uint8_t, kCookieBytes>{}));
        forger.connect();
        h.pumpUntil([&] { return forger.connected; }, {&forger}, {}, nullptr, 150);
        CHECK_FALSE(forger.connected);
    }
    SUBCASE("an unpadded request gets no cookie")
    {
        RawClient asker(h.port);
        g_rawCookie.clear();
        const auto request = cookieRequest();
        asker.datagram(std::span(request).first(8));
        h.pumpUntil([] { return !g_rawCookie.empty(); }, {&asker}, {}, nullptr, 50);
        CHECK(g_rawCookie.empty());
    }
}

TEST_CASE("Connections that stall or break the rules are dropped before the game hears of them")
{
    ServerHarness h;
    h.server.setHandshakeTimeout(0.3);
    RawClient raw(h.port);
    REQUIRE(passAddressCheck(h, raw));
    raw.connect();
    h.pumpUntil([&] { return raw.connected; }, {&raw}, {});
    REQUIRE(raw.connected); // ENet is up: now for the key exchange

    SUBCASE("no key exchange")
    {
        const auto start = std::chrono::steady_clock::now();
        h.pumpUntil([&] { return raw.disconnected; }, {&raw}, {}, nullptr, 2000);
        CHECK(raw.disconnected);
        CHECK(std::chrono::steady_clock::now() - start > std::chrono::milliseconds(250));
    }
    SUBCASE("a malformed key exchange")
    {
        raw.send(bytesOf("let me in"));
        h.pumpUntil([&] { return raw.disconnected; }, {&raw}, {});
        CHECK(raw.disconnected);
    }
    SUBCASE("a key exchange on the wrong channel")
    {
        ClientHandshake hs;
        raw.send(hs.hello(), kChannelUnreliable);
        h.pumpUntil([&] { return raw.disconnected; }, {&raw}, {});
        CHECK(raw.disconnected);
    }
    SUBCASE("game messages in the clear, or replayed, after a good exchange")
    {
        ClientHandshake hs;
        raw.send(hs.hello());
        h.pumpUntil([&] { return !raw.received.empty(); }, {&raw}, {});
        REQUIRE(raw.received.size() == 1);
        std::string error;
        auto channel = hs.finish(raw.received[0], h.server.identityKey(), nullptr, &error);
        REQUIRE_MESSAGE(channel, error);
        REQUIRE(h.saw(TransportEvent::Type::Connected));

        const auto ready = encode(Ready{});
        const auto sealed = channel->seal(kChannelReliable, ready);
        raw.send(sealed);
        h.pumpUntil([&] { return h.saw(TransportEvent::Type::Packet); }, {&raw}, {});
        REQUIRE(h.saw(TransportEvent::Type::Packet));
        CHECK(h.events.back().bytes == ready);

        SUBCASE("in the clear") { raw.send(ready); }
        SUBCASE("replayed") { raw.send(sealed); }
        h.events.clear();
        h.pumpUntil([&] { return raw.disconnected; }, {&raw}, {});
        CHECK(raw.disconnected);
        CHECK_FALSE(h.saw(TransportEvent::Type::Packet));
        REQUIRE(h.saw(TransportEvent::Type::Disconnected));
        CHECK(h.events.back().reason == "a packet failed its check");
    }
}

// ---------------------------------------------------------------------------
// Fuzz: damaged input never crashes a decoder or the handshake. Deterministic,
// so a failure repeats; milestone 7 runs it under the sanitizers.
// ---------------------------------------------------------------------------

namespace {

std::vector<std::vector<std::uint8_t>> fuzzSeeds(const sim::Defs& defs, const sim::Map& map)
{
    std::vector<std::vector<std::uint8_t>> seeds;
    const WireLoadout loadout{"medium", "blaster", "cannon", {"armor"}, "drone"};
    seeds.push_back(encode(Hello{kProtocolVersion, "Ann", loadout, "Lobby"}));
    Welcome welcome;
    welcome.clientId = 7;
    welcome.mapName = "proving_ground";
    welcome.manifest.push_back({ManifestEntry::Kind::Model, "m", 1, {}});
    seeds.push_back(encode(welcome));
    seeds.push_back(encode(Reject{"full"}));
    InputMessage input;
    input.frames.resize(3);
    seeds.push_back(encode(input));
    seeds.push_back(encode(LoadoutRequest{loadout}));
    seeds.push_back(encode(LoadoutResult{}));
    RadarUpdate radar;
    radar.contacts.resize(2);
    seeds.push_back(encode(radar));
    seeds.push_back(encode(ContentRequest{{0, 1}}));
    seeds.push_back(encode(ContentChunk{1, 4, {1, 2, 3}}));
    seeds.push_back(encode(Ready{}));
    seeds.push_back(encode(Joined{}));
    seeds.push_back(encode(HudMessage{"hi"}));
    seeds.push_back(encode(RoomListRequest{true}));
    RoomList rooms;
    rooms.rooms.resize(2);
    rooms.rooms[0].name = "Main";
    seeds.push_back(encode(rooms));
    seeds.push_back(encode(JoinRoom{}));
    seeds.push_back(encode(LeaveRoom{}));
    seeds.push_back(encode(RoomResult{}));
    seeds.push_back(encode(CreateRoom{}));
    seeds.push_back(encode(ChatSend{ChatChannel::Direct, "Bob", "hello there"}));
    seeds.push_back(encode(ChatMessage{ChatChannel::Team, 3, "Ann", "", 1, "go go", false}));
    sim::World world(defs, map);
    world.addTank("medium", "blaster", 0);
    world.addTank("heavy", "blaster", 1);
    seeds.push_back(game::encodeSnapshot({1, 0, 0}, game::captureSnapshot(world, {}), nullptr));
    seeds.push_back(sim::encodeMap(map));
    return seeds;
}

void mutate(std::vector<std::uint8_t>& bytes, std::mt19937& rng)
{
    const auto pick = [&](std::size_t n) { return static_cast<std::size_t>(rng() % std::max<std::size_t>(n, 1)); };
    const int edits = 1 + static_cast<int>(rng() % 4);
    for (int e = 0; e < edits; ++e) {
        switch (rng() % 7) {
        case 0: // flip a bit
            if (!bytes.empty())
                bytes[pick(bytes.size())] ^= static_cast<std::uint8_t>(1u << (rng() % 8));
            break;
        case 1: // an interesting byte
            if (!bytes.empty()) {
                static constexpr std::uint8_t kInteresting[] = {0, 1, 0x7F, 0x80, 0xFF, 0xFE, 0x20};
                bytes[pick(bytes.size())] = kInteresting[rng() % std::size(kInteresting)];
            }
            break;
        case 2: // cut
            bytes.resize(pick(bytes.size() + 1));
            break;
        case 3: // insert
            bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(pick(bytes.size() + 1)),
                         static_cast<std::uint8_t>(rng()));
            break;
        case 4: // erase
            if (!bytes.empty())
                bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(pick(bytes.size())));
            break;
        case 5: // a huge length or count somewhere
            if (bytes.size() >= 4) {
                const std::size_t at = pick(bytes.size() - 3);
                for (int i = 0; i < 4; ++i)
                    bytes[at + static_cast<std::size_t>(i)] = 0xFF;
            }
            break;
        default: // random bytes
            for (std::size_t i = 0, n = pick(8); i < n && !bytes.empty(); ++i)
                bytes[pick(bytes.size())] = static_cast<std::uint8_t>(rng());
            break;
        }
    }
}

void feedEverything(std::span<const std::uint8_t> bytes, const sim::Defs& defs, const game::WorldSnapshot& baseline,
                    const ServerIdentity& identity, ClientHandshake& client, SecureChannel& channel)
{
    (void)peekType(bytes);
    (void)decodeHello(bytes);
    (void)decodeWelcome(bytes);
    (void)decodeReject(bytes);
    (void)decodeInput(bytes);
    (void)decodeLoadoutRequest(bytes);
    (void)decodeLoadoutResult(bytes);
    (void)decodeRadarUpdate(bytes);
    (void)decodeContentRequest(bytes);
    (void)decodeContentChunk(bytes);
    (void)decodeReady(bytes);
    (void)decodeJoined(bytes);
    (void)decodeHudMessage(bytes);
    (void)decodeRoomListRequest(bytes);
    (void)decodeRoomList(bytes);
    (void)decodeJoinRoom(bytes);
    (void)decodeLeaveRoom(bytes);
    (void)decodeRoomResult(bytes);
    (void)decodeCreateRoom(bytes);
    (void)decodeChatSend(bytes);
    (void)decodeChatMessage(bytes);
    (void)game::peekSnapshotHeader(bytes);
    (void)game::decodeSnapshot(bytes, nullptr, defs);
    (void)game::decodeSnapshot(bytes, &baseline, defs);
    (void)sim::decodeMap(bytes);
    std::string error;
    (void)acceptClient(identity, bytes, &error);
    (void)client.finish(bytes, std::nullopt, nullptr, &error);
    (void)channel.open(kChannelUnreliable, bytes);
    (void)parseCookieDatagram(bytes);
}

} // namespace

TEST_CASE("Fuzz: damaged packets never crash the decoders or the handshake")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    std::string error;
    const auto defs = sim::loadDefs(*dir, &error);
    REQUIRE_MESSAGE(defs, error);
    const auto compiled = sim::compileMapFile(*dir / "maps" / "proving_ground.json", &error);
    REQUIRE_MESSAGE(compiled, error);
    const auto seeds = fuzzSeeds(*defs, compiled->map);
    sim::World world(*defs, compiled->map);
    world.addTank("medium", "blaster", 0);
    const auto baseline = game::captureSnapshot(world, {});

    const ServerIdentity identity = makeIdentity();
    ClientHandshake client;
    Pair p = handshake(identity);
    std::vector<std::vector<std::uint8_t>> extraSeeds;
    extraSeeds.push_back(client.hello());
    extraSeeds.push_back(acceptClient(identity, client.hello(), &error)->reply);
    extraSeeds.push_back(p.client.seal(kChannelUnreliable, bytesOf("input")));
    extraSeeds.push_back(cookieRequest());
    extraSeeds.push_back(cookieMessage(kCookieReply, std::array<std::uint8_t, kCookieBytes>{}));

    std::mt19937 rng(20261222);
    std::size_t cases = 0;
    const auto run = [&](const std::vector<std::uint8_t>& seed, int rounds) {
        feedEverything(seed, *defs, baseline, identity, client, p.server);
        for (int i = 0; i < rounds; ++i) {
            auto bytes = seed;
            mutate(bytes, rng);
            feedEverything(bytes, *defs, baseline, identity, client, p.server);
            ++cases;
        }
    };
    for (const auto& seed : seeds)
        run(seed, 400);
    for (const auto& seed : extraSeeds)
        run(seed, 400);
    for (int i = 0; i < 500; ++i) { // noise
        std::vector<std::uint8_t> bytes(rng() % 300);
        for (auto& b : bytes)
            b = static_cast<std::uint8_t>(rng());
        if (!bytes.empty())
            bytes[0] = static_cast<std::uint8_t>(rng() % 24); // mostly a real message type
        feedEverything(bytes, *defs, baseline, identity, client, p.server);
        ++cases;
    }
    MESSAGE(cases, " damaged packets fed to every decoder");
    CHECK(cases > 10000);
}

// ---------------------------------------------------------------------------
// Limits on what one address or one connection can take from the server
// ---------------------------------------------------------------------------

TEST_CASE("One address can't fill the table of checked addresses")
{
    ServerHarness h;
    // More ports than the server remembers for one address: the oldest go,
    // and the next one still gets in.
    std::vector<std::unique_ptr<RawClient>> crowd;
    for (int i = 0; i < 90; ++i) {
        crowd.push_back(std::make_unique<RawClient>(h.port));
        RawClient& raw = *crowd.back();
        g_rawCookie.clear();
        raw.datagram(cookieRequest());
        h.pumpUntil([] { return !g_rawCookie.empty(); }, {&raw}, {});
        REQUIRE_FALSE(g_rawCookie.empty());
        for (int again = 0; again < 20; ++again) // repeating it gains nothing
            raw.datagram(cookieMessage(kCookieEcho, g_rawCookie));
        h.pumpUntil([] { return false; }, {&raw}, {}, nullptr, 1);
    }
    EnetClientTransport client;
    REQUIRE(client.connect("127.0.0.1", h.port));
    h.pumpUntil([&] { return client.connected(); }, {}, {&client});
    CHECK(client.connected());
    // One of the first has been forgotten, and must be checked again.
    crowd.front()->connect();
    h.pumpUntil([&] { return crowd.front()->connected; }, {crowd.front().get()}, {}, nullptr, 100);
    CHECK_FALSE(crowd.front()->connected);
    crowd.back()->connect();
    h.pumpUntil([&] { return crowd.back()->connected; }, {crowd.back().get()}, {});
    CHECK(crowd.back()->connected);
}

TEST_CASE("Key exchanges are rationed per address")
{
    ServerHarness h; // 8 connections an address: 16 key exchanges at once, then 2 a second
    int connected = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 40; ++i) {
        EnetClientTransport client;
        std::vector<TransportEvent> events;
        REQUIRE(client.connect("127.0.0.1", h.port));
        h.pumpUntil([&] { return client.connected() || !events.empty(); }, {}, {&client}, &events, 100);
        connected += client.connected();
        client.disconnect();
        h.pumpUntil([] { return false; }, {}, {}, nullptr, 3);
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK(connected >= 16);
    CHECK(connected <= 17 + static_cast<int>(2.0 * seconds));
    CHECK(connected < 40);
}

TEST_CASE("A connection that stops answering can't outstay its welcome or hoard memory")
{
    ServerHarness h;
    h.server.setCloseTimeout(0.3);
    EnetClientTransport client;
    REQUIRE(client.connect("127.0.0.1", h.port));
    h.pumpUntil([&] { return client.connected() && h.saw(TransportEvent::Type::Connected); }, {}, {&client});
    REQUIRE(h.saw(TransportEvent::Type::Connected));
    const std::uint32_t id = h.events.back().peerId;
    CHECK(h.server.addressOf(id) != 0);
    h.events.clear();
    // From here on the client reads nothing.
    const std::vector<std::uint8_t> big(1024 * 1024, 7);
    SUBCASE("told to close")
    {
        h.server.send(id, big, true);
        h.server.disconnectLater(id);
        const auto start = std::chrono::steady_clock::now();
        h.pumpUntil([&] { return h.saw(TransportEvent::Type::Disconnected); }, {}, {}, nullptr, 2000);
        CHECK(h.saw(TransportEvent::Type::Disconnected));
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    }
    SUBCASE("sent more than it takes")
    {
        h.server.send(id, big, true);
        const auto stats = h.server.stats();
        REQUIRE(stats.size() == 1);
        CHECK(stats[0].queuedBytes >= big.size());
        for (int i = 0; i < 20; ++i)
            h.server.send(id, big, true);
        CHECK(h.server.stats().empty());
        h.pumpUntil([&] { return h.saw(TransportEvent::Type::Disconnected); }, {}, {}, nullptr, 10);
        CHECK(h.saw(TransportEvent::Type::Disconnected));
    }
    SUBCASE("taking it all: the count comes back to nothing")
    {
        h.server.send(id, big, true);
        h.pumpUntil([&] { return h.server.stats().at(0).queuedBytes == 0; }, {}, {&client}, nullptr, 3000);
        CHECK(h.server.stats().at(0).queuedBytes == 0);
    }
}
