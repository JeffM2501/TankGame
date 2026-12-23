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

namespace {

struct SigningKey {
    net::PublicKey publicKey{};
    std::array<std::uint8_t, 64> secretKey{};
    SigningKey()
    {
        net::cryptoInit();
        crypto_sign_keypair(publicKey.data(), secretKey.data());
    }
};

net::PublicKey randomKey()
{
    net::cryptoInit();
    net::PublicKey k{};
    randombytes_buf(k.data(), k.size());
    return k;
}

constexpr std::int64_t kNow = 1'900'000'000;

net::Ticket ticketFor(const net::PublicKey& server, const net::PublicKey& connection, std::uint32_t keyId = 7,
                      const std::string& name = "Tester")
{
    net::Ticket t;
    t.keyId = keyId;
    randombytes_buf(t.id.data(), t.id.size());
    t.accountId = 42;
    t.serverKey = server;
    t.clientKey = connection;
    t.expires = kNow + 60;
    t.name = name;
    return t;
}

} // namespace

TEST_CASE("A join ticket passes all five checks, and fails each one alone")
{
    const SigningKey signer;
    const auto serverKey = randomKey();
    const auto connection = randomKey();
    net::TicketChecker checker(serverKey);
    checker.setKeys({{7, signer.publicKey}});
    using R = net::TicketChecker::Result;

    const auto good = signTicket(ticketFor(serverKey, connection), signer.secretKey);
    net::Ticket out;
    CHECK(checker.check(good, connection, kNow, &out) == R::Ok);
    CHECK(out.accountId == 42);
    CHECK(out.name == "Tester");
    CHECK(out.keyId == 7);

    // 5. Its id can't be used again (even on another connection's behalf).
    CHECK(checker.check(good, connection, kNow) == R::Reused);

    // 1. The signature: by a known key, over every byte.
    const SigningKey stranger;
    CHECK(checker.check(signTicket(ticketFor(serverKey, connection), stranger.secretKey), connection, kNow) ==
          R::BadSignature);
    CHECK(checker.check(signTicket(ticketFor(serverKey, connection, 8), signer.secretKey), connection, kNow) ==
          R::UnknownKey);
    const auto fresh = signTicket(ticketFor(serverKey, connection), signer.secretKey);
    for (std::size_t i = 4; i < fresh.size(); ++i) { // every byte past the magic, the signature too
        auto bad = fresh;
        bad[i] ^= 0x01;
        const auto result = checker.check(bad, connection, kNow);
        CHECK_MESSAGE((result == R::BadSignature || result == R::UnknownKey || result == R::Malformed), "byte ", i);
    }
    CHECK(checker.check(fresh, connection, kNow) == R::Ok); // the altered copies didn't use it up

    // 2. For this server.
    CHECK(checker.check(signTicket(ticketFor(randomKey(), connection), signer.secretKey), connection, kNow) ==
          R::OtherServer);
    // 3. Not expired (a little clock skew is allowed).
    auto old = ticketFor(serverKey, connection);
    old.expires = kNow - 31;
    CHECK(checker.check(signTicket(old, signer.secretKey), connection, kNow) == R::Expired);
    old.expires = kNow - 29;
    CHECK(checker.check(signTicket(old, signer.secretKey), connection, kNow) == R::Ok);
    // 4. For this connection's key.
    CHECK(checker.check(signTicket(ticketFor(serverKey, connection), signer.secretKey), randomKey(), kNow) ==
          R::OtherConnection);

    // Not a ticket at all.
    CHECK(checker.check({}, connection, kNow) == R::Malformed);
    auto truncated = fresh;
    truncated.pop_back();
    CHECK(checker.check(truncated, connection, kNow) == R::Malformed);
    auto longer = fresh;
    longer.push_back(0);
    CHECK(checker.check(longer, connection, kNow) == R::Malformed);
    auto magic = fresh;
    magic[0] = 'X';
    CHECK(checker.check(magic, connection, kNow) == R::Malformed);
}

TEST_CASE("Used ticket ids are forgotten only after their tickets expire")
{
    const SigningKey signer;
    const auto serverKey = randomKey();
    const auto connection = randomKey();
    net::TicketChecker checker(serverKey);
    checker.setKeys({{7, signer.publicKey}});
    const auto ticket = signTicket(ticketFor(serverKey, connection), signer.secretKey);
    REQUIRE(checker.check(ticket, connection, kNow) == net::TicketChecker::Result::Ok);
    // Much later the id is forgotten, but the ticket has expired by then anyway.
    CHECK(checker.check(ticket, connection, kNow + 1000) == net::TicketChecker::Result::Expired);
    CHECK(checker.check(ticket, connection, kNow + 10) == net::TicketChecker::Result::Reused);
}

