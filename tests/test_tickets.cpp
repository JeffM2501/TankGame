// Phase 9 milestone 4: join tickets, the address proof, and game servers
// that only let in players the central service vouches for.

#include "core/Log.h"
#include "core/Paths.h"
#include "game/Protocol.h"
#include "game/RoomManager.h"
#include "net/Messages.h"
#include "net/Net.h"
#include "net/Ticket.h"
#include "net/Transport.h"
#include "online/CentralClient.h"
#include "online/Pkce.h"
#include "online/ServerCentral.h"
#include "sim/Defs.h"

#include <doctest/doctest.h>
#include <enet/enet.h>
#include <ixwebsocket/IXHttpClient.h>
#include <sodium.h>

#include <chrono>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <map>
#include <thread>

using namespace tg;

namespace
{

struct SigningKey
{
    net::PublicKey publicKey{};
    std::array<std::uint8_t, 64> secretKey{};
    SigningKey()
    {
        net::CryptoInit();
        crypto_sign_keypair(publicKey.data(), secretKey.data());
    }
};

net::PublicKey RandomKey()
{
    net::CryptoInit();
    net::PublicKey k{};
    randombytes_buf(k.data(), k.size());
    return k;
}

constexpr std::int64_t NOW = 1'900'000'000;

net::Ticket TicketFor(const net::PublicKey& server, const net::PublicKey& connection, std::uint32_t keyId = 7,
                      const std::string& name = "Tester")
{
    net::Ticket t;
    t.keyId = keyId;
    randombytes_buf(t.id.data(), t.id.size());
    t.accountId = 42;
    t.serverKey = server;
    t.clientKey = connection;
    t.expires = NOW + 60;
    t.name = name;
    return t;
}

} // namespace

TEST_CASE("A join ticket passes all five checks, and fails each one alone")
{
    const SigningKey signer;
    const auto serverKey = RandomKey();
    const auto connection = RandomKey();
    net::TicketChecker checker(serverKey);
    checker.SetKeys({{7, signer.publicKey}});
    using R = net::TicketChecker::Result;

    const auto good = SignTicket(TicketFor(serverKey, connection), signer.secretKey);
    net::Ticket out;
    CHECK(checker.Check(good, connection, NOW, &out) == R::OK);
    CHECK(out.accountId == 42);
    CHECK(out.name == "Tester");
    CHECK(out.keyId == 7);

    // 5. Its id can't be used again (even on another connection's behalf).
    CHECK(checker.Check(good, connection, NOW) == R::REUSED);

    // 1. The signature: by a known key, over every byte.
    const SigningKey stranger;
    CHECK(checker.Check(SignTicket(TicketFor(serverKey, connection), stranger.secretKey), connection, NOW) ==
          R::BAD_SIGNATURE);
    CHECK(checker.Check(SignTicket(TicketFor(serverKey, connection, 8), signer.secretKey), connection, NOW) ==
          R::UNKNOWN_KEY);
    const auto fresh = SignTicket(TicketFor(serverKey, connection), signer.secretKey);
    for (std::size_t i = 4; i < fresh.size(); ++i)
    { // every byte past the magic, the signature too
        auto bad = fresh;
        bad[i] ^= 0x01;
        const auto result = checker.Check(bad, connection, NOW);
        CHECK_MESSAGE((result == R::BAD_SIGNATURE || result == R::UNKNOWN_KEY || result == R::MALFORMED), "byte ", i);
    }
    CHECK(checker.Check(fresh, connection, NOW) == R::OK); // the altered copies didn't use it up

    // 2. For this server.
    CHECK(checker.Check(SignTicket(TicketFor(RandomKey(), connection), signer.secretKey), connection, NOW) ==
          R::OTHER_SERVER);
    // 3. Not expired (a little clock skew is allowed).
    auto old = TicketFor(serverKey, connection);
    old.expires = NOW - 31;
    CHECK(checker.Check(SignTicket(old, signer.secretKey), connection, NOW) == R::EXPIRED);
    old.expires = NOW - 29;
    CHECK(checker.Check(SignTicket(old, signer.secretKey), connection, NOW) == R::OK);
    // 4. For this connection's key.
    CHECK(checker.Check(SignTicket(TicketFor(serverKey, connection), signer.secretKey), RandomKey(), NOW) ==
          R::OTHER_CONNECTION);

    // Not a ticket at all.
    CHECK(checker.Check({}, connection, NOW) == R::MALFORMED);
    auto truncated = fresh;
    truncated.pop_back();
    CHECK(checker.Check(truncated, connection, NOW) == R::MALFORMED);
    auto longer = fresh;
    longer.push_back(0);
    CHECK(checker.Check(longer, connection, NOW) == R::MALFORMED);
    auto magic = fresh;
    magic[0] = 'X';
    CHECK(checker.Check(magic, connection, NOW) == R::MALFORMED);
}

