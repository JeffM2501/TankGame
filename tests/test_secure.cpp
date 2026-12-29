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

namespace
{

std::vector<std::uint8_t> BytesOf(std::string_view text)
{
    return {text.begin(), text.end()};
}

// A finished key exchange: the client's end and the server's.
struct Pair
{
    SecureChannel client, server;
};

Pair Handshake(const ServerIdentity& identity)
{
    ClientHandshake client;
    std::string error;
    auto accepted = AcceptClient(identity, client.MakeHello(), &error);
    REQUIRE_MESSAGE(accepted, error);
    PublicKey seen{};
    auto channel = client.Finish(accepted->reply, identity.publicKey, &seen, &error);
    REQUIRE_MESSAGE(channel, error);
    CHECK(seen == identity.publicKey);
    return {std::move(*channel), std::move(accepted->channel)};
}

} // namespace

TEST_CASE("A key exchange gives both ends the same keys, one per direction")
{
    const ServerIdentity identity = MakeIdentity();
    Pair p = Handshake(identity);
    const auto up = BytesOf("fire!");
    const auto down = BytesOf("snapshot");
    const auto sealedUp = p.client.Seal(CHANNEL_UNRELIABLE, up);
    CHECK(sealedUp.size() == up.size() + SEAL_OVERHEAD);
    CHECK(p.server.Open(CHANNEL_UNRELIABLE, sealedUp) == up);
    CHECK(p.client.Open(CHANNEL_RELIABLE, p.server.Seal(CHANNEL_RELIABLE, down)) == down);
    // Neither end can open its own packets: the directions have their own keys.
    CHECK_FALSE(p.client.Open(CHANNEL_RELIABLE, p.client.Seal(CHANNEL_RELIABLE, down)));
    // Two exchanges with the same server share nothing.
    Pair q = Handshake(identity);
    CHECK_FALSE(q.server.Open(CHANNEL_UNRELIABLE, p.client.Seal(CHANNEL_UNRELIABLE, up)));
    // Empty messages are fine too.
    CHECK(p.server.Open(CHANNEL_UNRELIABLE, p.client.Seal(CHANNEL_UNRELIABLE, {})) == std::vector<std::uint8_t>{});
}

TEST_CASE("The client refuses a server that can't prove its key")
{
    const ServerIdentity identity = MakeIdentity();
    const ServerIdentity other = MakeIdentity();
    ClientHandshake client;
    std::string error;
    auto accepted = AcceptClient(identity, client.MakeHello(), &error);
    REQUIRE(accepted);
    const std::vector<std::uint8_t> reply = accepted->reply;
    REQUIRE(reply.size() == SERVER_HELLO_BYTES);
    PublicKey seen{};

    SUBCASE("another key than the one expected")
    {
        CHECK_FALSE(client.Finish(reply, other.publicKey, &seen, &error));
        CHECK(seen == identity.publicKey);
        CHECK(error.find("isn't the one expected") != std::string::npos);
    }
    SUBCASE("any changed byte breaks the signature")
    {
        for (std::size_t i = 4; i < reply.size(); ++i)
        {
            auto damaged = reply;
            damaged[i] ^= 0x20;
            CHECK_FALSE(client.Finish(damaged, std::nullopt, &seen, &error));
        }
    }
    SUBCASE("another server's identity spliced in")
    {
        auto spliced = reply;
        std::copy(other.publicKey.begin(), other.publicKey.end(), spliced.begin() + 36);
        CHECK_FALSE(client.Finish(spliced, std::nullopt, &seen, &error));
    }
    SUBCASE("an answer meant for another client")
    {
        ClientHandshake someoneElse;
        CHECK_FALSE(someoneElse.Finish(reply, std::nullopt, &seen, &error));
    }
    SUBCASE("cut short, too long, or another version")
    {
        for (std::size_t n = 0; n < reply.size(); ++n)
        {
            CHECK_FALSE(client.Finish(std::span(reply).first(n), std::nullopt, &seen, &error));
        }
        auto longer = reply;
        longer.push_back(0);
        CHECK_FALSE(client.Finish(longer, std::nullopt, &seen, &error));
        auto version = reply;
        version[3] = HANDSHAKE_VERSION + 1;
        CHECK_FALSE(client.Finish(version, std::nullopt, &seen, &error));
    }
    SUBCASE("the server refuses a malformed hello")
    {
        auto hello = client.MakeHello();
        CHECK_FALSE(AcceptClient(identity, std::span(hello).first(hello.size() - 1), &error));
        hello[0] ^= 1;
        CHECK_FALSE(AcceptClient(identity, hello, &error));
        CHECK_FALSE(AcceptClient(identity, {}, &error));
    }
}