TEST_CASE("The address proof: only the key's holder can answer, and only a real challenge")
{
    const auto identity = net::makeIdentity();
    std::array<std::uint8_t, 32> nonce{};
    randombytes_buf(nonce.data(), nonce.size());
    const auto challenge = net::addressProofChallenge(nonce);
    REQUIRE(challenge.size() == net::kProofChallengeBytes);
    const auto answer = net::answerAddressProof(identity, challenge);
    REQUIRE(answer);
    CHECK(answer->size() < challenge.size()); // no amplification
    CHECK(net::checkAddressProof(*answer, nonce, identity.publicKey));

    std::array<std::uint8_t, 32> otherNonce = nonce;
    otherNonce[0] ^= 1;
    CHECK_FALSE(net::checkAddressProof(*answer, otherNonce, identity.publicKey));
    CHECK_FALSE(net::checkAddressProof(*answer, nonce, net::makeIdentity().publicKey));
    auto spoiled = *answer;
    spoiled[10] ^= 1;
    CHECK_FALSE(net::checkAddressProof(spoiled, nonce, identity.publicKey));

    auto shortChallenge = challenge;
    shortChallenge.pop_back();
    CHECK_FALSE(net::answerAddressProof(identity, shortChallenge));
    auto otherKind = challenge;
    otherKind[4] = net::kCookieRequest;
    CHECK_FALSE(net::answerAddressProof(identity, otherKind));
}

TEST_CASE("A game server answers the address proof on its game port")
{
    net::EnetLibrary enet;
    REQUIRE(enet.ok());
    const auto identity = net::makeIdentity();
    net::EnetServerTransport server;
    server.setIdentity(identity);
    const std::uint16_t port = 27841;
    REQUIRE(server.listen(port, 4));

    ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    REQUIRE(socket != ENET_SOCKET_NULL);
    enet_socket_set_option(socket, ENET_SOCKOPT_NONBLOCK, 1);
    ENetAddress to{};
    enet_address_set_host_ip(&to, "127.0.0.1");
    to.port = port;
    std::array<std::uint8_t, 32> nonce{};
    randombytes_buf(nonce.data(), nonce.size());
    const auto challenge = net::addressProofChallenge(nonce);
    ENetBuffer out{};
    out.data = const_cast<std::uint8_t*>(challenge.data());
    out.dataLength = challenge.size();
    REQUIRE(enet_socket_send(socket, &to, &out, 1) == static_cast<int>(challenge.size()));

    std::array<std::uint8_t, 256> buffer{};
    int got = 0;
    std::vector<net::TransportEvent> events;
    for (int i = 0; i < 200 && got <= 0; ++i) {
        server.poll(events, 5);
        ENetBuffer in{};
        in.data = buffer.data();
        in.dataLength = buffer.size();
        ENetAddress from{};
        got = enet_socket_receive(socket, &from, &in, 1);
    }
    enet_socket_destroy(socket);
    REQUIRE(got > 0);
    CHECK(net::checkAddressProof(std::span(buffer).first(static_cast<std::size_t>(got)), nonce, identity.publicKey));
    server.shutdown();
}