TEST_CASE("Used ticket ids are forgotten only after their tickets expire")
{
    const SigningKey signer;
    const auto serverKey = RandomKey();
    const auto connection = RandomKey();
    net::TicketChecker checker(serverKey);
    checker.SetKeys({{7, signer.publicKey}});
    const auto ticket = SignTicket(TicketFor(serverKey, connection), signer.secretKey);
    REQUIRE(checker.Check(ticket, connection, NOW) == net::TicketChecker::Result::OK);
    // Much later the id is forgotten, but the ticket has expired by then anyway.
    CHECK(checker.Check(ticket, connection, NOW + 1000) == net::TicketChecker::Result::EXPIRED);
    CHECK(checker.Check(ticket, connection, NOW + 10) == net::TicketChecker::Result::REUSED);
}

TEST_CASE("The address proof: only the key's holder can answer, and only a real challenge")
{
    const auto identity = net::MakeIdentity();
    std::array<std::uint8_t, 32> nonce{};
    randombytes_buf(nonce.data(), nonce.size());
    const auto challenge = net::AddressProofChallenge(nonce);
    REQUIRE(challenge.size() == net::PROOF_CHALLENGE_BYTES);
    const auto answer = net::AnswerAddressProof(identity, challenge);
    REQUIRE(answer);
    CHECK(answer->size() < challenge.size()); // no amplification
    CHECK(net::CheckAddressProof(*answer, nonce, identity.publicKey));

    std::array<std::uint8_t, 32> otherNonce = nonce;
    otherNonce[0] ^= 1;
    CHECK_FALSE(net::CheckAddressProof(*answer, otherNonce, identity.publicKey));
    CHECK_FALSE(net::CheckAddressProof(*answer, nonce, net::MakeIdentity().publicKey));
    auto spoiled = *answer;
    spoiled[10] ^= 1;
    CHECK_FALSE(net::CheckAddressProof(spoiled, nonce, identity.publicKey));

    auto shortChallenge = challenge;
    shortChallenge.pop_back();
    CHECK_FALSE(net::AnswerAddressProof(identity, shortChallenge));
    auto otherKind = challenge;
    otherKind[4] = net::COOKIE_REQUEST;
    CHECK_FALSE(net::AnswerAddressProof(identity, otherKind));
}