TEST_CASE("Sealed packets that were altered, replayed, reordered, cut or misdirected are refused")
{
    const ServerIdentity identity = MakeIdentity();
    Pair p = Handshake(identity);
    const auto message = BytesOf("move forward, turn left");
    const auto first = p.client.Seal(CHANNEL_UNRELIABLE, message);
    const auto second = p.client.Seal(CHANNEL_UNRELIABLE, message);
    CHECK(first != second); // a new nonce for every packet

    SUBCASE("altered: every byte, every bit")
    {
        for (std::size_t i = 0; i < first.size(); ++i)
        {
            for (int bit = 0; bit < 8; ++bit)
            {
                auto damaged = first;
                damaged[i] ^= static_cast<std::uint8_t>(1 << bit);
                CHECK_FALSE(p.server.Open(CHANNEL_UNRELIABLE, damaged));
            }
        }
        // Failures change nothing: the real packet still opens.
        CHECK(p.server.Open(CHANNEL_UNRELIABLE, first) == message);
    }
    SUBCASE("replayed")
    {
        CHECK(p.server.Open(CHANNEL_UNRELIABLE, first) == message);
        CHECK_FALSE(p.server.Open(CHANNEL_UNRELIABLE, first));
    }
    SUBCASE("reordered: an older packet after a newer one")
    {
        CHECK(p.server.Open(CHANNEL_UNRELIABLE, second) == message);
        CHECK_FALSE(p.server.Open(CHANNEL_UNRELIABLE, first));
    }
    SUBCASE("unreliable sliding replay window accepts out-of-order, ignores replays, rejects tampering")
    {
        std::vector<std::uint8_t> plain;
        CHECK(p.server.OpenPacket(CHANNEL_UNRELIABLE, second, true, &plain) == SecureChannel::OpenStatus::OK);
        CHECK(plain == message);
        // Out-of-order packet within the 64-packet window is accepted once.
        CHECK(p.server.OpenPacket(CHANNEL_UNRELIABLE, first, true, &plain) == SecureChannel::OpenStatus::OK);
        CHECK(plain == message);
        // Replaying either is reported as STALE (non-fatal on unreliable channels).
        CHECK(p.server.OpenPacket(CHANNEL_UNRELIABLE, first, true, &plain) == SecureChannel::OpenStatus::STALE);
        CHECK(p.server.OpenPacket(CHANNEL_UNRELIABLE, second, true, &plain) == SecureChannel::OpenStatus::STALE);
        // Jumping ahead by > 64 makes an older packet STALE.
        auto old = p.client.Seal(CHANNEL_UNRELIABLE, message);
        std::vector<std::uint8_t> newest;
        for (int i = 0; i < 65; ++i)
        {
            newest = p.client.Seal(CHANNEL_UNRELIABLE, message);
        }
        CHECK(p.server.OpenPacket(CHANNEL_UNRELIABLE, newest, true, &plain) == SecureChannel::OpenStatus::OK);
        CHECK(p.server.OpenPacket(CHANNEL_UNRELIABLE, old, true, &plain) == SecureChannel::OpenStatus::STALE);
        // Tampered packet with a fresh counter is still INVALID (drops connection).
        auto tampered = p.client.Seal(CHANNEL_UNRELIABLE, message);
        tampered.back() ^= 1;
        CHECK(p.server.OpenPacket(CHANNEL_UNRELIABLE, tampered, true, &plain) == SecureChannel::OpenStatus::INVALID);
    }
    SUBCASE("lost packets in between are fine")
    {
        (void)p.client.Seal(CHANNEL_UNRELIABLE, message);
        const auto fourth = p.client.Seal(CHANNEL_UNRELIABLE, message);
        CHECK(p.server.Open(CHANNEL_UNRELIABLE, fourth) == message);
    }
    SUBCASE("cut short or lengthened")
    {
        for (std::size_t n = 0; n < first.size(); ++n)
        {
            CHECK_FALSE(p.server.Open(CHANNEL_UNRELIABLE, std::span(first).first(n)));
        }
        auto longer = first;
        longer.push_back(0);
        CHECK_FALSE(p.server.Open(CHANNEL_UNRELIABLE, longer));
        CHECK(p.server.Open(CHANNEL_UNRELIABLE, first) == message);
    }
    SUBCASE("on another channel, or a channel out of range")
    {
        CHECK_FALSE(p.server.Open(CHANNEL_RELIABLE, first));
        CHECK_FALSE(p.server.Open(CHANNEL_RADAR, first));
        CHECK_FALSE(p.server.Open(200, first));
        CHECK(p.client.Seal(200, message).empty());
    }
    SUBCASE("counter rewritten to look new")
    {
        CHECK(p.server.Open(CHANNEL_UNRELIABLE, first) == message);
        auto again = first;
        again[0] = 0x7F; // a later counter, but the nonce no longer matches
        CHECK_FALSE(p.server.Open(CHANNEL_UNRELIABLE, again));
    }
    SUBCASE("channels keep their own counters")
    {
        const auto reliable = p.client.Seal(CHANNEL_RELIABLE, message);
        CHECK(p.server.Open(CHANNEL_UNRELIABLE, second) == message);
        CHECK(p.server.Open(CHANNEL_RELIABLE, reliable) == message);
    }
    SUBCASE("a moved-from channel holds no keys")
    {
        SecureChannel moved = std::move(p.server);
        CHECK_FALSE(p.server.Valid()); // NOLINT(bugprone-use-after-move): checking exactly that
        CHECK_FALSE(p.server.Open(CHANNEL_UNRELIABLE, first));
        CHECK(moved.Open(CHANNEL_UNRELIABLE, first) == message);
    }
}

