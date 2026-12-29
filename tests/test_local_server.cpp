// Matches against bots: the client's own server (game/LocalServer.h), joined over a real connection.

#include "core/FixedTimestep.h"
#include "core/Paths.h"
#include "game/ClientSession.h"
#include "game/LocalServer.h"
#include "game/Protocol.h"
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

    // Rooms that can't be built say why.
    CHECK_FALSE(game::LocalServer::Start(*defs, *dir, BotRoom("no_such_map", sim::GameMode::FREE_FOR_ALL, 1), &error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(
        game::LocalServer::Start(*defs, *dir, BotRoom("proving_ground", sim::GameMode::CAPTURE_THE_FLAG, 1), &error));
    CHECK(error.find("flag") != std::string::npos);

    auto server =
        game::LocalServer::Start(*defs, *dir, BotRoom("gatehouse", sim::GameMode::TEAM_DEATHMATCH, 7), &error);
    REQUIRE_MESSAGE(server, error);
    REQUIRE(server->Port() != 0);

    net::EnetClientTransport transport;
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
    CHECK_FALSE(lost);

    // Leaving stops it at once, and the next match starts afresh.
    transport.Disconnect();
    const double before = MonotonicSeconds();
    server.reset();
    CHECK(MonotonicSeconds() - before < 2.0);
    server = game::LocalServer::Start(*defs, *dir, BotRoom("proving_ground", sim::GameMode::FREE_FOR_ALL, 1), &error);
    CHECK_MESSAGE(server, error);
}