TEST_CASE("A game server answers the address proof on its game port")
{
    net::EnetLibrary enet;
    REQUIRE(enet.Ok());
    const auto identity = net::MakeIdentity();
    net::EnetServerTransport server;
    server.SetIdentity(identity);
    const std::uint16_t port = 27841;
    REQUIRE(server.Listen(port, 4));

    ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    REQUIRE(socket != ENET_SOCKET_NULL);
    enet_socket_set_option(socket, ENET_SOCKOPT_NONBLOCK, 1);
    ENetAddress to{};
    enet_address_set_host_ip(&to, "127.0.0.1");
    to.port = port;
    std::array<std::uint8_t, 32> nonce{};
    randombytes_buf(nonce.data(), nonce.size());
    const auto challenge = net::AddressProofChallenge(nonce);
    ENetBuffer out{};
    out.data = const_cast<std::uint8_t*>(challenge.data());
    out.dataLength = challenge.size();
    REQUIRE(enet_socket_send(socket, &to, &out, 1) == static_cast<int>(challenge.size()));

    std::array<std::uint8_t, 256> buffer{};
    int got = 0;
    std::vector<net::TransportEvent> events;
    for (int i = 0; i < 200 && got <= 0; ++i)
    {
        server.Poll(events, 5);
        ENetBuffer in{};
        in.data = buffer.data();
        in.dataLength = buffer.size();
        ENetAddress from{};
        got = enet_socket_receive(socket, &from, &in, 1);
    }
    enet_socket_destroy(socket);
    REQUIRE(got > 0);
    CHECK(net::CheckAddressProof(std::span(buffer).first(static_cast<std::size_t>(got)), nonce, identity.publicKey));
    server.Shutdown();
}

namespace
{

const sim::Defs& TicketDefs()
{
    static const sim::Defs d = []
    {
        const auto dir = FindDataDir();
        REQUIRE(dir);
        std::string error;
        auto loaded = sim::LoadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

net::Hello HelloWith(std::vector<std::uint8_t> ticket, const std::string& asked = "Impostor")
{
    net::Hello h;
    h.protocolVersion = net::PROTOCOL_VERSION;
    h.playerName = asked;
    h.loadout = game::ToWire(TicketDefs().DefaultLoadout("medium"));
    h.ticket = std::move(ticket);
    return h;
}

} // namespace

TEST_CASE("A server that checks tickets lets in only ticket holders, under the ticket's name")
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    game::RoomManager rooms(TicketDefs(), *dir);
    std::string error;
    REQUIRE_MESSAGE(rooms.Configure(game::ServerConfig{}, &error), error);

    const auto identity = net::MakeIdentity();
    const SigningKey signer;
    net::TicketChecker checker(identity.publicKey);
    checker.SetKeys({{7, signer.publicKey}});
    rooms.RequireTickets(&checker,
                         []
                         {
                             return NOW;
                         });

    std::map<std::uint32_t, std::string> rejected;
    std::map<std::uint32_t, bool> welcomed, dropped;
    const auto pump = [&]
    {
        for (const auto& p : rooms.TakeOutgoing())
        {
            const auto type = net::PeekType(p.bytes);
            if (type == net::MessageType::REJECT)
            {
                rejected[p.clientId] = net::DecodeReject(p.bytes)->reason;
            }
            if (type == net::MessageType::WELCOME)
            {
                welcomed[p.clientId] = true;
            }
            if (p.disconnectAfter)
            {
                dropped[p.clientId] = true;
            }
        }
    };

    // No ticket: refused, and told why.
    const auto keyA = RandomKey();
    rooms.OnConnect(1, keyA);
    rooms.OnPacket(1, net::Encode(HelloWith({})));
    pump();
    CHECK(dropped[1]);
    CHECK(rejected[1].find("sign in") != std::string::npos);
    CHECK(rooms.RoomOf(1) == nullptr);

    // A good ticket: in, as the ticket's name and account (not the Hello's name).
    const auto ticket = SignTicket(TicketFor(identity.publicKey, keyA, 7, "Tester"), signer.secretKey);
    rooms.OnConnect(2, keyA);
    rooms.OnPacket(2, net::Encode(HelloWith(ticket)));
    pump();
    CHECK(welcomed[2]);
    CHECK(rooms.NameOf(2) == "Tester");
    CHECK(rooms.AccountOf(2) == 42);

    // The same ticket again, on a connection with that key: used up.
    rooms.OnConnect(3, keyA);
    rooms.OnPacket(3, net::Encode(HelloWith(ticket)));
    pump();
    CHECK(dropped[3]);
    CHECK(rejected[3].find("already used") != std::string::npos);

    // A ticket for someone else's connection.
    rooms.OnConnect(4, RandomKey());
    rooms.OnPacket(4, net::Encode(HelloWith(SignTicket(TicketFor(identity.publicKey, keyA), signer.secretKey))));
    pump();
    CHECK(dropped[4]);
    CHECK(rejected[4].find("another connection") != std::string::npos);

    // A ticket for another server.
    const auto keyE = RandomKey();
    rooms.OnConnect(5, keyE);
    rooms.OnPacket(5, net::Encode(HelloWith(SignTicket(TicketFor(RandomKey(), keyE), signer.secretKey))));
    pump();
    CHECK(rejected[5].find("another server") != std::string::npos);

    // A key the server doesn't have yet: refused, and the keys are fetched again.
    CHECK_FALSE(rooms.TakeKeysWanted());
    rooms.OnConnect(6, keyE);
    rooms.OnPacket(6, net::Encode(HelloWith(SignTicket(TicketFor(identity.publicKey, keyE, 9), signer.secretKey))));
    pump();
    CHECK(dropped[6]);
    CHECK(rooms.TakeKeysWanted());
    CHECK_FALSE(rooms.TakeKeysWanted());

    // The same account joining again from elsewhere: the older connection goes.
    const auto keyG = RandomKey();
    rooms.OnConnect(7, keyG);
    rooms.OnPacket(
        7, net::Encode(HelloWith(SignTicket(TicketFor(identity.publicKey, keyG, 7, "Tester"), signer.secretKey))));
    pump();
    CHECK(welcomed[7]);
    CHECK(dropped[2]);
    CHECK(rejected[2].find("again from somewhere else") != std::string::npos);
    CHECK(rooms.AccountOf(7) == 42);
    CHECK(rooms.AccountOf(2) == 0);
}

TEST_CASE("A server without tickets (no-auth) lets anyone in under their own name")
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    game::RoomManager rooms(TicketDefs(), *dir);
    std::string error;
    REQUIRE_MESSAGE(rooms.Configure(game::ServerConfig{}, &error), error);
    CHECK_FALSE(rooms.ChecksTickets());
    rooms.OnConnect(1);
    rooms.OnPacket(1, net::Encode(HelloWith({}, "Anyone")));
    (void)rooms.TakeOutgoing();
    CHECK(rooms.NameOf(1) == "Anyone");
    CHECK(rooms.AccountOf(1) == 0);
}