TEST_CASE("Address cookies: only the address they were made for, only for a while")
{
    const CookieMaker maker;
    const std::array<std::uint8_t, 6> address{127, 0, 0, 1, 0x12, 0x34};
    const std::array<std::uint8_t, 6> other{127, 0, 0, 2, 0x12, 0x34};
    const std::array<std::uint8_t, 6> otherPort{127, 0, 0, 1, 0x12, 0x35};
    const auto cookie = maker.Make(address, 100);
    CHECK(maker.Check(address, cookie, 100));
    CHECK(maker.Check(address, cookie, 101)); // made in the last period
    CHECK_FALSE(maker.Check(address, cookie, 102));
    CHECK_FALSE(maker.Check(address, cookie, 99)); // from the future
    CHECK_FALSE(maker.Check(other, cookie, 100));
    CHECK_FALSE(maker.Check(otherPort, cookie, 100));
    CHECK_FALSE(CookieMaker().Check(address, cookie, 100)); // another server (or a restart)
    auto damaged = cookie;
    damaged[5] ^= 1;
    CHECK_FALSE(maker.Check(address, damaged, 100));
    CHECK_FALSE(maker.Check(address, std::span(cookie).first(COOKIE_BYTES - 1), 100));
    CHECK(maker.Check(address, maker.Make(address, 0), 0)); // the first period has no last one

    // The datagrams.
    const auto request = CookieRequest();
    CHECK(request.size() == COOKIE_REQUEST_BYTES);
    const auto reply = CookieMessage(COOKIE_REPLY, cookie);
    CHECK(reply.size() <= request.size()); // never amplifies
    CHECK(ParseCookieDatagram(request)->kind == COOKIE_REQUEST);
    CHECK(ParseCookieDatagram(reply)->cookie == cookie);
    CHECK(ParseCookieDatagram(CookieMessage(COOKIE_ECHO, cookie))->kind == COOKIE_ECHO);
    CHECK_FALSE(ParseCookieDatagram(std::span(request).first(COOKIE_REQUEST_BYTES - 1))); // unpadded
    CHECK_FALSE(ParseCookieDatagram(std::span(reply).first(reply.size() - 1)));
    CHECK_FALSE(ParseCookieDatagram(CookieMessage('X', cookie)));
    CHECK_FALSE(ParseCookieDatagram(BytesOf("hello")));
    CHECK_FALSE(ParseCookieDatagram({}));
}

TEST_CASE("A server keeps its identity key in a file")
{
    const auto dir = std::filesystem::temp_directory_path() / "tankgame_identity_test";
    std::filesystem::remove_all(dir);
    const auto file = dir / "keys" / "server.key";
    std::string error;
    bool created = false;
    const auto made = LoadOrCreateIdentity(file, &error, &created);
    REQUIRE_MESSAGE(made, error);
    CHECK(created);
    CHECK(std::filesystem::file_size(file) == 64);
#ifndef _WIN32
    const auto perms = std::filesystem::status(file).permissions();
    CHECK((perms & (std::filesystem::perms::group_all | std::filesystem::perms::others_all)) ==
          std::filesystem::perms::none);
#endif
    const auto again = LoadOrCreateIdentity(file, &error, &created);
    REQUIRE(again);
    CHECK_FALSE(created);
    CHECK(again->publicKey == made->publicKey);
    // The reloaded key still signs for the same identity.
    ClientHandshake client;
    auto accepted = AcceptClient(*again, client.MakeHello(), &error);
    REQUIRE(accepted);
    CHECK(client.Finish(accepted->reply, made->publicKey, nullptr, &error));

    // A damaged file is an error, never quietly replaced.
    std::filesystem::resize_file(file, 63);
    CHECK_FALSE(LoadOrCreateIdentity(file, &error));
    CHECK(error.find("not a server identity key") != std::string::npos);
    std::filesystem::remove_all(dir);

    // Fingerprints and hex.
    const std::string fp = Fingerprint(made->publicKey);
    CHECK(fp.size() == 39); // eight groups of four, seven dashes
    CHECK(std::count(fp.begin(), fp.end(), '-') == 7);
    CHECK(fp != Fingerprint(MakeIdentity().publicKey));
    CHECK(PublicKeyFromHex(ToHex(made->publicKey)) == made->publicKey);
    CHECK_FALSE(PublicKeyFromHex("abc"));
    CHECK_FALSE(PublicKeyFromHex(std::string(64, 'g')));
}