namespace {

const sim::Defs& ticketDefs()
{
    static const sim::Defs d = [] {
        const auto dir = findDataDir();
        REQUIRE(dir);
        std::string error;
        auto loaded = sim::loadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

net::Hello helloWith(std::vector<std::uint8_t> ticket, const std::string& asked = "Impostor")
{
    net::Hello h;
    h.protocolVersion = net::kProtocolVersion;
    h.playerName = asked;
    h.loadout = game::toWire(ticketDefs().defaultLoadout("medium"));
    h.ticket = std::move(ticket);
    return h;
}

} // namespace

TEST_CASE("A server that checks tickets lets in only ticket holders, under the ticket's name")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    game::RoomManager rooms(ticketDefs(), *dir);
    std::string error;
    REQUIRE_MESSAGE(rooms.configure(game::ServerConfig{}, &error), error);

    const auto identity = net::makeIdentity();
    const SigningKey signer;
    net::TicketChecker checker(identity.publicKey);
    checker.setKeys({{7, signer.publicKey}});
    rooms.requireTickets(&checker, [] { return kNow; });

    std::map<std::uint32_t, std::string> rejected;
    std::map<std::uint32_t, bool> welcomed, dropped;
    const auto pump = [&] {
        for (const auto& p : rooms.takeOutgoing()) {
            const auto type = net::peekType(p.bytes);
            if (type == net::MessageType::Reject)
                rejected[p.clientId] = net::decodeReject(p.bytes)->reason;
            if (type == net::MessageType::Welcome)
                welcomed[p.clientId] = true;
            if (p.disconnectAfter)
                dropped[p.clientId] = true;
        }
    };

    // No ticket: refused, and told why.
    const auto keyA = randomKey();
    rooms.onConnect(1, keyA);
    rooms.onPacket(1, net::encode(helloWith({})));
    pump();
    CHECK(dropped[1]);
    CHECK(rejected[1].find("sign in") != std::string::npos);
    CHECK(rooms.roomOf(1) == nullptr);

    // A good ticket: in, as the ticket's name and account (not the Hello's name).
    const auto ticket = signTicket(ticketFor(identity.publicKey, keyA, 7, "Tester"), signer.secretKey);
    rooms.onConnect(2, keyA);
    rooms.onPacket(2, net::encode(helloWith(ticket)));
    pump();
    CHECK(welcomed[2]);
    CHECK(rooms.nameOf(2) == "Tester");
    CHECK(rooms.accountOf(2) == 42);

    // The same ticket again, on a connection with that key: used up.
    rooms.onConnect(3, keyA);
    rooms.onPacket(3, net::encode(helloWith(ticket)));
    pump();
    CHECK(dropped[3]);
    CHECK(rejected[3].find("already used") != std::string::npos);

    // A ticket for someone else's connection.
    rooms.onConnect(4, randomKey());
    rooms.onPacket(4, net::encode(helloWith(signTicket(ticketFor(identity.publicKey, keyA), signer.secretKey))));
    pump();
    CHECK(dropped[4]);
    CHECK(rejected[4].find("another connection") != std::string::npos);

    // A ticket for another server.
    const auto keyE = randomKey();
    rooms.onConnect(5, keyE);
    rooms.onPacket(5, net::encode(helloWith(signTicket(ticketFor(randomKey(), keyE), signer.secretKey))));
    pump();
    CHECK(rejected[5].find("another server") != std::string::npos);

    // A key the server doesn't have yet: refused, and the keys are fetched again.
    CHECK_FALSE(rooms.takeKeysWanted());
    rooms.onConnect(6, keyE);
    rooms.onPacket(6, net::encode(helloWith(signTicket(ticketFor(identity.publicKey, keyE, 9), signer.secretKey))));
    pump();
    CHECK(dropped[6]);
    CHECK(rooms.takeKeysWanted());
    CHECK_FALSE(rooms.takeKeysWanted());

    // The same account joining again from elsewhere: the older connection goes.
    const auto keyG = randomKey();
    rooms.onConnect(7, keyG);
    rooms.onPacket(7, net::encode(helloWith(signTicket(ticketFor(identity.publicKey, keyG, 7, "Tester"), signer.secretKey))));
    pump();
    CHECK(welcomed[7]);
    CHECK(dropped[2]);
    CHECK(rejected[2].find("again from somewhere else") != std::string::npos);
    CHECK(rooms.accountOf(7) == 42);
    CHECK(rooms.accountOf(2) == 0);
}

TEST_CASE("A server without tickets (no-auth) lets anyone in under their own name")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    game::RoomManager rooms(ticketDefs(), *dir);
    std::string error;
    REQUIRE_MESSAGE(rooms.configure(game::ServerConfig{}, &error), error);
    CHECK_FALSE(rooms.checksTickets());
    rooms.onConnect(1);
    rooms.onPacket(1, net::encode(helloWith({}, "Anyone")));
    (void)rooms.takeOutgoing();
    CHECK(rooms.nameOf(1) == "Anyone");
    CHECK(rooms.accountOf(1) == 0);
}