TEST_CASE("Signed server requests are signed as the central service checks them")
{
    const auto identity = net::MakeIdentity();
    const std::string sig = online::ServerCentral::SignRequest(identity, "POST", "/servers/heartbeat", 1234, "{}");
    REQUIRE(sig.size() == 128);
    std::array<std::uint8_t, 64> bytes{};
    std::size_t length = 0;
    REQUIRE(sodium_hex2bin(bytes.data(), bytes.size(), sig.data(), sig.size(), nullptr, &length, nullptr) == 0);
    // "{}" hashes to 44136fa3...; the text is what Servers.cs rebuilds.
    const std::string text = "TankGame server request v1\nPOST\n/servers/heartbeat\n1234\n"
                             "44136fa355b3678a1146ad16f7e8649e94fb4fc21fe77e8310c060f61caaff8a";
    CHECK(crypto_sign_verify_detached(bytes.data(), reinterpret_cast<const unsigned char*>(text.data()), text.size(),
                                      identity.publicKey.data()) == 0);
}

namespace
{

// A client config whose "browser" signs in through the fake provider as
// `login`, following the real redirects (on a thread the caller joins).
online::CentralClient::Config FakeBrowserConfig(const std::string& central, const std::string& login,
                                                std::vector<std::thread>& browsers)
{
    online::CentralClient::Config cc;
    cc.serviceUrl = central;
    cc.rememberSession = false;
    cc.openUrl = [&browsers, central, login](const std::string& url)
    {
        static std::mutex mutex; // two players may sign in at once
        const std::lock_guard lock(mutex);
        browsers.emplace_back(
            [url, central, login]
            {
                try
                {
                    ix::HttpClient http;
                    auto args = http.createRequest();
                    args->followRedirects = false;
                    const auto location = [](const ix::HttpResponsePtr& r)
                    {
                        const auto it = r->headers.find("Location");
                        return it == r->headers.end() ? std::string() : it->second;
                    };
                    const auto authorize = location(http.get(url, args)); // -> the fake provider's page
                    const auto q = online::ParseQuery(authorize);
                    args->extraHeaders["Content-Type"] = "application/x-www-form-urlencoded";
                    const auto callback =
                        location(http.post(central + "/fake-provider/authorize",
                                           online::FormBody({{"login", login},
                                                             {"state", q.at("state")},
                                                             {"redirect_uri", q.at("redirect_uri")},
                                                             {"code_challenge", q.at("code_challenge")}}),
                                           args));
                    args->extraHeaders.clear();
                    const auto loopback = location(http.get(callback, args)); // our callback -> the game's loopback
                    http.get(loopback, args);
                }
                catch (const std::exception& e)
                {
                    TG_WARN("the stand-in browser gave up: {}", e.what()); // the test then fails, rather than crashing
                }
            });
        return true;
    };
    return cc;
}

// Joins the stand-in browsers' threads however the test ends.
struct JoinThreads
{
    std::vector<std::thread>& threads;
    ~JoinThreads()
    {
        for (auto& t : threads)
        {
            if (t.joinable())
            {
                t.join();
            }
        }
    }
};

} // namespace