// ---------------------------------------------------------------------------
// The transports
// ---------------------------------------------------------------------------

namespace
{

std::uint16_t FreePort()
{
    ENetAddress any{};
    any.host = ENET_HOST_ANY;
    any.port = 0;
    ENetHost* probe = enet_host_create(&any, 1, CHANNEL_COUNT, 0, 0);
    REQUIRE(probe);
    const std::uint16_t port = probe->address.port;
    enet_host_destroy(probe);
    return port;
}

// A client that speaks raw ENet, to misbehave in ways ours won't.
std::vector<std::uint8_t> g_rawCookie;

int RawIntercept(ENetHost* host, ENetEvent*)
{
    const auto datagram = ParseCookieDatagram({host->receivedData, host->receivedDataLength});
    if (!datagram)
    {
        return 0;
    }
    if (datagram->kind == COOKIE_REPLY)
    {
        g_rawCookie.assign(datagram->cookie.begin(), datagram->cookie.end());
    }
    return 1;
}

struct RawClient
{
    ENetHost* host = nullptr;
    ENetPeer* peer = nullptr;
    ENetAddress server{};
    bool connected = false, disconnected = false;
    std::vector<std::vector<std::uint8_t>> received;

    explicit RawClient(std::uint16_t port)
    {
        host = enet_host_create(nullptr, 1, CHANNEL_COUNT, 0, 0);
        REQUIRE(host);
        host->intercept = RawIntercept;
        enet_address_set_host(&server, "127.0.0.1");
        server.port = port;
    }
    ~RawClient()
    {
        enet_host_destroy(host);
    }
    RawClient(const RawClient&) = delete;
    RawClient& operator=(const RawClient&) = delete;

    void Datagram(std::span<const std::uint8_t> bytes)
    {
        ENetBuffer buffer{};
        buffer.data = const_cast<std::uint8_t*>(bytes.data());
        buffer.dataLength = bytes.size();
        enet_socket_send(host->socket, &server, &buffer, 1);
    }
    void Connect()
    {
        peer = enet_host_connect(host, &server, CHANNEL_COUNT, 0);
    }
    void Send(std::span<const std::uint8_t> bytes, std::uint8_t channel = CHANNEL_RELIABLE)
    {
        enet_peer_send(peer, channel, enet_packet_create(bytes.data(), bytes.size(), ENET_PACKET_FLAG_RELIABLE));
    }
    void Poll()
    {
        ENetEvent ev;
        while (enet_host_service(host, &ev, 0) > 0)
        {
            if (ev.type == ENET_EVENT_TYPE_CONNECT)
            {
                connected = true;
            }
            else if (ev.type == ENET_EVENT_TYPE_DISCONNECT)
            {
                disconnected = true;
            }
            else if (ev.type == ENET_EVENT_TYPE_RECEIVE)
            {
                received.emplace_back(ev.packet->data, ev.packet->data + ev.packet->dataLength);
                enet_packet_destroy(ev.packet);
            }
        }
    }
};

struct ServerHarness
{
    EnetLibrary lib;
    std::uint16_t port = FreePort();
    EnetServerTransport server;
    std::vector<TransportEvent> events;

    ServerHarness()
    {
        REQUIRE(lib.Ok());
        REQUIRE(server.Listen(port, 8, 8));
    }
    template <typename Done>
    void PumpUntil(Done done, std::initializer_list<RawClient*> raws,
                   std::initializer_list<EnetClientTransport*> clients,
                   std::vector<TransportEvent>* clientEvents = nullptr, int rounds = 400)
    {
        std::vector<TransportEvent> scratch;
        for (int i = 0; i < rounds && !done(); ++i)
        {
            for (RawClient* r : raws)
            {
                r->Poll();
            }
            for (EnetClientTransport* c : clients)
            {
                c->Poll(clientEvents ? *clientEvents : scratch);
            }
            server.Poll(events, 2);
            server.Flush();
        }
    }
    [[nodiscard]] bool Saw(TransportEvent::Type type) const
    {
        return std::any_of(events.begin(), events.end(),
                           [&](const TransportEvent& e)
                           {
                               return e.type == type;
                           });
    }
};

// The address check by hand; true once the server has answered and the echo is sent.
bool PassAddressCheck(ServerHarness& h, RawClient& raw)
{
    g_rawCookie.clear();
    raw.Datagram(CookieRequest());
    h.PumpUntil(
        []
        {
            return !g_rawCookie.empty();
        },
        {&raw}, {});
    if (g_rawCookie.empty())
    {
        return false;
    }
    raw.Datagram(CookieMessage(COOKIE_ECHO, g_rawCookie));
    h.PumpUntil(
        []
        {
            return false;
        },
        {&raw}, {}, nullptr, 5);
    return true;
}

} // namespace