TEST_CASE("Signed server requests are signed as the central service checks them")
{
    const auto identity = net::makeIdentity();
    const std::string sig = online::ServerCentral::signRequest(identity, "POST", "/servers/heartbeat", 1234, "{}");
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

namespace {

// A client config whose "browser" signs in through the fake provider as
// `login`, following the real redirects (on a thread the caller joins).
online::CentralClient::Config fakeBrowserConfig(const std::string& central, const std::string& login,
                                                std::vector<std::thread>& browsers)
{
    online::CentralClient::Config cc;
    cc.serviceUrl = central;
    cc.rememberSession = false;
    cc.openUrl = [&browsers, central, login](const std::string& url) {
        static std::mutex mutex; // two players may sign in at once
        const std::lock_guard lock(mutex);
        browsers.emplace_back([url, central, login] {
          try {
            ix::HttpClient http;
            auto args = http.createRequest();
            args->followRedirects = false;
            const auto location = [](const ix::HttpResponsePtr& r) {
                const auto it = r->headers.find("Location");
                return it == r->headers.end() ? std::string() : it->second;
            };
            const auto authorize = location(http.get(url, args)); // -> the fake provider's page
            const auto q = online::parseQuery(authorize);
            args->extraHeaders["Content-Type"] = "application/x-www-form-urlencoded";
            const auto callback = location(http.post(central + "/fake-provider/authorize",
                                                     online::formBody({{"login", login},
                                                                       {"state", q.at("state")},
                                                                       {"redirect_uri", q.at("redirect_uri")},
                                                                       {"code_challenge", q.at("code_challenge")}}),
                                                     args));
            args->extraHeaders.clear();
            const auto loopback = location(http.get(callback, args)); // our callback -> the game's loopback
            http.get(loopback, args);
          } catch (const std::exception& e) {
            TG_WARN("the stand-in browser gave up: {}", e.what()); // the test then fails, rather than crashing
          }
        });
        return true;
    };
    return cc;
}

// Joins the stand-in browsers' threads however the test ends.
struct JoinThreads {
    std::vector<std::thread>& threads;
    ~JoinThreads()
    {
        for (auto& t : threads)
            if (t.joinable())
                t.join();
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
    REQUIRE(enet.ok());

    // The game server: transport, rooms that check tickets, and its link to the service.
    const auto dir = findDataDir();
    REQUIRE(dir);
    game::RoomManager rooms(ticketDefs(), *dir);
    std::string error;
    REQUIRE_MESSAGE(rooms.configure(game::ServerConfig{}, &error), error);
    const auto identity = net::makeIdentity();
    net::EnetServerTransport transport;
    transport.setIdentity(identity);
    const std::uint16_t port = 27842;
    REQUIRE(transport.listen(port, 8));
    net::TicketChecker checker(identity.publicKey);
    rooms.requireTickets(&checker);
    online::ServerCentral::Config sc;
    sc.serviceUrl = central;
    sc.identity = identity;
    sc.name = "E2E Server";
    sc.host = "127.0.0.1";
    sc.port = port;
    sc.heartbeatSeconds = 0.5;
    online::ServerCentral link(sc);
    link.start();

    // The player: signs in through the fake provider (a stand-in browser
    // following the real redirects).
    std::vector<std::thread> browsers;
    const JoinThreads joinBrowsers{browsers};
    online::CentralClient client(fakeBrowserConfig(central, "e2eplayer", browsers));

    std::vector<online::CentralEvent> seen;
    std::vector<net::TransportEvent> events;
    const auto pump = [&](const std::function<bool()>& done, double seconds) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < until) {
            events.clear();
            transport.poll(events, 5);
            for (auto& ev : events) {
                if (ev.type == net::TransportEvent::Type::Connected) {
                    net::PublicKey key{};
                    std::copy(ev.bytes.begin(), ev.bytes.end(), key.begin());
                    rooms.onConnect(ev.peerId, key);
                } else if (ev.type == net::TransportEvent::Type::Packet) {
                    rooms.onPacket(ev.peerId, ev.bytes);
                } else {
                    rooms.onDisconnect(ev.peerId);
                }
            }
            for (const auto& p : rooms.takeOutgoing())
                transport.send(p.clientId, p.bytes, p.reliable);
            transport.flush();
            if (auto keys = link.takeKeys())
                checker.setKeys(std::move(*keys));
            for (auto& e : client.poll())
                seen.push_back(std::move(e));
            if (done())
                return true;
        }
        return false;
    };
    const auto saw = [&](online::CentralEvent::Kind kind) {
        return std::any_of(seen.begin(), seen.end(), [&](const auto& e) { return e.kind == kind; });
    };
    const auto failures = [&] {
        std::string out;
        for (const auto& e : seen)
            if (e.kind == online::CentralEvent::Kind::Failed || e.kind == online::CentralEvent::Kind::JoinFailed)
                out += e.text + "; ";
        return out;
    };

    client.signIn("fake");
    REQUIRE_MESSAGE(pump([&] { return saw(online::CentralEvent::Kind::SignedIn); }, 20), failures());
    REQUIRE(pump([&] { return !link.claimCode().empty(); }, 10));
    client.claimServer(link.claimCode());
    REQUIRE_MESSAGE(pump([&] { return saw(online::CentralEvent::Kind::Claimed); }, 10), failures());
    REQUIRE_MESSAGE(pump([&] { return link.listed(); }, 20), "the server never got listed");

    // Listed, with its key.
    std::optional<online::ListedServer> listed;
    for (int attempt = 0; attempt < 10 && !listed; ++attempt) {
        seen.clear();
        client.listServers();
        REQUIRE(pump([&] { return saw(online::CentralEvent::Kind::Servers); }, 10));
        for (const auto& e : seen)
            for (const auto& s : e.servers)
                if (s.key == identity.publicKey)
                    listed = s;
    }
    REQUIRE(listed);
    CHECK(listed->name == "E2E Server");
    CHECK(listed->port == port);

    // A ticket bound to the client's connection key, and the join.
    net::EnetClientTransport player;
    seen.clear();
    client.join(listed->id, player.prepareKey());
    REQUIRE_MESSAGE(pump([&] { return saw(online::CentralEvent::Kind::Ticket); }, 10), failures());
    online::JoinTicket ticket;
    for (const auto& e : seen)
        if (e.kind == online::CentralEvent::Kind::Ticket)
            ticket = e.ticket;
    CHECK(ticket.key == identity.publicKey);
    REQUIRE(player.connect(ticket.address, ticket.port, ticket.key));
    bool welcomed = false;
    std::string rejected;
    std::vector<net::TransportEvent> playerEvents;
    REQUIRE(pump(
        [&] {
            playerEvents.clear();
            player.poll(playerEvents, 0);
            for (const auto& ev : playerEvents) {
                if (ev.type == net::TransportEvent::Type::Connected)
                    player.send(net::encode(helloWith(ticket.ticket)), true);
                if (ev.type == net::TransportEvent::Type::Packet) {
                    if (net::peekType(ev.bytes) == net::MessageType::Welcome)
                        welcomed = true;
                    if (net::peekType(ev.bytes) == net::MessageType::Reject)
                        rejected = net::decodeReject(ev.bytes)->reason;
                }
            }
            return welcomed || !rejected.empty();
        },
        15));
    CHECK_MESSAGE(welcomed, rejected);
    CHECK(rooms.nameOf(1) == "e2eplayer");

    player.disconnect();
    transport.shutdown();
}

TEST_CASE("Friends over the account service: requests, presence and chat, against a local central service" *
          doctest::skip(std::getenv("TG_CENTRAL_URL") == nullptr))
{
    const std::string central = std::getenv("TG_CENTRAL_URL");
    std::vector<std::thread> browsers;
    const JoinThreads joinBrowsers{browsers};
    // Fresh names each run (the fake provider makes an account per login).
    const std::string suffix = std::to_string(randombytes_uniform(900000) + 100000);
    online::CentralClient anna(fakeBrowserConfig(central, "anna" + suffix, browsers));
    online::CentralClient bert(fakeBrowserConfig(central, "bert" + suffix, browsers));

    std::vector<online::CentralEvent> a, b;
    const auto pump = [&](const std::function<bool()>& done, double seconds) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < until) {
            for (auto& e : anna.poll())
                a.push_back(std::move(e));
            for (auto& e : bert.poll())
                b.push_back(std::move(e));
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    const auto find = [](std::vector<online::CentralEvent>& events,
                         const std::function<bool(const online::CentralEvent&)>& match) -> online::CentralEvent* {
        for (auto& e : events)
            if (match(e))
                return &e;
        return nullptr;
    };
    const auto kind = [](online::CentralEvent::Kind k) {
        return [k](const online::CentralEvent& e) { return e.kind == k; };
    };
    const auto notices = [](const std::vector<online::CentralEvent>& events) {
        std::string out;
        for (const auto& e : events)
            if (e.kind == online::CentralEvent::Kind::FriendNotice || e.kind == online::CentralEvent::Kind::Failed)
                out += e.text + "; ";
        return out;
    };

    anna.signIn("fake");
    bert.signIn("fake");
    online::Account annaAccount, bertAccount;
    REQUIRE_MESSAGE(pump([&] { return find(a, kind(online::CentralEvent::Kind::SignedIn)) &&
                                      find(b, kind(online::CentralEvent::Kind::SignedIn)); }, 20),
                    (notices(a) + notices(b)));
    annaAccount = find(a, kind(online::CentralEvent::Kind::SignedIn))->account;
    bertAccount = find(b, kind(online::CentralEvent::Kind::SignedIn))->account;
    // Both sockets open.
    REQUIRE(pump([&] { return anna.socialOpen() && bert.socialOpen(); }, 10));

    // Stats: the season list, the leaderboard and Anna's own (no matches yet).
    anna.fetchStats();
    REQUIRE(pump([&] { return find(a, kind(online::CentralEvent::Kind::Stats)) != nullptr; }, 10));
    const online::StatsView stats = find(a, kind(online::CentralEvent::Kind::Stats))->stats; // a copy: `a` is cleared below
    CHECK(stats.season == stats.current);
    CHECK(stats.current.size() == 7);
    CHECK(stats.currentEnds > 0);
    REQUIRE(stats.mine);
    CHECK(stats.mine->matches == 0);
    CHECK(stats.mine->tier == "unranked");
    CHECK(stats.mine->placementLeft == 5);
    anna.fetchStats("1999-Q1"); // a season it doesn't list: the current one
    a.clear();
    REQUIRE(pump([&] { return find(a, kind(online::CentralEvent::Kind::Stats)) != nullptr; }, 10));
    CHECK(find(a, kind(online::CentralEvent::Kind::Stats))->stats.season == stats.current);

    // Anna asks; Bert hears of it and accepts.
    anna.requestFriend(bertAccount.displayName);
    REQUIRE_MESSAGE(pump([&] {
        return find(b, [&](const online::CentralEvent& e) {
            return e.kind == online::CentralEvent::Kind::Friends && e.friends.incoming.size() == 1;
        }) != nullptr;
    }, 10), notices(a));
    CHECK(find(b, [](const online::CentralEvent& e) {
              return e.kind == online::CentralEvent::Kind::Friends && !e.friends.incoming.empty();
          })->friends.incoming[0].id == annaAccount.id);
    a.clear();
    b.clear();
    bert.acceptFriend(annaAccount.id);
    REQUIRE(pump([&] {
        return find(a, [&](const online::CentralEvent& e) {
            return e.kind == online::CentralEvent::Kind::Friends && e.friends.friends.size() == 1;
        }) != nullptr;
    }, 10));

    // Where Anna is reaches Bert.
    anna.setWhere(0, true, "Gatehouse TDM");
    REQUIRE(pump([&] {
        return find(b, [&](const online::CentralEvent& e) {
            return e.kind == online::CentralEvent::Kind::Presence && e.presence.id == annaAccount.id &&
                   e.presence.online && e.presence.room == "Gatehouse TDM";
        }) != nullptr;
    }, 10));

    // Chat both ways, cleaned on the way.
    REQUIRE(anna.sendFriendChat(bertAccount.id, "  hello\x1b  Bert "));
    REQUIRE(pump([&] {
        return find(b, [&](const online::CentralEvent& e) {
            return e.kind == online::CentralEvent::Kind::FriendChat && !e.chat.outgoing && e.chat.text == "hello Bert";
        }) != nullptr;
    }, 10));
    CHECK(find(b, kind(online::CentralEvent::Kind::FriendChat))->chat.with == annaAccount.id);
    REQUIRE(pump([&] {
        return find(a, [&](const online::CentralEvent& e) {
            return e.kind == online::CentralEvent::Kind::FriendChat && e.chat.outgoing;
        }) != nullptr;
    }, 10));

    // Bert blocks Anna: friendship gone, chat refused.
    b.clear();
    a.clear();
    bert.block(annaAccount.id);
    REQUIRE(pump([&] {
        return find(b, [&](const online::CentralEvent& e) {
            return e.kind == online::CentralEvent::Kind::Friends && e.friends.blocked.size() == 1 &&
                   e.friends.friends.empty();
        }) != nullptr;
    }, 10));
    REQUIRE(anna.sendFriendChat(bertAccount.id, "hello?"));
    REQUIRE(pump([&] { return find(a, kind(online::CentralEvent::Kind::FriendChatRefused)) != nullptr; }, 10));
    CHECK(find(a, kind(online::CentralEvent::Kind::FriendChatRefused))->text == "not_friends");

    // Signing out closes the socket.
    bert.signOut();
    REQUIRE(pump([&] { return !bert.socialOpen() && find(b, kind(online::CentralEvent::Kind::SignedOut)); }, 10));
}