// The whole thing against a real central service: run one in the Development
// environment (fake provider, servers approved when claimed, loopback
// addresses allowed) on a fresh database and set TG_CENTRAL_URL, e.g.
//   dotnet run --project services/central/TankGame.Central --launch-profile Development
//       --ConnectionStrings:Central "Host=127.0.0.1;Database=tankgame_e2e;Username=tankgame_test"
//   set TG_CENTRAL_URL=http://127.0.0.1:5080 & tests -tc="*central service*"
TEST_CASE("Sign in, claim a server, see it listed, get a ticket and join it, against a local central service" *
          doctest::skip(std::getenv("TG_CENTRAL_URL") == nullptr))
{
    const std::string central = std::getenv("TG_CENTRAL_URL");
    net::EnetLibrary enet;
    REQUIRE(enet.Ok());

    // The game server: transport, rooms that check tickets, and its link to the service.
    const auto dir = FindDataDir();
    REQUIRE(dir);
    game::RoomManager rooms(TicketDefs(), *dir);
    std::string error;
    REQUIRE_MESSAGE(rooms.Configure(game::ServerConfig{}, &error), error);
    const auto identity = net::MakeIdentity();
    net::EnetServerTransport transport;
    transport.SetIdentity(identity);
    const std::uint16_t port = 27842;
    REQUIRE(transport.Listen(port, 8));
    net::TicketChecker checker(identity.publicKey);
    rooms.RequireTickets(&checker);
    online::ServerCentral::Config sc;
    sc.serviceUrl = central;
    sc.identity = identity;
    sc.name = "E2E Server";
    sc.host = "127.0.0.1";
    sc.port = port;
    sc.heartbeatSeconds = 0.5;
    online::ServerCentral link(sc);
    link.Start();

    // The player: signs in through the fake provider (a stand-in browser
    // following the real redirects).
    std::vector<std::thread> browsers;
    const JoinThreads joinBrowsers{browsers};
    online::CentralClient client(FakeBrowserConfig(central, "e2eplayer", browsers));

    std::vector<online::CentralEvent> seen;
    std::vector<net::TransportEvent> events;
    const auto pump = [&](const std::function<bool()>& done, double seconds)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < until)
        {
            events.clear();
            transport.Poll(events, 5);
            for (auto& ev : events)
            {
                if (ev.type == net::TransportEvent::Type::CONNECTED)
                {
                    net::PublicKey key{};
                    std::copy(ev.bytes.begin(), ev.bytes.end(), key.begin());
                    rooms.OnConnect(ev.peerId, key);
                }
                else if (ev.type == net::TransportEvent::Type::PACKET)
                {
                    rooms.OnPacket(ev.peerId, ev.bytes);
                }
                else
                {
                    rooms.OnDisconnect(ev.peerId);
                }
            }
            for (const auto& p : rooms.TakeOutgoing())
            {
                transport.Send(p.clientId, p.bytes, p.reliable);
            }
            transport.Flush();
            if (auto keys = link.TakeKeys())
            {
                checker.SetKeys(std::move(*keys));
            }
            for (auto& e : client.Poll())
            {
                seen.push_back(std::move(e));
            }
            if (done())
            {
                return true;
            }
        }
        return false;
    };
    const auto saw = [&](online::CentralEvent::Kind kind)
    {
        return std::any_of(seen.begin(), seen.end(),
                           [&](const auto& e)
                           {
                               return e.kind == kind;
                           });
    };
    const auto failures = [&]
    {
        std::string out;
        for (const auto& e : seen)
        {
            if (e.kind == online::CentralEvent::Kind::FAILED || e.kind == online::CentralEvent::Kind::JOIN_FAILED)
            {
                out += e.text + "; ";
            }
        }
        return out;
    };

    client.SignIn("fake");
    REQUIRE_MESSAGE(pump(
                        [&]
                        {
                            return saw(online::CentralEvent::Kind::SIGNED_IN);
                        },
                        20),
                    failures());
    REQUIRE(pump(
        [&]
        {
            return !link.ClaimCode().empty();
        },
        10));
    client.ClaimServer(link.ClaimCode());
    REQUIRE_MESSAGE(pump(
                        [&]
                        {
                            return saw(online::CentralEvent::Kind::CLAIMED);
                        },
                        10),
                    failures());
    REQUIRE_MESSAGE(pump(
                        [&]
                        {
                            return link.Listed();
                        },
                        20),
                    "the server never got listed");

    // Listed, with its key.
    std::optional<online::ListedServer> listed;
    for (int attempt = 0; attempt < 10 && !listed; ++attempt)
    {
        seen.clear();
        client.ListServers();
        REQUIRE(pump(
            [&]
            {
                return saw(online::CentralEvent::Kind::SERVERS);
            },
            10));
        for (const auto& e : seen)
        {
            for (const auto& s : e.servers)
            {
                if (s.key == identity.publicKey)
                {
                    listed = s;
                }
            }
        }
    }
    REQUIRE(listed);
    CHECK(listed->name == "E2E Server");
    CHECK(listed->port == port);

    // A ticket bound to the client's connection key, and the join.
    net::EnetClientTransport player;
    seen.clear();
    client.Join(listed->id, player.PrepareKey());
    REQUIRE_MESSAGE(pump(
                        [&]
                        {
                            return saw(online::CentralEvent::Kind::TICKET);
                        },
                        10),
                    failures());
    online::JoinTicket ticket;
    for (const auto& e : seen)
    {
        if (e.kind == online::CentralEvent::Kind::TICKET)
        {
            ticket = e.ticket;
        }
    }
    CHECK(ticket.key == identity.publicKey);
    REQUIRE(player.Connect(ticket.address, ticket.port, ticket.key));
    bool welcomed = false;
    std::string rejected;
    std::vector<net::TransportEvent> playerEvents;
    REQUIRE(pump(
        [&]
        {
            playerEvents.clear();
            player.Poll(playerEvents, 0);
            for (const auto& ev : playerEvents)
            {
                if (ev.type == net::TransportEvent::Type::CONNECTED)
                {
                    player.Send(net::Encode(HelloWith(ticket.ticket)), true);
                }
                if (ev.type == net::TransportEvent::Type::PACKET)
                {
                    if (net::PeekType(ev.bytes) == net::MessageType::WELCOME)
                    {
                        welcomed = true;
                    }
                    if (net::PeekType(ev.bytes) == net::MessageType::REJECT)
                    {
                        rejected = net::DecodeReject(ev.bytes)->reason;
                    }
                }
            }
            return welcomed || !rejected.empty();
        },
        15));
    CHECK_MESSAGE(welcomed, rejected);
    CHECK(rooms.NameOf(1) == "e2eplayer");

    player.Disconnect();
    transport.Shutdown();
}