TEST_CASE("Our client and server connect encrypted, and the client learns the server's key")
{
    ServerHarness h;
    EnetClientTransport client;
    std::vector<TransportEvent> clientEvents;
    REQUIRE(client.Connect("127.0.0.1", h.port));
    h.PumpUntil(
        [&]
        {
            return client.Connected() && h.Saw(TransportEvent::Type::CONNECTED);
        },
        {}, {&client}, &clientEvents);
    REQUIRE(client.Connected());
    REQUIRE(h.Saw(TransportEvent::Type::CONNECTED));
    REQUIRE(client.GetServerIdentity());
    CHECK(*client.GetServerIdentity() == h.server.IdentityKey());

    const auto hello = Encode(Hello{PROTOCOL_VERSION, "secret", {"medium", "blaster", "", {}, ""}, "Main"});
    client.Send(hello, true);
    h.PumpUntil(
        [&]
        {
            return h.Saw(TransportEvent::Type::PACKET);
        },
        {}, {&client}, &clientEvents);
    REQUIRE(h.events.back().type == TransportEvent::Type::PACKET);
    CHECK(h.events.back().bytes == hello);
    const std::uint32_t id = h.events.back().peerId;

    clientEvents.clear();
    const auto chat = Encode(HudMessage{"welcome"});
    h.server.Send(id, chat, true);
    h.PumpUntil(
        [&]
        {
            return !clientEvents.empty();
        },
        {}, {&client}, &clientEvents);
    REQUIRE(clientEvents.size() == 1);
    CHECK(clientEvents[0].bytes == chat);

    SUBCASE("a client that expects another key gives up, saying why")
    {
        EnetClientTransport wary;
        std::vector<TransportEvent> waryEvents;
        REQUIRE(wary.Connect("127.0.0.1", h.port, MakeIdentity().publicKey));
        h.PumpUntil(
            [&]
            {
                return !waryEvents.empty();
            },
            {}, {&client, &wary}, &waryEvents);
        REQUIRE_FALSE(waryEvents.empty());
        CHECK(waryEvents.back().type == TransportEvent::Type::DISCONNECTED);
        CHECK(wary.GetServerIdentity() == std::nullopt);
        CHECK_FALSE(wary.Connected());
    }
    SUBCASE("nobody at the address: the client gives up on its own")
    {
        EnetClientTransport lonely;
        std::vector<TransportEvent> lonelyEvents;
        REQUIRE(lonely.Connect("127.0.0.1", FreePort()));
        const auto start = std::chrono::steady_clock::now();
        while (lonelyEvents.empty() && std::chrono::steady_clock::now() - start < std::chrono::seconds(10))
        {
            lonely.Poll(lonelyEvents, 20);
        }
        REQUIRE(lonelyEvents.size() == 1);
        CHECK(lonelyEvents[0].type == TransportEvent::Type::DISCONNECTED);
        CHECK(lonelyEvents[0].reason == "no answer from the server");
    }
}

TEST_CASE("A connection from an address that skipped the cookie check is never answered")
{
    ServerHarness h;
    RawClient raw(h.port);
    raw.Connect();
    h.PumpUntil(
        [&]
        {
            return raw.connected;
        },
        {&raw}, {}, nullptr, 150);
    CHECK_FALSE(raw.connected);
    CHECK(h.events.empty());

    SUBCASE("nor with a made-up cookie")
    {
        RawClient forger(h.port);
        forger.Datagram(CookieMessage(COOKIE_ECHO, std::array<std::uint8_t, COOKIE_BYTES>{}));
        forger.Connect();
        h.PumpUntil(
            [&]
            {
                return forger.connected;
            },
            {&forger}, {}, nullptr, 150);
        CHECK_FALSE(forger.connected);
    }
    SUBCASE("an unpadded request gets no cookie")
    {
        RawClient asker(h.port);
        g_rawCookie.clear();
        const auto request = CookieRequest();
        asker.Datagram(std::span(request).first(8));
        h.PumpUntil(
            []
            {
                return !g_rawCookie.empty();
            },
            {&asker}, {}, nullptr, 50);
        CHECK(g_rawCookie.empty());
    }
}

