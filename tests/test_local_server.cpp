// Matches against bots: the client's own server (game/LocalServer.h), joined over a real connection
// and stepped in memory, as the browser version does.

#include "core/FixedTimestep.h"
#include "core/Paths.h"
#include "game/ClientSession.h"
#include "game/LocalServer.h"
#include "game/Protocol.h"
#include "net/MemoryTransport.h"
#include "net/Net.h"
#include "net/Transport.h"
#include "sim/Defs.h"
#include "sim/MapBinary.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using namespace tg;

namespace
{

game::RoomSpec BotRoom(const std::string& map, sim::GameMode mode, int bots)
{
    game::RoomSpec room;
    room.name = "Bots";
    room.map = map;
    room.mode = mode;
    room.bots = bots;
    room.botSkill = game::BotSkill::EASY;
    return room;
}

} // namespace

TEST_CASE("A match against bots: joined, played and left")
{
    const net::EnetLibrary enet;
    REQUIRE(enet.Ok());
    const auto dir = FindDataDir();
    REQUIRE(dir);
    std::string error;
    const auto defs = sim::LoadDefs(*dir, &error);
    REQUIRE_MESSAGE(defs, error);

    using Runs = game::LocalServer::Runs;
    Runs runs = Runs::THREADED;
    SUBCASE("on a thread, over UDP") {}
    SUBCASE("stepped, in memory")
    {
        runs = Runs::STEPPED;
    }

    // Rooms that can't be built say why.
    CHECK_FALSE(
        game::LocalServer::Start(*defs, *dir, BotRoom("no_such_map", sim::GameMode::FREE_FOR_ALL, 1), &error, runs));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(game::LocalServer::Start(*defs, *dir, BotRoom("proving_ground", sim::GameMode::CAPTURE_THE_FLAG, 1),
                                         &error, runs));
    CHECK(error.find("flag") != std::string::npos);

    auto server =
        game::LocalServer::Start(*defs, *dir, BotRoom("gatehouse", sim::GameMode::TEAM_DEATHMATCH, 7), &error, runs);
    REQUIRE_MESSAGE(server, error);
    CHECK(server->Stepped() == (runs == Runs::STEPPED));
    CHECK((server->Port() != 0) == (runs == Runs::THREADED));

    const auto connection = server->MakeClientTransport();
    net::ClientTransport& transport = *connection;
    REQUIRE(transport.Connect("127.0.0.1", server->Port()));
    net::Hello hello;
    hello.protocolVersion = net::PROTOCOL_VERSION;
    hello.playerName = "newcomer";
    hello.loadout = game::ToWire(defs->DefaultLoadout("medium"));
    game::ClientSession session(*defs, hello);

    std::vector<net::TransportEvent> events;
    bool lost = false;
    const auto pumpUntil = [&](auto&& done)
    {
        const double deadline = MonotonicSeconds() + 10.0;
        while (!done() && !lost && MonotonicSeconds() < deadline)
        {
            server->Step();
            events.clear();
            transport.Poll(events, 5);
            for (const auto& ev : events)
            {
                if (ev.type == net::TransportEvent::Type::CONNECTED)
                {
                    transport.Send(session.HelloPacket(), true);
                }
                else if (ev.type == net::TransportEvent::Type::PACKET)
                {
                    session.OnPacket(ev.bytes);
                }
                else
                {
                    lost = true;
                }
            }
        }
        return done();
    };
    using State = game::ClientSession::State;
    REQUIRE(pumpUntil(
        [&]
        {
            return session.GetState() != State::CONNECTING;
        }));
    REQUIRE_MESSAGE(session.GetState() != State::REJECTED, session.RejectReason());
    CHECK(session.GetWelcome().teams == 2);

    const auto source = sim::LoadMapFile(*dir / "maps" / "gatehouse.json", &error);
    REQUIRE_MESSAGE(source, error);
    transport.Send(session.Start(*source), true);
    REQUIRE(pumpUntil(
        [&]
        {
            return session.GetState() == State::PLAYING;
        }));
    CHECK(session.LocalTankId() != 0);
    // The match goes on: news of it keeps coming.
    const std::uint64_t snapshots = session.Stats().snapshotsReceived;
    CHECK(pumpUntil(
        [&]
        {
            return session.Stats().snapshotsReceived > snapshots + 10;
        }));
    CHECK_FALSE(lost);

    // Leaving stops it at once, and the next match starts afresh.
    transport.Disconnect();
    const double before = MonotonicSeconds();
    server.reset();
    CHECK(MonotonicSeconds() - before < 2.0);
    server = game::LocalServer::Start(*defs, *dir, BotRoom("proving_ground", sim::GameMode::FREE_FOR_ALL, 1), &error, runs);
    CHECK_MESSAGE(server, error);
}

TEST_CASE("The transport in memory")
{
    using Type = net::TransportEvent::Type;
    const std::vector<std::uint8_t> one{1, 2, 3}, two{4};
    std::vector<net::TransportEvent> events;

    auto server = std::make_unique<net::MemoryServerTransport>();
    const auto client = server->MakeClient();
    const auto other = server->MakeClient();
    client->Send(one, true); // not connected: goes nowhere
    server->Poll(events);
    CHECK(events.empty());

    REQUIRE(client->Connect("", 0));
    CHECK(client->Connected());
    CHECK_FALSE(other->Connect("", 0)); // one at a time
    client->Send(one, true);
    client->Send(two, false);
    server->Poll(events);
    REQUIRE(events.size() == 3);
    CHECK(events[0].type == Type::CONNECTED);
    CHECK(events[1].bytes == one); // in order
    CHECK(events[2].bytes == two);
    const std::uint32_t peer = events[0].peerId;
    CHECK(events[2].peerId == peer);
    CHECK(server->AddressOf(peer) != 0);
    CHECK(server->AddressOf(peer + 1) == 0);

    server->Send(peer + 1, one, true); // nobody
    server->Send(peer, one, true);
    REQUIRE(server->Stats().size() == 1);
    CHECK(server->Stats()[0].queuedBytes == one.size());
    server->DisconnectLater(peer); // what was sent still arrives, then the end
    events.clear();
    client->Poll(events);
    REQUIRE(events.size() == 3);
    CHECK(events[0].type == Type::CONNECTED);
    CHECK(events[1].bytes == one);
    CHECK(events[2].type == Type::DISCONNECTED);
    CHECK_FALSE(client->Connected());
    events.clear();
    server->Poll(events);
    REQUIRE(events.size() == 1);
    CHECK(events[0].type == Type::DISCONNECTED);
    CHECK(events[0].peerId == peer);

    // The next client is another one; hanging up is heard by the server alone.
    REQUIRE(other->Connect("", 0));
    events.clear();
    client->Poll(events);
    CHECK(events.empty());
    other->Disconnect();
    other->Poll(events);
    CHECK(events.empty());
    server->Poll(events);
    REQUIRE(events.size() == 2);
    CHECK(events[0].peerId != peer);
    CHECK(events[1].type == Type::DISCONNECTED);

    // The server going away ends it, and nothing connects after that.
    REQUIRE(client->Connect("", 0));
    server.reset();
    events.clear();
    client->Poll(events);
    REQUIRE_FALSE(events.empty());
    CHECK(events.back().type == Type::DISCONNECTED);
    CHECK_FALSE(events.back().reason.empty());
    CHECK_FALSE(client->Connect("", 0));
}