TEST_CASE("Friends over the account service: requests, presence and chat, against a local central service" *
          doctest::skip(std::getenv("TG_CENTRAL_URL") == nullptr))
{
    const std::string central = std::getenv("TG_CENTRAL_URL");
    std::vector<std::thread> browsers;
    const JoinThreads joinBrowsers{browsers};
    // Fresh names each run (the fake provider makes an account per login).
    const std::string suffix = std::to_string(randombytes_uniform(900000) + 100000);
    online::CentralClient anna(FakeBrowserConfig(central, "anna" + suffix, browsers));
    online::CentralClient bert(FakeBrowserConfig(central, "bert" + suffix, browsers));

    std::vector<online::CentralEvent> a, b;
    const auto pump = [&](const std::function<bool()>& done, double seconds)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < until)
        {
            for (auto& e : anna.Poll())
            {
                a.push_back(std::move(e));
            }
            for (auto& e : bert.Poll())
            {
                b.push_back(std::move(e));
            }
            if (done())
            {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    const auto find = [](std::vector<online::CentralEvent>& events,
                         const std::function<bool(const online::CentralEvent&)>& match) -> online::CentralEvent*
    {
        for (auto& e : events)
        {
            if (match(e))
            {
                return &e;
            }
        }
        return nullptr;
    };
    const auto kind = [](online::CentralEvent::Kind k)
    {
        return [k](const online::CentralEvent& e)
        {
            return e.kind == k;
        };
    };
    const auto notices = [](const std::vector<online::CentralEvent>& events)
    {
        std::string out;
        for (const auto& e : events)
        {
            if (e.kind == online::CentralEvent::Kind::FRIEND_NOTICE || e.kind == online::CentralEvent::Kind::FAILED)
            {
                out += e.text + "; ";
            }
        }
        return out;
    };

    anna.SignIn("fake");
    bert.SignIn("fake");
    online::Account annaAccount, bertAccount;
    REQUIRE_MESSAGE(pump(
                        [&]
                        {
                            return find(a, kind(online::CentralEvent::Kind::SIGNED_IN)) &&
                                   find(b, kind(online::CentralEvent::Kind::SIGNED_IN));
                        },
                        20),
                    (notices(a) + notices(b)));
    annaAccount = find(a, kind(online::CentralEvent::Kind::SIGNED_IN))->account;
    bertAccount = find(b, kind(online::CentralEvent::Kind::SIGNED_IN))->account;
    // Both sockets open.
    REQUIRE(pump(
        [&]
        {
            return anna.SocialOpen() && bert.SocialOpen();
        },
        10));

    // Stats: the season list, the leaderboard and Anna's own (no matches yet).
    anna.FetchStats();
    REQUIRE(pump(
        [&]
        {
            return find(a, kind(online::CentralEvent::Kind::STATS)) != nullptr;
        },
        10));
    const online::StatsView stats =
        find(a, kind(online::CentralEvent::Kind::STATS))->stats; // a copy: `a` is cleared below
    CHECK(stats.season == stats.current);
    CHECK(stats.current.size() == 7);
    CHECK(stats.currentEnds > 0);
    REQUIRE(stats.mine);
    CHECK(stats.mine->matches == 0);
    CHECK(stats.mine->tier == "unranked");
    CHECK(stats.mine->placementLeft == 5);
    anna.FetchStats("1999-Q1"); // a season it doesn't list: the current one
    a.clear();
    REQUIRE(pump(
        [&]
        {
            return find(a, kind(online::CentralEvent::Kind::STATS)) != nullptr;
        },
        10));
    CHECK(find(a, kind(online::CentralEvent::Kind::STATS))->stats.season == stats.current);

    // Anna asks; Bert hears of it and accepts.
    anna.RequestFriend(bertAccount.displayName);
    REQUIRE_MESSAGE(pump(
                        [&]
                        {
                            return find(b,
                                        [&](const online::CentralEvent& e)
                                        {
                                            return e.kind == online::CentralEvent::Kind::FRIENDS &&
                                                   e.friends.incoming.size() == 1;
                                        }) != nullptr;
                        },
                        10),
                    notices(a));
    CHECK(find(b,
               [](const online::CentralEvent& e)
               {
                   return e.kind == online::CentralEvent::Kind::FRIENDS && !e.friends.incoming.empty();
               })
              ->friends.incoming[0]
              .id == annaAccount.id);
    a.clear();
    b.clear();
    bert.AcceptFriend(annaAccount.id);
    REQUIRE(pump(
        [&]
        {
            return find(a,
                        [&](const online::CentralEvent& e)
                        {
                            return e.kind == online::CentralEvent::Kind::FRIENDS && e.friends.friends.size() == 1;
                        }) != nullptr;
        },
        10));

    // Where Anna is reaches Bert.
    anna.SetWhere(0, true, "Gatehouse TDM");
    REQUIRE(pump(
        [&]
        {
            return find(b,
                        [&](const online::CentralEvent& e)
                        {
                            return e.kind == online::CentralEvent::Kind::PRESENCE && e.presence.id == annaAccount.id &&
                                   e.presence.online && e.presence.room == "Gatehouse TDM";
                        }) != nullptr;
        },
        10));

    // Chat both ways, cleaned on the way.
    REQUIRE(anna.SendFriendChat(bertAccount.id, "  hello\x1b  Bert "));
    REQUIRE(pump(
        [&]
        {
            return find(b,
                        [&](const online::CentralEvent& e)
                        {
                            return e.kind == online::CentralEvent::Kind::FRIEND_CHAT && !e.chat.outgoing &&
                                   e.chat.text == "hello Bert";
                        }) != nullptr;
        },
        10));
    CHECK(find(b, kind(online::CentralEvent::Kind::FRIEND_CHAT))->chat.with == annaAccount.id);
    REQUIRE(pump(
        [&]
        {
            return find(a,
                        [&](const online::CentralEvent& e)
                        {
                            return e.kind == online::CentralEvent::Kind::FRIEND_CHAT && e.chat.outgoing;
                        }) != nullptr;
        },
        10));

    // Bert blocks Anna: friendship gone, chat refused.
    b.clear();
    a.clear();
    bert.Block(annaAccount.id);
    REQUIRE(pump(
        [&]
        {
            return find(b,
                        [&](const online::CentralEvent& e)
                        {
                            return e.kind == online::CentralEvent::Kind::FRIENDS && e.friends.blocked.size() == 1 &&
                                   e.friends.friends.empty();
                        }) != nullptr;
        },
        10));
    REQUIRE(anna.SendFriendChat(bertAccount.id, "hello?"));
    REQUIRE(pump(
        [&]
        {
            return find(a, kind(online::CentralEvent::Kind::FRIEND_CHAT_REFUSED)) != nullptr;
        },
        10));
    CHECK(find(a, kind(online::CentralEvent::Kind::FRIEND_CHAT_REFUSED))->text == "not_friends");

    // Signing out closes the socket.
    bert.SignOut();
    REQUIRE(pump(
        [&]
        {
            return !bert.SocialOpen() && find(b, kind(online::CentralEvent::Kind::SIGNED_OUT));
        },
        10));
}