TEST_CASE("Connections that stall or break the rules are dropped before the game hears of them")
{
    ServerHarness h;
    h.server.SetHandshakeTimeout(0.3);
    RawClient raw(h.port);
    REQUIRE(PassAddressCheck(h, raw));
    raw.Connect();
    h.PumpUntil(
        [&]
        {
            return raw.connected;
        },
        {&raw}, {});
    REQUIRE(raw.connected); // ENet is up: now for the key exchange

    SUBCASE("no key exchange")
    {
        const auto start = std::chrono::steady_clock::now();
        h.PumpUntil(
            [&]
            {
                return raw.disconnected;
            },
            {&raw}, {}, nullptr, 2000);
        CHECK(raw.disconnected);
        CHECK(std::chrono::steady_clock::now() - start > std::chrono::milliseconds(250));
    }
    SUBCASE("a malformed key exchange")
    {
        raw.Send(BytesOf("let me in"));
        h.PumpUntil(
            [&]
            {
                return raw.disconnected;
            },
            {&raw}, {});
        CHECK(raw.disconnected);
    }
    SUBCASE("a key exchange on the wrong channel")
    {
        ClientHandshake hs;
        raw.Send(hs.MakeHello(), CHANNEL_UNRELIABLE);
        h.PumpUntil(
            [&]
            {
                return raw.disconnected;
            },
            {&raw}, {});
        CHECK(raw.disconnected);
    }
    SUBCASE("game messages in the clear, or replayed, after a good exchange")
    {
        ClientHandshake hs;
        raw.Send(hs.MakeHello());
        h.PumpUntil(
            [&]
            {
                return !raw.received.empty();
            },
            {&raw}, {});
        REQUIRE(raw.received.size() == 1);
        std::string error;
        auto channel = hs.Finish(raw.received[0], h.server.IdentityKey(), nullptr, &error);
        REQUIRE_MESSAGE(channel, error);
        REQUIRE(h.Saw(TransportEvent::Type::CONNECTED));

        const auto ready = Encode(Ready{});
        const auto sealed = channel->Seal(CHANNEL_RELIABLE, ready);
        raw.Send(sealed);
        h.PumpUntil(
            [&]
            {
                return h.Saw(TransportEvent::Type::PACKET);
            },
            {&raw}, {});
        REQUIRE(h.Saw(TransportEvent::Type::PACKET));
        CHECK(h.events.back().bytes == ready);

        SUBCASE("in the clear")
        {
            raw.Send(ready);
        }
        SUBCASE("replayed")
        {
            raw.Send(sealed);
        }
        h.events.clear();
        h.PumpUntil(
            [&]
            {
                return raw.disconnected;
            },
            {&raw}, {});
        CHECK(raw.disconnected);
        CHECK_FALSE(h.Saw(TransportEvent::Type::PACKET));
        REQUIRE(h.Saw(TransportEvent::Type::DISCONNECTED));
        CHECK(h.events.back().reason == "a packet failed its check");
    }
}

// ---------------------------------------------------------------------------
// Fuzz: damaged input never crashes a decoder or the handshake. Deterministic,
// so a failure repeats; milestone 7 runs it under the sanitizers.
// ---------------------------------------------------------------------------

namespace
{

std::vector<std::vector<std::uint8_t>> FuzzSeeds(const sim::Defs& defs, const sim::Map& map)
{
    std::vector<std::vector<std::uint8_t>> seeds;
    const WireLoadout loadout{"medium", "blaster", "cannon", {"armor"}, "drone"};
    seeds.push_back(Encode(Hello{PROTOCOL_VERSION, "Ann", loadout, "Lobby"}));
    Welcome welcome;
    welcome.clientId = 7;
    welcome.mapName = "proving_ground";
    welcome.manifest.push_back({ManifestEntry::Kind::MODEL, "m", 1, {}});
    welcome.weapons.push_back({"cannon", "damage", 60.0f});
    seeds.push_back(Encode(welcome));
    seeds.push_back(Encode(Reject{"full"}));
    InputMessage input;
    input.frames.resize(3);
    seeds.push_back(Encode(input));
    seeds.push_back(Encode(LoadoutRequest{loadout}));
    seeds.push_back(Encode(LoadoutResult{}));
    RadarUpdate radar;
    radar.contacts.resize(2);
    seeds.push_back(Encode(radar));
    seeds.push_back(Encode(ContentRequest{{0, 1}}));
    seeds.push_back(Encode(ContentChunk{1, 4, {1, 2, 3}}));
    seeds.push_back(Encode(Ready{}));
    seeds.push_back(Encode(Joined{}));
    seeds.push_back(Encode(HudMessage{"hi"}));
    seeds.push_back(Encode(RoomListRequest{true}));
    RoomList rooms;
    rooms.rooms.resize(2);
    rooms.rooms[0].name = "Main";
    seeds.push_back(Encode(rooms));
    seeds.push_back(Encode(JoinRoom{}));
    seeds.push_back(Encode(LeaveRoom{}));
    seeds.push_back(Encode(RoomResult{}));
    seeds.push_back(Encode(CreateRoom{}));
    seeds.push_back(Encode(ChatSend{ChatChannel::DIRECT, "Bob", "hello there"}));
    seeds.push_back(Encode(ChatMessage{ChatChannel::TEAM, 3, "Ann", "", 1, "go go", false}));
    sim::World world(defs, map);
    world.AddTank("medium", "blaster", 0);
    world.AddTank("heavy", "blaster", 1);
    seeds.push_back(game::EncodeSnapshot({1, 0, 0}, game::CaptureSnapshot(world, {}), nullptr));
    seeds.push_back(sim::EncodeMap(map));
    return seeds;
}

void Mutate(std::vector<std::uint8_t>& bytes, std::mt19937& rng)
{
    const auto pick = [&](std::size_t n)
    {
        return static_cast<std::size_t>(rng() % std::max<std::size_t>(n, 1));
    };
    const int edits = 1 + static_cast<int>(rng() % 4);
    for (int e = 0; e < edits; ++e)
    {
        switch (rng() % 7)
        {
        case 0: // flip a bit
            if (!bytes.empty())
            {
                bytes[pick(bytes.size())] ^= static_cast<std::uint8_t>(1u << (rng() % 8));
            }
            break;
        case 1: // an interesting byte
            if (!bytes.empty())
            {
                static constexpr std::uint8_t INTERESTING[] = {0, 1, 0x7F, 0x80, 0xFF, 0xFE, 0x20};
                bytes[pick(bytes.size())] = INTERESTING[rng() % std::size(INTERESTING)];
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
            {
                bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(pick(bytes.size())));
            }
            break;
        case 5: // a huge length or count somewhere
            if (bytes.size() >= 4)
            {
                const std::size_t at = pick(bytes.size() - 3);
                for (int i = 0; i < 4; ++i)
                {
                    bytes[at + static_cast<std::size_t>(i)] = 0xFF;
                }
            }
            break;
        default: // random bytes
            for (std::size_t i = 0, n = pick(8); i < n && !bytes.empty(); ++i)
            {
                bytes[pick(bytes.size())] = static_cast<std::uint8_t>(rng());
            }
            break;
        }
    }
}

void FeedEverything(std::span<const std::uint8_t> bytes, const sim::Defs& defs, const game::WorldSnapshot& baseline,
                    const ServerIdentity& identity, ClientHandshake& client, SecureChannel& channel)
{
    (void)PeekType(bytes);
    (void)DecodeHello(bytes);
    (void)DecodeWelcome(bytes);
    (void)DecodeReject(bytes);
    (void)DecodeInput(bytes);
    (void)DecodeLoadoutRequest(bytes);
    (void)DecodeLoadoutResult(bytes);
    (void)DecodeRadarUpdate(bytes);
    (void)DecodeContentRequest(bytes);
    (void)DecodeContentChunk(bytes);
    (void)DecodeReady(bytes);
    (void)DecodeJoined(bytes);
    (void)DecodeHudMessage(bytes);
    (void)DecodeRoomListRequest(bytes);
    (void)DecodeRoomList(bytes);
    (void)DecodeJoinRoom(bytes);
    (void)DecodeLeaveRoom(bytes);
    (void)DecodeRoomResult(bytes);
    (void)DecodeCreateRoom(bytes);
    (void)DecodeChatSend(bytes);
    (void)DecodeChatMessage(bytes);
    (void)game::PeekSnapshotHeader(bytes);
    (void)game::DecodeSnapshot(bytes, nullptr, defs);
    (void)game::DecodeSnapshot(bytes, &baseline, defs);
    (void)sim::DecodeMap(bytes);
    std::string error;
    (void)AcceptClient(identity, bytes, &error);
    (void)client.Finish(bytes, std::nullopt, nullptr, &error);
    (void)channel.Open(CHANNEL_UNRELIABLE, bytes);
    (void)ParseCookieDatagram(bytes);
}

} // namespace

TEST_CASE("Fuzz: damaged packets never crash the decoders or the handshake")
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    std::string error;
    const auto defs = sim::LoadDefs(*dir, &error);
    REQUIRE_MESSAGE(defs, error);
    const auto compiled = sim::CompileMapFile(*dir / "maps" / "proving_ground.json", &error);
    REQUIRE_MESSAGE(compiled, error);
    const auto seeds = FuzzSeeds(*defs, compiled->map);
    sim::World world(*defs, compiled->map);
    world.AddTank("medium", "blaster", 0);
    const auto baseline = game::CaptureSnapshot(world, {});

    const ServerIdentity identity = MakeIdentity();
    ClientHandshake client;
    Pair p = Handshake(identity);
    std::vector<std::vector<std::uint8_t>> extraSeeds;
    extraSeeds.push_back(client.MakeHello());
    extraSeeds.push_back(AcceptClient(identity, client.MakeHello(), &error)->reply);
    extraSeeds.push_back(p.client.Seal(CHANNEL_UNRELIABLE, BytesOf("input")));
    extraSeeds.push_back(CookieRequest());
    extraSeeds.push_back(CookieMessage(COOKIE_REPLY, std::array<std::uint8_t, COOKIE_BYTES>{}));

    std::mt19937 rng(20261222);
    std::size_t cases = 0;
    const auto run = [&](const std::vector<std::uint8_t>& seed, int rounds)
    {
        FeedEverything(seed, *defs, baseline, identity, client, p.server);
        for (int i = 0; i < rounds; ++i)
        {
            auto bytes = seed;
            Mutate(bytes, rng);
            FeedEverything(bytes, *defs, baseline, identity, client, p.server);
            ++cases;
        }
    };
    for (const auto& seed : seeds)
    {
        run(seed, 400);
    }
    for (const auto& seed : extraSeeds)
    {
        run(seed, 400);
    }
    for (int i = 0; i < 500; ++i)
    { // noise
        std::vector<std::uint8_t> bytes(rng() % 300);
        for (auto& b : bytes)
        {
            b = static_cast<std::uint8_t>(rng());
        }
        if (!bytes.empty())
        {
            bytes[0] = static_cast<std::uint8_t>(rng() % 24); // mostly a real message type
        }
        FeedEverything(bytes, *defs, baseline, identity, client, p.server);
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
    for (int i = 0; i < 90; ++i)
    {
        crowd.push_back(std::make_unique<RawClient>(h.port));
        RawClient& raw = *crowd.back();
        g_rawCookie.clear();
        raw.Datagram(CookieRequest());
        h.PumpUntil(
            []
            {
                return !g_rawCookie.empty();
            },
            {&raw}, {});
        REQUIRE_FALSE(g_rawCookie.empty());
        for (int again = 0; again < 20; ++again) // repeating it gains nothing
        {
            raw.Datagram(CookieMessage(COOKIE_ECHO, g_rawCookie));
        }
        h.PumpUntil(
            []
            {
                return false;
            },
            {&raw}, {}, nullptr, 1);
    }
    EnetClientTransport client;
    REQUIRE(client.Connect("127.0.0.1", h.port));
    h.PumpUntil(
        [&]
        {
            return client.Connected();
        },
        {}, {&client});
    CHECK(client.Connected());
    // One of the first has been forgotten, and must be checked again.
    crowd.front()->Connect();
    h.PumpUntil(
        [&]
        {
            return crowd.front()->connected;
        },
        {crowd.front().get()}, {}, nullptr, 100);
    CHECK_FALSE(crowd.front()->connected);
    crowd.back()->Connect();
    h.PumpUntil(
        [&]
        {
            return crowd.back()->connected;
        },
        {crowd.back().get()}, {});
    CHECK(crowd.back()->connected);
}

TEST_CASE("Key exchanges are rationed per address")
{
    ServerHarness h; // 8 connections an address: 16 key exchanges at once, then 2 a second
    int connected = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 40; ++i)
    {
        EnetClientTransport client;
        std::vector<TransportEvent> events;
        REQUIRE(client.Connect("127.0.0.1", h.port));
        h.PumpUntil(
            [&]
            {
                return client.Connected() || !events.empty();
            },
            {}, {&client}, &events, 100);
        connected += client.Connected();
        client.Disconnect();
        h.PumpUntil(
            []
            {
                return false;
            },
            {}, {}, nullptr, 3);
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK(connected >= 16);
    CHECK(connected <= 17 + static_cast<int>(2.0 * seconds));
    CHECK(connected < 40);
}

TEST_CASE("A connection that stops answering can't outstay its welcome or hoard memory")
{
    ServerHarness h;
    h.server.SetCloseTimeout(0.3);
    EnetClientTransport client;
    REQUIRE(client.Connect("127.0.0.1", h.port));
    h.PumpUntil(
        [&]
        {
            return client.Connected() && h.Saw(TransportEvent::Type::CONNECTED);
        },
        {}, {&client});
    REQUIRE(h.Saw(TransportEvent::Type::CONNECTED));
    const std::uint32_t id = h.events.back().peerId;
    CHECK(h.server.AddressOf(id) != 0);
    h.events.clear();
    // From here on the client reads nothing.
    const std::vector<std::uint8_t> big(1024 * 1024, 7);
    SUBCASE("told to close")
    {
        h.server.Send(id, big, true);
        h.server.DisconnectLater(id);
        const auto start = std::chrono::steady_clock::now();
        h.PumpUntil(
            [&]
            {
                return h.Saw(TransportEvent::Type::DISCONNECTED);
            },
            {}, {}, nullptr, 2000);
        CHECK(h.Saw(TransportEvent::Type::DISCONNECTED));
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    }
    SUBCASE("sent more than it takes")
    {
        h.server.Send(id, big, true);
        const auto stats = h.server.Stats();
        REQUIRE(stats.size() == 1);
        CHECK(stats[0].queuedBytes >= big.size());
        for (int i = 0; i < 20; ++i)
        {
            h.server.Send(id, big, true);
        }
        CHECK(h.server.Stats().empty());
        h.PumpUntil(
            [&]
            {
                return h.Saw(TransportEvent::Type::DISCONNECTED);
            },
            {}, {}, nullptr, 10);
        CHECK(h.Saw(TransportEvent::Type::DISCONNECTED));
    }
    SUBCASE("taking it all: the count comes back to nothing")
    {
        h.server.Send(id, big, true);
        h.PumpUntil(
            [&]
            {
                return h.server.Stats().at(0).queuedBytes == 0;
            },
            {}, {&client}, nullptr, 3000);
        CHECK(h.server.Stats().at(0).queuedBytes == 0);
    }
}
