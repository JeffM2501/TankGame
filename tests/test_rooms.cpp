// The server's rooms: the config file, building rooms, routing connections
// to the room their Hello names.

#include "core/Json.h"
#include "core/Paths.h"
#include "edit/MapDocument.h"
#include "edit/MapEdits.h"
#include "game/ClientSession.h"
#include "game/Protocol.h"
#include "game/RoomManager.h"
#include "net/Messages.h"
#include "net/Net.h"
#include "net/Ticket.h"
#include "sim/Defs.h"
#include "sim/SimConfig.h"
#include "sim/WeaponOverrides.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>
#include <sodium.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <set>

using namespace tg;
using namespace tg::game;

namespace
{

const sim::Defs& GetDefs()
{
    static const sim::Defs d = []
    {
        const auto dir = FindDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto loaded = sim::LoadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

std::filesystem::path DataDir()
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    return *dir;
}

std::filesystem::path WriteTemp(const std::string& name, const std::string& text)
{
    const auto path = std::filesystem::temp_directory_path() / name;
    std::ofstream(path) << text;
    return path;
}

net::Hello MakeHello(const std::string& name, const std::string& room = "")
{
    net::Hello h;
    h.protocolVersion = net::PROTOCOL_VERSION;
    h.playerName = name;
    h.loadout = ToWire(GetDefs().DefaultLoadout("medium"));
    h.room = room;
    return h;
}

// The two-room server the tests share: the lobby, a CTF room and a free-for-all room.
ServerConfig TwoRooms()
{
    ServerConfig config;
    RoomSpec ctf;
    ctf.name = "Twin Bases CTF";
    ctf.map = "twin_bases";
    ctf.mode = sim::GameMode::CAPTURE_THE_FLAG;
    ctf.bots = 2;
    RoomSpec ffa;
    ffa.name = "Free for all";
    ffa.mode = sim::GameMode::FREE_FOR_ALL;
    config.rooms = {ctf, ffa};
    return config;
}

} // namespace

TEST_CASE("Server config files")
{
    std::string error;
    SUBCASE("a full config")
    {
        const auto file = WriteTemp("tg_server_config.json", R"({
          // comments are fine
          "contentRate": 128,
          "lobby": { "map": "gatehouse", "bots": 1 },
          "landing": "Duel",
          "rooms": [
            { "name": "Duel", "map": "proving_ground", "mode": "ffa", "scoreLimit": 5, "timeLimit": 3,
              "bots": 1, "minPlayers": 4, "botSkill": "hard", "botLoadout": "sniper", "scripts": ["examples/kill_points"] },
            { "name": "Bases", "map": "twin_bases", "mode": "ctf", "teams": 2, "friendlyFire": true }
          ]
        })");
        const auto config = LoadServerConfig(file, &error);
        REQUIRE_MESSAGE(config, error);
        CHECK(config->contentBytesPerSecond == 128 * 1024);
        CHECK(config->lobby.map == "gatehouse");
        CHECK(config->lobby.bots == 1);
        CHECK(config->landing == "Duel");
        REQUIRE(config->rooms.size() == 2);
        const RoomSpec& duel = config->rooms[0];
        CHECK(duel.mode == sim::GameMode::FREE_FOR_ALL);
        CHECK(duel.scoreLimit == 5);
        CHECK(duel.timeLimit == doctest::Approx(180.0f));
        CHECK(duel.botSkill == BotSkill::HARD);
        CHECK(duel.botLoadout == "sniper");
        CHECK(duel.minPlayers == 4);
        CHECK(config->lobby.minPlayers == 0); // off unless asked for
        CHECK(duel.scripts == std::vector<std::string>{"examples/kill_points"});
        CHECK_FALSE(config->rooms[1].scoreLimit); // the mode's default
        CHECK(config->rooms[1].friendlyFire);
        CHECK(config->playerRooms.enabled); // on by default

        RoomManager rooms(GetDefs(), DataDir());
        REQUIRE_MESSAGE(rooms.Configure(*config, &error), error);
        REQUIRE(rooms.RoomCount() == 3);
        CHECK(rooms.GetRoom(0).Name() == LOBBY_NAME);
        CHECK(rooms.GetRoom(0).GetConfig().mode == sim::GameMode::LOBBY);
        CHECK(rooms.GetRoom(0).GetConfig().mapName == "gatehouse");
        CHECK(rooms.GetRoom(1).GetConfig().scoreLimit == 5);
        CHECK(rooms.GetRoom(1).GetRoom().GetWorld().Tanks().size() == 1);
        CHECK(rooms.GetRoom(2).GetConfig().scoreLimit ==
              GetDefs().match.DefaultsFor(sim::GameMode::CAPTURE_THE_FLAG).scoreLimit);
    }
    SUBCASE("mistakes are named")
    {
        CHECK_FALSE(
            LoadServerConfig(WriteTemp("tg_bad1.json", R"({ "rooms": [ { "name": "A", "mode": "race" } ] })"), &error));
        CHECK(error.find("room 1") != std::string::npos);
        CHECK(error.find("race") != std::string::npos);
        CHECK_FALSE(LoadServerConfig(
            WriteTemp("tg_bad2.json", R"({ "rooms": [ { "name": "A", "botSkill": "max" } ] })"), &error));
        CHECK(error.find("max") != std::string::npos);
        CHECK_FALSE(LoadServerConfig(WriteTemp("tg_bad3.json", R"({ "rooms": [ { "name": "A", "mode": "lobby" } ] })"),
                                     &error));
        CHECK_FALSE(LoadServerConfig(WriteTemp("tg_bad4.json", "{ not json"), &error));
        CHECK_FALSE(
            LoadServerConfig(WriteTemp("tg_bad5.json", R"({ "playerRooms": { "modes": ["lobby"] } })"), &error));
        CHECK(error.find("playerRooms") != std::string::npos);
        CHECK_FALSE(LoadServerConfig(std::filesystem::temp_directory_path() / "tg_no_such_config.json", &error));
    }
}

TEST_CASE("Rooms are checked as they are built")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(TwoRooms(), &error), error);
    CHECK(rooms.RoomCount() == 3);

    RoomSpec spec;
    spec.name = "Free for all";
    CHECK_FALSE(rooms.AddRoom(spec, &error)); // taken
    CHECK(error.find("two rooms") != std::string::npos);
    for (const char* bad : {"", " padded", "padded ", "this name is far too long for a room, really"})
    {
        spec.name = bad;
        CHECK_FALSE(rooms.AddRoom(spec, &error));
    }
    spec.name = "Nowhere";
    spec.map = "no_such_map";
    CHECK_FALSE(rooms.AddRoom(spec, &error));
    CHECK(error.find("room 'Nowhere'") != std::string::npos);
    spec.map = "proving_ground";
    spec.mode = sim::GameMode::CAPTURE_THE_FLAG; // no flag bases there
    CHECK_FALSE(rooms.AddRoom(spec, &error));
    CHECK(error.find("flag base") != std::string::npos);
    spec.mode = sim::GameMode::FREE_FOR_ALL;
    spec.scripts = {"examples/nope"};
    CHECK_FALSE(rooms.AddRoom(spec, &error));
    spec.scripts = {};
    CHECK(rooms.AddRoom(spec, &error));
    CHECK(rooms.RoomCount() == 4);
    CHECK(rooms.FindRoom("Nowhere"));
    CHECK_FALSE(rooms.SetLanding("Elsewhere"));

    ServerConfig badLanding = TwoRooms();
    badLanding.landing = "Elsewhere";
    RoomManager other(GetDefs(), DataDir());
    CHECK_FALSE(other.Configure(badLanding, &error));
    CHECK(error.find("Elsewhere") != std::string::npos);
}

TEST_CASE("Connections go to the room their Hello names")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(TwoRooms(), &error), error);
    HostedRoom& lobby = rooms.GetRoom(0);
    HostedRoom& ctf = *rooms.FindRoom("Twin Bases CTF");
    HostedRoom& ffa = *rooms.FindRoom("Free for all");

    std::map<std::uint32_t, std::vector<net::MessageType>> received;
    std::map<std::uint32_t, net::Welcome> welcomes;
    std::map<std::uint32_t, std::string> rejected;
    std::set<std::uint32_t> dropped;
    auto pump = [&]
    {
        for (const auto& p : rooms.TakeOutgoing())
        {
            const auto type = net::PeekType(p.bytes).value_or(net::MessageType{});
            received[p.clientId].push_back(type);
            if (type == net::MessageType::WELCOME)
            {
                welcomes[p.clientId] = *net::DecodeWelcome(p.bytes);
            }
            if (type == net::MessageType::REJECT)
            {
                rejected[p.clientId] = net::DecodeReject(p.bytes)->reason;
            }
            if (p.disconnectAfter)
            {
                dropped.insert(p.clientId);
            }
        }
    };
    auto join = [&](std::uint32_t id, const net::Hello& h)
    {
        rooms.OnConnect(id);
        rooms.OnPacket(id, net::Encode(net::Ready{})); // before the Hello: ignored
        rooms.OnPacket(id, net::Encode(h));
        rooms.OnPacket(id, net::Encode(net::Ready{}));
        pump();
    };

    join(1, MakeHello("Ann")); // no room: the lobby
    join(2, MakeHello("Bo", "Twin Bases CTF"));
    join(3, MakeHello("Cy", "Free for all"));
    join(4, MakeHello("Di", "Nowhere"));
    rooms.Tick();
    pump();

    CHECK(rooms.RoomOf(1) == &lobby);
    CHECK(rooms.RoomOf(2) == &ctf);
    CHECK(rooms.RoomOf(3) == &ffa);
    CHECK(rooms.RoomOf(4) == nullptr);
    CHECK(welcomes[1].mapName == "proving_ground");
    CHECK(welcomes[1].mode == static_cast<std::uint8_t>(sim::GameMode::LOBBY));
    CHECK(welcomes[2].mapName == "twin_bases");
    CHECK(welcomes[3].mode == static_cast<std::uint8_t>(sim::GameMode::FREE_FOR_ALL));
    CHECK(rejected[4] == "no room named 'Nowhere'");
    CHECK(dropped.contains(4));
    for (std::uint32_t id : {1u, 2u, 3u})
    {
        CHECK(std::count(received[id].begin(), received[id].end(), net::MessageType::JOINED) == 1);
    }
    CHECK(lobby.GetRoom().GetWorld().Tanks().size() == 1);
    CHECK(ctf.GetRoom().GetWorld().Tanks().size() == 3); // Bo and two bots
    CHECK(ffa.GetRoom().GetWorld().Tanks().size() == 1);
    CHECK(rooms.PlayerCount() == 3);

    // Each room ticks on its own clock; packets reach only their own room.
    CHECK(lobby.GetRoom().GetWorld().TickCount() == ctf.GetRoom().GetWorld().TickCount());
    rooms.OnDisconnect(2);
    CHECK(ctf.GetRoom().GetWorld().Tanks().size() == 2);
    CHECK(lobby.GetRoom().GetWorld().Tanks().size() == 1);
    CHECK(rooms.RoomOf(2) == nullptr);
    CHECK(rooms.PlayerCount() == 2);

    // A protocol mismatch is still explained, wherever the Hello was headed.
    net::Hello old = MakeHello("Ed", "Free for all");
    old.protocolVersion = net::PROTOCOL_VERSION - 1;
    join(5, old);
    CHECK(rejected[5].find("protocol") != std::string::npos);

    // Landing somewhere else: newcomers without a room go there.
    REQUIRE(rooms.SetLanding("Free for all"));
    join(6, MakeHello("Fay"));
    CHECK(rooms.RoomOf(6) == &ffa);
}

namespace
{

// A player on a RoomManager: a ClientSession whose packets go straight to the manager.
struct Player
{
    RoomManager& rooms;
    std::uint32_t id;
    ClientSession session;
    bool autoReady = true; // answer each Welcome with Ready, as the client does once content is in

    Player(RoomManager& r, std::uint32_t clientId, const net::Hello& h, const net::PublicKey& connectionKey = {})
        : rooms(r), id(clientId), session(GetDefs(), h)
    {
        rooms.OnConnect(id, connectionKey);
        rooms.OnPacket(id, session.HelloPacket());
    }
    void Send(const std::vector<std::uint8_t>& bytes)
    {
        rooms.OnPacket(id, bytes);
    }
};

// Delivers what the manager sent, and readies players that got a Welcome.
void Pump(RoomManager& rooms, std::vector<Player*> players, int ticks = 1)
{
    for (int i = 0; i < ticks; ++i)
    {
        rooms.FinishBuilds(); // player rooms build in the background; tests wait for them
        rooms.Tick();
        for (int pass = 0; pass < 2; ++pass)
        {
            for (const auto& p : rooms.TakeOutgoing())
            {
                for (Player* player : players)
                {
                    if (player->id == p.clientId)
                    {
                        player->session.OnPacket(p.bytes);
                    }
                }
            }
            for (Player* player : players)
            {
                if (player->autoReady && player->session.GetState() == ClientSession::State::WELCOMED)
                {
                    player->Send(player->session.Start(rooms.RoomOf(player->id)->GetMap()));
                }
            }
        }
    }
}

} // namespace

TEST_CASE("Players move between rooms over one connection")
{
    std::string error;
    ServerConfig config = TwoRooms();
    RoomSpec full;
    full.name = "Full";
    full.mode = sim::GameMode::FREE_FOR_ALL;
    full.bots = sim::MAX_PLAYERS_PER_ROOM;
    config.rooms.push_back(full);
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(config, &error), error);
    HostedRoom& lobby = rooms.GetRoom(0);
    HostedRoom& ctf = *rooms.FindRoom("Twin Bases CTF");

    Player ann(rooms, 1, MakeHello("Ann"));
    Player bo(rooms, 2, MakeHello("Bo"));
    Pump(rooms, {&ann, &bo});
    REQUIRE(ann.session.GetState() == ClientSession::State::PLAYING);
    CHECK(lobby.GetRoom().GetWorld().Tanks().size() == 2);

    // The list, from Ann's point of view.
    ann.Send(ann.session.RoomListRequest(false));
    Pump(rooms, {&ann, &bo});
    REQUIRE(ann.session.GetRoomList());
    const net::RoomList& list = *ann.session.GetRoomList();
    REQUIRE(list.rooms.size() == 4);
    CHECK(list.yourRoom == lobby.Id());
    CHECK(list.rooms[0].name == LOBBY_NAME);
    CHECK(list.rooms[0].players == 2);
    CHECK(list.rooms[0].mode == static_cast<std::uint8_t>(sim::GameMode::LOBBY));
    CHECK(list.rooms[1].name == "Twin Bases CTF");
    CHECK(list.rooms[1].bots == 2);
    CHECK(list.rooms[1].scores == std::vector<std::int32_t>{0, 0});
    CHECK(list.rooms[1].timeLimit == doctest::Approx(900.0f));
    CHECK(list.rooms[2].scores.size() == 1); // free-for-all: the leader's score
    CHECK(list.rooms[3].bots == sim::MAX_PLAYERS_PER_ROOM);

    // Ann picks a sniper build in the lobby, then moves: it goes with her.
    const sim::Loadout sniper = GetDefs().presets.at("sniper").loadout;
    ann.Send(ann.session.LoadoutRequest(sniper));
    Pump(rooms, {&ann, &bo});
    ann.Send(ann.session.JoinRoom(ctf.Id()));
    Pump(rooms, {&ann, &bo}, 3);
    CHECK(ann.session.RoomChanges() == 1);
    REQUIRE(ann.session.GetState() == ClientSession::State::PLAYING);
    CHECK(ann.session.GetWelcome().mapName == "twin_bases");
    CHECK(rooms.RoomOf(1) == &ctf);
    CHECK(lobby.GetRoom().GetWorld().Tanks().size() == 1);
    REQUIRE(ctf.GetRoom().GetWorld().FindTank(ann.session.LocalTankId()));
    const sim::Tank& annTank = *ctf.GetRoom().GetWorld().FindTank(ann.session.LocalTankId());
    CHECK(annTank.name == "Ann");
    CHECK(annTank.loadout == sniper);
    CHECK(ann.session.GetWorld()->GetMap().name == ctf.GetMap().name);
    // She plays there: snapshots come in.
    Pump(rooms, {&ann, &bo}, 30);
    CHECK(ann.session.Stats().snapshotsReceived > 0);

    // Refusals leave her where she is.
    ann.Send(ann.session.JoinRoom(ctf.Id()));
    Pump(rooms, {&ann, &bo});
    auto result = ann.session.TakeRoomResult();
    REQUIRE(result);
    CHECK(result->status == net::RoomResult::Status::REFUSED);
    CHECK(result->reason.find("already") != std::string::npos);
    ann.Send(ann.session.JoinRoom(rooms.FindRoom("Full")->Id()));
    Pump(rooms, {&ann, &bo});
    result = ann.session.TakeRoomResult();
    REQUIRE(result);
    CHECK(result->reason == "Full is full");
    ann.Send(ann.session.JoinRoom(9999));
    Pump(rooms, {&ann, &bo});
    result = ann.session.TakeRoomResult();
    REQUIRE(result);
    CHECK(result->reason == "that room is gone");
    CHECK(rooms.RoomOf(1) == &ctf);
    CHECK(ann.session.RoomChanges() == 1);

    // Back to the lobby.
    ann.Send(ann.session.LeaveRoom());
    Pump(rooms, {&ann, &bo}, 3);
    CHECK(ann.session.RoomChanges() == 2);
    CHECK(ann.session.GetState() == ClientSession::State::PLAYING);
    CHECK(rooms.RoomOf(1) == &lobby);
    CHECK(lobby.GetRoom().GetWorld().Tanks().size() == 2);
    CHECK(ctf.GetRoom().GetWorld().Tanks().size() == 2); // the bots
    ann.Send(ann.session.LeaveRoom());
    Pump(rooms, {&ann, &bo});
    result = ann.session.TakeRoomResult();
    REQUIRE(result);
    CHECK(result->status == net::RoomResult::Status::REFUSED);

    // Moving while still loading the room (before Ready) works too.
    bo.autoReady = false;
    bo.Send(bo.session.JoinRoom(ctf.Id()));
    Pump(rooms, {&ann, &bo});
    REQUIRE(bo.session.GetState() == ClientSession::State::WELCOMED);
    bo.Send(bo.session.LeaveRoom());
    Pump(rooms, {&ann, &bo});
    bo.autoReady = true;
    Pump(rooms, {&ann, &bo}, 2);
    CHECK(bo.session.RoomChanges() == 2);
    CHECK(bo.session.GetState() == ClientSession::State::PLAYING);
    CHECK(rooms.RoomOf(2) == &lobby);
    CHECK(ctf.GetRoom().PlayerCount() == 0);
    CHECK(lobby.GetRoom().GetWorld().Tanks().size() == 2);
}

TEST_CASE("Bots fill a room up to minPlayers while someone is playing")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    ServerConfig config = TwoRooms();
    config.lobby.minPlayers = 2;

    SUBCASE("alone in the lobby, a player has a bot to fight, until another player comes")
    {
        REQUIRE_MESSAGE(rooms.Configure(config, &error), error);
        ServerRoom& lobby = rooms.GetRoom(0).GetRoom();
        Pump(rooms, {}, 10);
        CHECK(lobby.BotCount() == 0); // nobody there

        Player ann(rooms, 1, MakeHello("Ann"));
        ann.autoReady = false;
        Pump(rooms, {&ann}, 5);
        CHECK(lobby.BotCount() == 0); // still loading
        ann.autoReady = true;
        Pump(rooms, {&ann}, 2);
        REQUIRE(ann.session.GetState() == ClientSession::State::PLAYING);
        CHECK(lobby.BotCount() == 1);
        CHECK(lobby.GetWorld().Tanks().size() == 2);

        // It does fight: Ann, who just stands there, gets hit.
        const std::uint32_t annTank = lobby.TankOf(1);
        bool hit = false;
        for (int i = 0; i < 120 * static_cast<int>(sim::TICK_RATE) && !hit; ++i)
        {
            Pump(rooms, {&ann});
            const sim::Tank* tank = lobby.GetWorld().FindTank(annTank);
            REQUIRE(tank);
            hit = tank->lastHitTimer > 0.0f || !tank->alive;
        }
        CHECK(hit);

        Player bo(rooms, 2, MakeHello("Bo"));
        Pump(rooms, {&ann, &bo}, 2);
        CHECK(lobby.PlayerCount() == 2);
        CHECK(lobby.BotCount() == 0);
        CHECK(lobby.GetWorld().Tanks().size() == 2);

        rooms.OnDisconnect(1);
        Pump(rooms, {&bo}, 2);
        REQUIRE(lobby.BotCount() == 1);
        const bool named = std::any_of(lobby.GetWorld().Tanks().begin(), lobby.GetWorld().Tanks().end(),
                                       [](const sim::Tank& t)
                                       {
                                           return t.name.starts_with("Bot 1 ");
                                       });
        CHECK(named); // numbers are used again

        // Moving to another room leaves this one empty too.
        bo.Send(bo.session.JoinRoom(rooms.FindRoom("Free for all")->Id()));
        Pump(rooms, {&bo}, 3);
        CHECK(lobby.BotCount() == 0);
        CHECK(lobby.GetWorld().Tanks().empty());
    }
    SUBCASE("the room's own bots count and stay, and teams stay even")
    {
        config.rooms[0].minPlayers = 6; // it has 2 bots
        REQUIRE_MESSAGE(rooms.Configure(config, &error), error);
        ServerRoom& ctf = rooms.FindRoom("Twin Bases CTF")->GetRoom();
        CHECK(ctf.BotCount() == 2);
        auto teamSizes = [&]
        {
            std::map<int, int> sizes;
            for (const sim::Tank& t : ctf.GetWorld().Tanks())
            {
                ++sizes[t.team];
            }
            return sizes;
        };
        std::vector<std::unique_ptr<Player>> players;
        std::vector<Player*> all;
        for (std::uint32_t id = 1; id <= 6; ++id)
        {
            players.push_back(std::make_unique<Player>(rooms, id, MakeHello(std::format("P{}", id), "Twin Bases CTF")));
            all.push_back(players.back().get());
            Pump(rooms, all, 3);
            CHECK(ctf.PlayerCount() == id);
            CHECK(ctf.BotCount() == std::max<std::size_t>(2, 6 - std::min<std::size_t>(id, 6)));
            const auto sizes = teamSizes();
            CHECK(std::abs(sizes.at(0) - sizes.at(1)) <= 1);
        }
        for (std::uint32_t id = 1; id <= 6; ++id)
        {
            rooms.OnDisconnect(id);
        }
        Pump(rooms, {}, 2);
        CHECK(ctf.BotCount() == 2);
    }
    SUBCASE("a bot filling up never keeps a player out")
    {
        config.rooms[1].minPlayers = sim::MAX_PLAYERS_PER_ROOM - 1;
        REQUIRE_MESSAGE(rooms.Configure(config, &error), error);
        ServerRoom& ffa = rooms.FindRoom("Free for all")->GetRoom();
        std::vector<std::unique_ptr<Player>> players;
        std::vector<Player*> all;
        for (std::uint32_t id = 1; id <= sim::MAX_PLAYERS_PER_ROOM; ++id)
        {
            players.push_back(std::make_unique<Player>(rooms, id, MakeHello(std::format("P{}", id), "Free for all")));
            all.push_back(players.back().get());
            Pump(rooms, all);
            CHECK(players.back()->session.GetState() != ClientSession::State::REJECTED);
            CHECK(ffa.GetWorld().Tanks().size() <= sim::MAX_PLAYERS_PER_ROOM);
        }
        Pump(rooms, all, 2);
        CHECK(ffa.PlayerCount() == sim::MAX_PLAYERS_PER_ROOM);
        CHECK(ffa.BotCount() == 0);
        CHECK_FALSE(ffa.HasRoom());
    }
    SUBCASE("a build nobody has is refused as the room is built")
    {
        config.lobby.botLoadout = "hovercraft";
        CHECK_FALSE(rooms.Configure(config, &error));
        CHECK(error.find("hovercraft") != std::string::npos);
    }
}

TEST_CASE("The sample server configs load, with a bot for whoever is alone in the lobby")
{
    std::string error;
    for (const auto& file : {DataDir() / "server.json", DataDir().parent_path() / "deploy" / "server.json"})
    {
        if (!std::filesystem::exists(file))
        {
            continue; // a package has no deploy folder
        }
        const auto config = LoadServerConfig(file, &error);
        REQUIRE_MESSAGE(config, error);
        CHECK(config->lobby.minPlayers == 2);
        RoomManager rooms(GetDefs(), DataDir());
        CHECK_MESSAGE(rooms.Configure(*config, &error), error);
    }
}

TEST_CASE("Weapon overrides: what a room may change")
{
    const auto apply = [](const char* json)
    {
        sim::Defs defs = GetDefs();
        return sim::ApplyWeaponOverrides(defs, sim::ParseWeaponOverrides(Json::parse(json)));
    };
    CHECK(apply(R"({ "cannon": { "damage": 60, "speed": 140.5 }, "grenade": { "explodeOnExpire": false } })").empty());
    CHECK(apply(R"({ "zap": { "damage": 1 } })").find("unknown weapon 'zap'") != std::string::npos);
    CHECK(apply(R"({ "cannon": { "damge": 1 } })").find("'damge'") != std::string::npos);
    CHECK(apply(R"({ "laser": { "speed": 100 } })").find("does nothing") != std::string::npos);
    CHECK(apply(R"({ "cannon": { "speed": 0 } })").find("speed must be 1 to 500") != std::string::npos);
    CHECK(apply(R"({ "shotgun": { "pellets": 2.5 } })").find("whole number") != std::string::npos);
    CHECK_THROWS(apply(R"([])"));
    CHECK_THROWS(apply(R"({ "cannon": 5 })"));
    CHECK_THROWS(apply(R"({ "cannon": { "damage": "lots" } })"));
    CHECK_THROWS(apply(R"({ "cannon": { "damage": true } })"));
    CHECK_THROWS(apply(R"({ "cannon": { "slots": { "light": "main" } } })"));

    sim::Defs defs = GetDefs();
    const std::vector<sim::WeaponOverride> nan{{"cannon", "damage", std::numeric_limits<float>::quiet_NaN()}};
    CHECK_FALSE(sim::ApplyWeaponOverrides(defs, nan).empty());

    // Every value in the shipped weapons is one a room could set.
    const auto shipped = LoadJsonFile(DataDir() / "defs" / "weapons.json");
    REQUIRE(shipped);
    for (const auto& [id, weapon] : shipped->at("weapons").items())
    {
        for (const auto& [field, value] : weapon.items())
        {
            if (value.is_number() || value.is_boolean())
            {
                CAPTURE(id);
                CAPTURE(field);
                const Json one = {{id, {{field, value}}}};
                const std::string why = sim::ApplyWeaponOverrides(defs, sim::ParseWeaponOverrides(one));
                // A zero for something the type doesn't use is harmless there.
                CHECK((why.empty() || value == 0));
            }
        }
    }
}

TEST_CASE("A room's weapon values hold in that room only, on the server and its clients")
{
    std::string error;
    const std::string gun = GetDefs().DefaultLoadout("medium").main;
    const float stock = GetDefs().FindWeapon(gun)->damage;
    const auto config = LoadServerConfig(WriteTemp("tg_weapon_rooms.json", std::format(R"({{
      "rooms": [ {{ "name": "Plain", "mode": "ffa" }},
                 {{ "name": "Big guns", "mode": "ffa", "weapons": {{ "{}": {{ "damage": 77, "cooldown": 0.5 }} }} }} ]
    }})",
                                                                                       gun)),
                                         &error);
    REQUIRE_MESSAGE(config, error);
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(*config, &error), error);
    HostedRoom& big = *rooms.FindRoom("Big guns");

    Player ann(rooms, 1, MakeHello("Ann", "Plain"));
    Pump(rooms, {&ann});
    REQUIRE(ann.session.GetState() == ClientSession::State::PLAYING);
    CHECK(ann.session.GetDefs().FindWeapon(gun)->damage == stock);

    ann.Send(ann.session.JoinRoom(big.Id()));
    Pump(rooms, {&ann}, 30);
    REQUIRE(ann.session.GetState() == ClientSession::State::PLAYING);
    const sim::Tank* server = big.GetRoom().GetWorld().FindTank(ann.session.LocalTankId());
    REQUIRE(server);
    CHECK(server->weapons[0]->damage == 77.0f);
    REQUIRE(ann.session.PredictedTank());
    CHECK(ann.session.PredictedTank()->weapons[0]->damage == 77.0f);
    CHECK(ann.session.PredictedTank()->weapons[0]->cooldown == 0.5f);
    CHECK(ann.session.GetWorld()->GetDefs().FindWeapon(gun)->damage == 77.0f);
    CHECK(GetDefs().FindWeapon(gun)->damage == stock);

    // A reload keeps them, and leaving brings the usual ones back.
    REQUIRE_MESSAGE(rooms.ReloadRoom(2, &error), error);
    Pump(rooms, {&ann}, 30);
    REQUIRE(ann.session.PredictedTank());
    CHECK(ann.session.PredictedTank()->weapons[0]->damage == 77.0f);
    ann.Send(ann.session.LeaveRoom());
    Pump(rooms, {&ann}, 30);
    REQUIRE(ann.session.PredictedTank());
    CHECK(ann.session.PredictedTank()->weapons[0]->damage == stock);

    // Bad values: the server won't open the room, and a client won't take them.
    RoomSpec bad;
    bad.name = "Bad";
    bad.weapons = {{gun, "damage", -5.0f}};
    CHECK_FALSE(rooms.AddRoom(bad, &error));
    CHECK(error.find("damage must be") != std::string::npos);
    ClientSession session(GetDefs(), MakeHello("Bo"));
    net::Welcome welcome;
    welcome.weapons = {{gun, "pellets", 1e9f}};
    session.OnPacket(net::Encode(welcome));
    CHECK(session.GetState() == ClientSession::State::REJECTED);
    CHECK(session.RejectReason().find("pellets") != std::string::npos);
}

TEST_CASE("Subscribers get the room list when it changes")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(TwoRooms(), &error), error);
    Player ann(rooms, 1, MakeHello("Ann"));
    Player bo(rooms, 2, MakeHello("Bo"));
    Pump(rooms, {&ann, &bo});
    ann.Send(ann.session.RoomListRequest(true));
    bo.Send(bo.session.RoomListRequest(false));
    Pump(rooms, {&ann, &bo});
    CHECK(ann.session.RoomListsReceived() == 1);
    CHECK(bo.session.RoomListsReceived() == 1);

    // Match clocks tick, so the list changes every second: Ann hears, Bo (who asked once) doesn't.
    Pump(rooms, {&ann, &bo}, 3 * static_cast<int>(sim::TICK_RATE));
    CHECK(ann.session.RoomListsReceived() >= 3);
    CHECK(ann.session.RoomListsReceived() <= 4);
    CHECK(bo.session.RoomListsReceived() == 1);
    CHECK(ann.session.GetRoomList()->rooms[1].elapsed >= 2.0f);

    // Unsubscribing stops it.
    ann.Send(ann.session.RoomListRequest(false));
    Pump(rooms, {&ann, &bo});
    const auto heard = ann.session.RoomListsReceived();
    Pump(rooms, {&ann, &bo}, 2 * static_cast<int>(sim::TICK_RATE));
    CHECK(ann.session.RoomListsReceived() == heard);
}

TEST_CASE("Player rooms config")
{
    std::string error;
    const auto config = LoadServerConfig(WriteTemp("tg_player_rooms.json", R"({
      "playerRooms": { "maps": ["twin_bases"], "modes": ["ctf", "tdm"], "scripts": ["examples/kill_points"],
                       "maxBots": 4, "maxScoreLimit": 10, "maxTimeLimit": 5, "maxRooms": 2, "perPlayer": 2,
                       "closeAfter": 30 }
    })"),
                                         &error);
    REQUIRE_MESSAGE(config, error);
    const PlayerRoomRules& rules = config->playerRooms;
    CHECK(rules.enabled);
    CHECK(rules.maps == std::vector<std::string>{"twin_bases"});
    CHECK(rules.modes == std::vector<sim::GameMode>{sim::GameMode::CAPTURE_THE_FLAG, sim::GameMode::TEAM_DEATHMATCH});
    CHECK(rules.maxBots == 4);
    CHECK(rules.maxTimeLimit == doctest::Approx(300.0f));
    CHECK(rules.maxRooms == 2);
    CHECK(rules.perPlayer == 2);
    CHECK(rules.closeAfter == doctest::Approx(30.0f));

    const auto off = LoadServerConfig(WriteTemp("tg_no_player_rooms.json", R"({ "playerRooms": false })"), &error);
    REQUIRE(off);
    CHECK_FALSE(off->playerRooms.enabled);

    // The room list tells clients what they may open.
    {
        RoomManager offering(GetDefs(), DataDir());
        REQUIRE_MESSAGE(offering.Configure(*config, &error), error);
        const net::PlayerRoomOffer offer = offering.GetRoomList(0).offer;
        CHECK(offer.enabled);
        CHECK(offer.maps == std::vector<std::string>{"twin_bases"});
        CHECK(offer.modes == std::vector<std::uint8_t>{static_cast<std::uint8_t>(sim::GameMode::CAPTURE_THE_FLAG),
                                                       static_cast<std::uint8_t>(sim::GameMode::TEAM_DEATHMATCH)});
        CHECK(offer.scripts == std::vector<std::string>{"examples/kill_points"});
        CHECK(offer.maxBots == 4);
        CHECK(offer.maxScoreLimit == 10);
        CHECK(offer.maxTimeLimit == doctest::Approx(300.0f));
        RoomManager closed(GetDefs(), DataDir());
        REQUIRE_MESSAGE(closed.Configure(*off, &error), error);
        CHECK(closed.GetRoomList(0).offer == net::PlayerRoomOffer{});
    }

    // Left out, the maps are every map that ships.
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(ServerConfig{}, &error), error);
    const auto& maps = rooms.PlayerRules().maps;
    CHECK(std::find(maps.begin(), maps.end(), "twin_bases") != maps.end());
    CHECK(std::find(maps.begin(), maps.end(), "gatehouse") != maps.end());
}

namespace
{

net::CreateRoom OwnRoom(const std::string& name, const std::string& map = "twin_bases",
                        sim::GameMode mode = sim::GameMode::CAPTURE_THE_FLAG)
{
    net::CreateRoom r;
    r.name = name;
    r.map = map;
    r.mode = static_cast<std::uint8_t>(mode);
    r.bots = 2;
    r.botSkill = static_cast<std::uint8_t>(BotSkill::EASY);
    r.scoreLimit = 2;
    r.timeLimit = 120.0f;
    return r;
}

std::string Refusal(Player& p)
{
    const auto result = p.session.TakeRoomResult();
    if (!result)
    {
        return "(no answer)";
    }
    return result->status == net::RoomResult::Status::REFUSED ? result->reason : "(moved)";
}

} // namespace

TEST_CASE("Players open rooms, within the rules, and empty ones close")
{
    std::string error;
    ServerConfig config;
    config.playerRooms.maps = {"twin_bases", "gatehouse", "proving_ground"};
    config.playerRooms.scripts = {"examples/kill_points"};
    config.playerRooms.maxBots = 4;
    config.playerRooms.maxScoreLimit = 10;
    config.playerRooms.maxTimeLimit = 600.0f;
    config.playerRooms.maxRooms = 2;
    config.playerRooms.closeAfter = 2.0f;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(config, &error), error);
    Player ann(rooms, 1, MakeHello("Ann"));
    Player bo(rooms, 2, MakeHello("Bo"));
    Player cy(rooms, 3, MakeHello("Cy"));
    std::vector<Player*> all = {&ann, &bo, &cy};
    Pump(rooms, all);

    // Ann opens one and lands in it.
    net::CreateRoom annsRoom = OwnRoom("Ann's room");
    annsRoom.scripts = {"examples/kill_points"};
    ann.Send(ann.session.CreateRoom(annsRoom));
    Pump(rooms, all, 3);
    CHECK(Refusal(ann) == "(moved)");
    REQUIRE(rooms.RoomCount() == 2);
    HostedRoom& mine = rooms.GetRoom(1);
    const std::uint32_t annsRoomId = mine.Id();
    CHECK(mine.Name() == "Ann's room");
    CHECK_FALSE(mine.Permanent());
    CHECK(mine.Owner() == 1);
    CHECK(mine.GetConfig().mode == sim::GameMode::CAPTURE_THE_FLAG);
    CHECK(mine.GetConfig().scoreLimit == 2);
    CHECK(mine.GetConfig().timeLimit == doctest::Approx(120.0f));
    CHECK(mine.GetRoom().BotCount() == 2);
    CHECK(rooms.RoomOf(1) == &mine);
    CHECK(ann.session.GetState() == ClientSession::State::PLAYING);
    CHECK(ann.session.GetWelcome().mapName == "twin_bases");

    // It's in the list, marked as a player room.
    bo.Send(bo.session.RoomListRequest(false));
    Pump(rooms, all);
    REQUIRE(bo.session.GetRoomList());
    REQUIRE(bo.session.GetRoomList()->rooms.size() == 2);
    CHECK(bo.session.GetRoomList()->rooms[0].permanent);
    CHECK_FALSE(bo.session.GetRoomList()->rooms[1].permanent);
    CHECK(bo.session.GetRoomList()->rooms[1].name == "Ann's room");

    // What the rules refuse.
    const auto tryRoom = [&](Player& p, const net::CreateRoom& r)
    {
        p.Send(p.session.CreateRoom(r));
        Pump(rooms, all);
        return Refusal(p);
    };
    CHECK(tryRoom(ann, OwnRoom("Another")) == "you already have a room open");
    CHECK(tryRoom(bo, OwnRoom("Ann's room")).find("already a room named") != std::string::npos);
    CHECK(tryRoom(bo, OwnRoom(" spaced")).find("room name") != std::string::npos);
    CHECK(tryRoom(bo, OwnRoom("Bo's", "no_such_map")).find("isn't offered") != std::string::npos);
    CHECK(tryRoom(bo, OwnRoom("Bo's", "../../secrets")).find("isn't offered") != std::string::npos);
    CHECK(tryRoom(bo, OwnRoom("Bo's", "twin_bases", sim::GameMode::LOBBY)) == "that mode isn't offered here");
    net::CreateRoom r = OwnRoom("Bo's");
    r.bots = 5;
    CHECK(tryRoom(bo, r) == "at most 4 bots");
    r = OwnRoom("Bo's");
    r.scoreLimit = 11;
    CHECK(tryRoom(bo, r) == "score limit: 0 to 10");
    r = OwnRoom("Bo's");
    r.timeLimit = 601.0f;
    CHECK(tryRoom(bo, r) == "time limit: up to 10 minutes");
    r = OwnRoom("Bo's");
    r.timeLimit = std::numeric_limits<float>::quiet_NaN();
    CHECK(tryRoom(bo, r).find("time limit") != std::string::npos);
    r = OwnRoom("Bo's");
    r.scripts = {"examples/sudden_death"};
    CHECK(tryRoom(bo, r) == "script 'examples/sudden_death' isn't offered here");
    r = OwnRoom("Bo's");
    r.teams = 9;
    CHECK(tryRoom(bo, r).find("teams") != std::string::npos);
    // An offered map that can't host the mode: Proving Ground has no flags.
    CHECK(tryRoom(bo, OwnRoom("Bo's", "proving_ground")).find("flag") != std::string::npos);
    CHECK(rooms.RoomCount() == 2);
    CHECK(rooms.RoomOf(2) == &rooms.GetRoom(0));

    // Bo opens one in team deathmatch; then the server is at its two.
    CHECK(tryRoom(bo, OwnRoom("Bo's", "gatehouse", sim::GameMode::TEAM_DEATHMATCH)) == "(moved)");
    Pump(rooms, all, 2);
    REQUIRE(rooms.RoomCount() == 3);
    CHECK(bo.session.GetState() == ClientSession::State::PLAYING);
    CHECK(tryRoom(cy, OwnRoom("Cy's")) == "the server has as many player rooms as it allows");

    // Others can join a player room, and it stays open while anyone is in it.
    cy.Send(cy.session.JoinRoom(mine.Id()));
    Pump(rooms, all, 2);
    CHECK(rooms.RoomOf(3) == &mine);
    ann.Send(ann.session.LeaveRoom());
    Pump(rooms, all, 3 * static_cast<int>(sim::TICK_RATE));
    CHECK(rooms.RoomCount() == 3);
    CHECK(rooms.FindRoom("Ann's room"));

    // Empty (bots don't count) for closeAfter seconds, it closes. Bo's room,
    // after Ann's in the list, keeps its players through the shuffle.
    cy.Send(cy.session.LeaveRoom());
    Pump(rooms, all, 2 * static_cast<int>(sim::TICK_RATE) - 5);
    CHECK(rooms.FindRoom("Ann's room"));
    Pump(rooms, all, 10);
    CHECK_FALSE(rooms.FindRoom("Ann's room"));
    REQUIRE(rooms.RoomCount() == 2);
    CHECK(rooms.RoomOf(2) == rooms.FindRoom("Bo's"));
    CHECK(rooms.RoomOf(2)->GetRoom().PlayerCount() == 1);
    Pump(rooms, all, 10);
    CHECK(bo.session.GetState() == ClientSession::State::PLAYING);
    // Ann may open another now; a gone room is refused by id.
    cy.Send(cy.session.JoinRoom(annsRoomId));
    Pump(rooms, all);
    CHECK(Refusal(cy) == "that room is gone");
    CHECK(tryRoom(ann, OwnRoom("Ann's second")) == "(moved)");

    // Leaving the server counts as leaving the room.
    rooms.OnDisconnect(2);
    Pump(rooms, all, 2 * static_cast<int>(sim::TICK_RATE) + 2);
    CHECK_FALSE(rooms.FindRoom("Bo's"));
    CHECK(rooms.FindRoom("Ann's second"));
}

TEST_CASE("A server can keep players from opening rooms")
{
    std::string error;
    ServerConfig config;
    config.playerRooms.enabled = false;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(config, &error), error);
    Player ann(rooms, 1, MakeHello("Ann"));
    Pump(rooms, {&ann});
    ann.Send(ann.session.CreateRoom(OwnRoom("Ann's room")));
    Pump(rooms, {&ann});
    CHECK(Refusal(ann) == "this server doesn't let players open rooms");
    CHECK(rooms.RoomCount() == 1);
}

namespace
{

// What a room's world looks like, to compare two runs of it.
std::string Fingerprint(const HostedRoom& r)
{
    const sim::World& w = r.GetRoom().GetWorld();
    std::string s = std::format("t{} p{} |", w.Match().elapsed, w.Projectiles().size());
    for (const sim::Tank& t : w.Tanks())
    {
        s += std::format(" {}:{:.4f},{:.4f},{:.4f} hp{:.3f} s{} k{} {}", t.id, t.position.x, t.position.y, t.position.z,
                         t.hitPoints, t.score, t.kills, t.alive ? 'a' : 'd');
    }
    for (int team = 0; team < r.GetConfig().teams; ++team)
    {
        s += std::format(" T{}", w.Match().teamScores[static_cast<std::size_t>(team)]);
    }
    return s;
}

} // namespace

TEST_CASE("A room plays the same alone or beside busy rooms on worker threads")
{
    std::string error;
    RoomSpec watched;
    watched.name = "Watched";
    watched.map = "twin_bases";
    watched.mode = sim::GameMode::CAPTURE_THE_FLAG;
    watched.bots = 6;
    watched.botSkill = BotSkill::HARD;

    ServerConfig alone;
    alone.rooms = {watched};
    ServerConfig crowded = alone;
    for (const char* map : {"gatehouse", "proving_ground", "twin_bases"})
    {
        RoomSpec busy;
        busy.name = std::string("Busy ") + map;
        busy.map = map;
        busy.mode = sim::GameMode::FREE_FOR_ALL;
        busy.bots = 8;
        crowded.rooms.push_back(busy);
    }
    RoomManager solo(GetDefs(), DataDir(), 0);
    RoomManager many(GetDefs(), DataDir(), 3);
    REQUIRE_MESSAGE(solo.Configure(alone, &error), error);
    REQUIRE_MESSAGE(many.Configure(crowded, &error), error);
    CHECK(many.WorkerCount() == 3);
    const HostedRoom& a = *solo.FindRoom("Watched");
    const HostedRoom& b = *many.FindRoom("Watched");
    for (int tick = 1; tick <= 600; ++tick)
    {
        solo.Tick();
        many.Tick();
        (void)solo.TakeOutgoing();
        (void)many.TakeOutgoing();
        if (tick % 30 == 0)
        {
            CAPTURE(tick);
            REQUIRE(Fingerprint(a) == Fingerprint(b));
        }
    }
    // The busy rooms really did play.
    int shots = 0;
    for (std::size_t i = 0; i < many.RoomCount(); ++i)
    {
        for (const sim::Tank& t : many.GetRoom(i).GetRoom().GetWorld().Tanks())
        {
            shots += t.kills + (t.alive ? 0 : 1);
        }
    }
    CHECK(shots > 0);
    CHECK(b.LastTickSeconds() > 0.0);
}

namespace
{

std::vector<net::ChatMessage> ChatOf(Player& p)
{
    return p.session.TakeChat();
}

std::vector<std::string> TextsOf(Player& p)
{
    std::vector<std::string> out;
    for (const auto& line : p.session.TakeChat())
    {
        out.push_back(line.text);
    }
    return out;
}

bool Saw(const std::vector<std::string>& lines, const std::string& text)
{
    return std::find(lines.begin(), lines.end(), text) != lines.end();
}

} // namespace

TEST_CASE("Chat goes to the room, the team or one player, cleaned, filtered and limited")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(TwoRooms(), &error), error);
    HostedRoom& ctf = *rooms.FindRoom("Twin Bases CTF");

    Player ann(rooms, 1, MakeHello("Ann", "Twin Bases CTF"));
    Player bo(rooms, 2, MakeHello("Bo", "Twin Bases CTF"));
    Player cy(rooms, 3, MakeHello("Cy", "Twin Bases CTF"));
    Player di(rooms, 4, MakeHello("Di", "Free for all"));
    std::vector<Player*> all = {&ann, &bo, &cy, &di};
    Pump(rooms, all, 2);
    REQUIRE(ann.session.GetState() == ClientSession::State::PLAYING);
    CHECK(Saw(TextsOf(ann), "Cy joined")); // joins are announced to the room
    CHECK(TextsOf(di).empty());            // and nowhere else
    TextsOf(bo);
    TextsOf(cy);

    // Names are cleaned, made unique and filtered.
    Player ann2(rooms, 5, MakeHello("  ANN\xe2\x80\x8b "));
    Player rude(rooms, 6, MakeHello("fuckface"));
    all.push_back(&ann2);
    all.push_back(&rude);
    Pump(rooms, all);
    CHECK(rooms.NameOf(5) == "ANN 2");
    CHECK(rooms.NameOf(6) == "Player 6");

    // The room: everyone in it, nobody outside it.
    ann.Send(ann.session.ChatSend(net::ChatChannel::ROOM, "  hello\x1b  room  "));
    Pump(rooms, all);
    for (Player* p : {&ann, &bo, &cy})
    {
        const auto lines = ChatOf(*p);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].channel == net::ChatChannel::ROOM);
        CHECK(lines[0].from == "Ann");
        CHECK(lines[0].fromClient == 1);
        CHECK(lines[0].text == "hello room");
        CHECK_FALSE(lines[0].filtered);
    }
    CHECK(ChatOf(di).empty());

    // The team: only Ann's team.
    const auto teamOf = [&](std::uint32_t id)
    {
        return ctf.GetRoom().GetWorld().FindTank(ctf.GetRoom().TankOf(id))->team;
    };
    ann.Send(ann.session.ChatSend(net::ChatChannel::TEAM, "flag is open"));
    Pump(rooms, all);
    for (Player* p : {&ann, &bo, &cy})
    {
        const bool sameTeam = teamOf(p->id) == teamOf(1);
        const auto lines = ChatOf(*p);
        CHECK(lines.size() == (sameTeam ? 1u : 0u));
        if (!lines.empty())
        {
            CHECK(lines[0].channel == net::ChatChannel::TEAM);
            CHECK(lines[0].team == teamOf(1));
        }
    }
    // A room without teams says so.
    di.Send(di.session.ChatSend(net::ChatChannel::TEAM, "anyone?"));
    Pump(rooms, all);
    CHECK(TextsOf(di) == std::vector<std::string>{"This room has no teams: your message went nowhere"});

    // One player, by name in any case, with a copy to the sender.
    ann.Send(ann.session.ChatSend(net::ChatChannel::DIRECT, "psst", "cY"));
    Pump(rooms, all);
    for (Player* p : {&ann, &cy})
    {
        const auto lines = ChatOf(*p);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].channel == net::ChatChannel::DIRECT);
        CHECK(lines[0].from == "Ann");
        CHECK(lines[0].to == "Cy");
        CHECK(lines[0].text == "psst");
    }
    CHECK(ChatOf(bo).empty());
    ann.Send(ann.session.ChatSend(net::ChatChannel::DIRECT, "hi", "Di")); // in another room
    Pump(rooms, all);
    CHECK(TextsOf(ann) == std::vector<std::string>{"No one named 'Di' in this room"});
    CHECK(ChatOf(di).empty());

    // The filter masks words and marks the line.
    bo.Send(bo.session.ChatSend(net::ChatChannel::ROOM, "what the fuck"));
    Pump(rooms, all);
    const auto filtered = ChatOf(cy);
    REQUIRE(filtered.size() == 1);
    CHECK(filtered[0].text == "what the ****");
    CHECK(filtered[0].filtered);
    TextsOf(ann);
    TextsOf(bo);

    // Five at once, then one every second and a half.
    for (int i = 0; i < 7; ++i)
    {
        cy.Send(cy.session.ChatSend(net::ChatChannel::ROOM, "spam " + std::to_string(i)));
    }
    Pump(rooms, all);
    const auto spam = TextsOf(bo);
    CHECK(spam.size() == 5);
    const auto told = TextsOf(cy);
    CHECK(std::count(told.begin(), told.end(), "You're sending messages too quickly: wait a moment") == 2);
    TextsOf(ann);

    // The operator: say, mute, unmute, kick.
    for (Player* p : all)
    {
        TextsOf(*p);
    }
    CHECK(rooms.RunCommand("say  Server restarting soon ") ==
          std::vector<std::string>{"[Server] Server restarting soon"});
    Pump(rooms, all);
    for (Player* p : all)
    {
        const auto lines = ChatOf(*p);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].channel == net::ChatChannel::SYSTEM);
        CHECK(lines[0].from == "Server");
        CHECK(lines[0].text == "Server restarting soon");
    }
    CHECK(rooms.RunCommand("mute bo 2") == std::vector<std::string>{"muted Bo for 2 minutes"});
    bo.Send(bo.session.ChatSend(net::ChatChannel::ROOM, "let me talk"));
    Pump(rooms, all);
    CHECK(TextsOf(bo) ==
          std::vector<std::string>{"You've been muted for 2 minutes", "You are muted for 2 more minutes"});
    CHECK(ChatOf(ann).empty());
    CHECK(rooms.RunCommand("unmute #2") == std::vector<std::string>{"unmuted Bo"});
    CHECK(rooms.RunCommand("kick \"Nobody Here\"") ==
          std::vector<std::string>{"no player 'Nobody Here' (players lists them)"});
    CHECK(rooms.RunCommand("frobnicate").front().starts_with("unknown command"));
    const auto list = rooms.RunCommand("players");
    CHECK(list.size() == 6);
    CHECK(rooms.RunCommand("kick Di too loud") == std::vector<std::string>{"kicked Di"});
    bool kicked = false;
    for (const auto& p : rooms.TakeOutgoing())
    {
        if (p.clientId == 4 && p.disconnectAfter && net::PeekType(p.bytes) == net::MessageType::REJECT)
        {
            kicked = net::DecodeReject(p.bytes)->reason == "kicked: too loud";
        }
    }
    CHECK(kicked);

    // Leaving is announced too.
    TextsOf(ann);
    cy.Send(cy.session.LeaveRoom());
    Pump(rooms, all);
    CHECK(Saw(TextsOf(ann), "Cy left for Lobby"));
    rooms.OnDisconnect(2);
    Pump(rooms, all);
    CHECK(Saw(TextsOf(ann), "Bo left the server"));
}

namespace
{

// A server with accounts, for the tests below: its ticket checker, and
// tickets for players (account id, name) bound to their connection keys.
struct TicketedServer
{
    net::PublicKey serverKey{};
    net::PublicKey signerPublic{};
    std::array<std::uint8_t, 64> signerSecret{};
    std::unique_ptr<net::TicketChecker> checker;
    static constexpr std::int64_t NOW = 1'900'000'000;

    explicit TicketedServer(RoomManager& rooms)
    {
        net::CryptoInit();
        randombytes_buf(serverKey.data(), serverKey.size());
        crypto_sign_keypair(signerPublic.data(), signerSecret.data());
        checker = std::make_unique<net::TicketChecker>(serverKey);
        checker->SetKeys({{1, signerPublic}});
        rooms.RequireTickets(checker.get(),
                             []
                             {
                                 return NOW;
                             });
    }

    // A Hello with a ticket, and the connection key it is for.
    std::pair<net::Hello, net::PublicKey> MakeHello(std::int64_t account, const std::string& name,
                                                    const std::string& room)
    {
        net::PublicKey connection{};
        randombytes_buf(connection.data(), connection.size());
        net::Ticket t;
        t.keyId = 1;
        randombytes_buf(t.id.data(), t.id.size());
        t.accountId = account;
        t.serverKey = serverKey;
        t.clientKey = connection;
        t.expires = NOW + 60;
        t.name = name;
        net::Hello h = ::MakeHello(name, room);
        h.ticket = net::SignTicket(t, signerSecret);
        return {h, connection};
    }
};

std::unique_ptr<Player> Ticketed(RoomManager& rooms, TicketedServer& server, std::uint32_t id, std::int64_t account,
                                 const std::string& name, const std::string& room)
{
    auto [h, key] = server.MakeHello(account, name, room);
    return std::make_unique<Player>(rooms, id, h, key);
}

std::vector<net::ChatMessage> DirectOf(Player& p)
{
    std::vector<net::ChatMessage> out;
    for (auto& line : p.session.TakeChat())
    {
        if (line.channel != net::ChatChannel::SYSTEM)
        {
            out.push_back(std::move(line));
        }
    }
    return out;
}

bool SystemSaid(Player& p, const std::string& part)
{
    for (const auto& line : p.session.TakeChat())
    {
        if (line.channel == net::ChatChannel::SYSTEM && line.text.find(part) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("Seasonal DMs: players reach those who messaged them this season, in any room")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(TwoRooms(), &error), error);
    TicketedServer server(rooms);
    rooms.SetSeason("2026-Q4");
    auto ann = Ticketed(rooms, server, 1, 101, "Ann", "Twin Bases CTF");
    auto bo = Ticketed(rooms, server, 2, 102, "Bo", "Twin Bases CTF");
    auto di = Ticketed(rooms, server, 3, 103, "Di", "Free for all");
    std::vector<Player*> all = {ann.get(), bo.get(), di.get()};
    Pump(rooms, all, 2);
    REQUIRE(di->session.GetState() == ClientSession::State::PLAYING);
    for (Player* p : all)
    {
        p->session.TakeChat();
    }
    (void)rooms.TakeDmContactsChanged();

    // Di is in another room and has never messaged Ann: Ann can't reach her.
    ann->Send(ann->session.ChatSend(net::ChatChannel::DIRECT, "hi Di", "Di"));
    Pump(rooms, all);
    CHECK(SystemSaid(*ann, "messaged you this season"));
    CHECK(DirectOf(*di).empty());

    // Ann DMs Bo in her room: Bo may now reach Ann from anywhere.
    ann->Send(ann->session.ChatSend(net::ChatChannel::DIRECT, "hello Bo", "Bo"));
    Pump(rooms, all);
    CHECK(DirectOf(*bo).size() == 1);
    CHECK(rooms.TakeDmContactsChanged());
    CHECK(rooms.GetDmContacts().MayMessage(102, 101));
    CHECK_FALSE(rooms.GetDmContacts().MayMessage(101, 102)); // Bo hasn't messaged Ann yet

    // Bo moves to the other room and still reaches Ann.
    rooms.OnDisconnect(2);
    auto bo2 = Ticketed(rooms, server, 4, 102, "Bo", "Free for all");
    all = {ann.get(), bo2.get(), di.get()};
    Pump(rooms, all, 2);
    bo2->session.TakeChat();
    ann->session.TakeChat();
    bo2->Send(bo2->session.ChatSend(net::ChatChannel::DIRECT, "still here", "ann"));
    Pump(rooms, all);
    const auto toAnn = DirectOf(*ann);
    REQUIRE(toAnn.size() == 1);
    CHECK(toAnn[0].text == "still here");
    CHECK(toAnn[0].from == "Bo");
    CHECK(DirectOf(*bo2).size() == 1); // senders see their own DMs
    // And now Ann may answer Bo across rooms too.
    ann->Send(ann->session.ChatSend(net::ChatChannel::DIRECT, "good", "Bo"));
    Pump(rooms, all);
    CHECK(DirectOf(*bo2).size() == 1);
    CHECK(DirectOf(*ann).size() == 1);

    // A new season: the lists start over (but the first season heard keeps them).
    rooms.SetSeason("2027-Q1");
    CHECK(rooms.TakeDmContactsChanged());
    CHECK(rooms.GetDmContacts().heardFrom.empty());
    bo2->Send(bo2->session.ChatSend(net::ChatChannel::DIRECT, "new season", "Ann"));
    Pump(rooms, all);
    CHECK(DirectOf(*ann).empty());
    CHECK(SystemSaid(*bo2, "messaged you this season"));
}

TEST_CASE("Account blocks: the server keeps a blocked player's chat and DMs away")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(TwoRooms(), &error), error);
    TicketedServer server(rooms);
    auto ann = Ticketed(rooms, server, 1, 101, "Ann", "Free for all");
    auto bo = Ticketed(rooms, server, 2, 102, "Bo", "Free for all");
    auto cy = Ticketed(rooms, server, 3, 103, "Cy", "Free for all");
    std::vector<Player*> all = {ann.get(), bo.get(), cy.get()};
    Pump(rooms, all, 2);
    for (Player* p : all)
    {
        p->session.TakeChat();
    }

    // Ann blocks Bo's account.
    ann->Send(net::Encode(net::BlockList{{102}}));
    bo->Send(bo->session.ChatSend(net::ChatChannel::ROOM, "hello all"));
    Pump(rooms, all);
    CHECK(DirectOf(*ann).empty());
    CHECK(DirectOf(*cy).size() == 1);
    CHECK(DirectOf(*bo).size() == 1); // Bo sees his own line, as ever

    // Bo's DM to Ann looks sent to Bo, but never arrives.
    bo->Send(bo->session.ChatSend(net::ChatChannel::DIRECT, "psst", "Ann"));
    Pump(rooms, all);
    CHECK(DirectOf(*ann).empty());
    const auto echo = DirectOf(*bo);
    REQUIRE(echo.size() == 1);
    CHECK(echo[0].to == "Ann");
    CHECK_FALSE(rooms.GetDmContacts().MayMessage(102, 101)); // and earns no contact

    // Ann can't DM Bo while she blocks him, and is told why.
    ann->Send(ann->session.ChatSend(net::ChatChannel::DIRECT, "go away", "Bo"));
    Pump(rooms, all);
    CHECK(SystemSaid(*ann, "You've blocked Bo"));
    CHECK(DirectOf(*bo).empty());

    // Each list replaces the last: unblocked, Bo is heard again.
    ann->Send(net::Encode(net::BlockList{}));
    bo->Send(bo->session.ChatSend(net::ChatChannel::ROOM, "back"));
    Pump(rooms, all);
    CHECK(DirectOf(*ann).size() == 1);
}

TEST_CASE("Block lists round-trip, capped")
{
    net::BlockList list{{1, 2, -3, std::numeric_limits<std::int64_t>::max()}};
    const auto bytes = net::Encode(list);
    const auto back = net::DecodeBlockList(bytes);
    REQUIRE(back);
    CHECK(*back == list);
    CHECK_FALSE(net::DecodeBlockList(std::span(bytes).first(bytes.size() - 1)));
    auto longer = bytes;
    longer.push_back(0);
    CHECK_FALSE(net::DecodeBlockList(longer));

    net::BlockList many;
    many.accounts.resize(net::MAX_BLOCK_LIST + 50, 7);
    const auto capped = net::DecodeBlockList(net::Encode(many));
    REQUIRE(capped);
    CHECK(capped->accounts.size() == net::MAX_BLOCK_LIST);
    auto tooMany = net::Encode(net::BlockList{});
    tooMany[1] = 0xFF; // a count past the cap
    tooMany[2] = 0xFF;
    CHECK_FALSE(net::DecodeBlockList(tooMany));
}

TEST_CASE("The seasonal DM list: seasons, and its file")
{
    DmContacts c;
    CHECK(c.Record(1, 2));
    CHECK_FALSE(c.Record(1, 2));
    CHECK(c.MayMessage(2, 1));
    CHECK_FALSE(c.MayMessage(1, 2));
    CHECK(c.SetSeason("2026-Q4")); // the first season heard keeps what's there
    CHECK(c.MayMessage(2, 1));
    CHECK_FALSE(c.SetSeason("2026-Q4"));
    CHECK_FALSE(c.SetSeason(""));
    c.Record(3, 2);
    c.Record(5, 4);

    const auto file = std::filesystem::temp_directory_path() / "tg_dm_contacts.json";
    std::filesystem::remove(file);
    std::string error;
    const auto missing = LoadDmContacts(file, &error);
    REQUIRE(missing);
    CHECK(missing->heardFrom.empty());
    REQUIRE_MESSAGE(SaveDmContacts(file, c, &error), error);
    const auto back = LoadDmContacts(file, &error);
    REQUIRE_MESSAGE(back, error);
    CHECK(*back == c);

    CHECK(c.SetSeason("2027-Q1"));
    CHECK(c.heardFrom.empty());
    CHECK(c.season == "2027-Q1");

    std::ofstream(file) << "{ not json";
    CHECK_FALSE(LoadDmContacts(file, &error));
    std::ofstream(file) << R"({"season": "x", "heard_from": {"7": ["not a number"]}})";
    CHECK_FALSE(LoadDmContacts(file, &error));
    std::filesystem::remove(file);
}

TEST_CASE("Finished matches are reported with each signed-in player's part, and rank tiers reach the tanks")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    ServerConfig config;
    RoomSpec quick;
    quick.name = "Quick";
    quick.mode = sim::GameMode::FREE_FOR_ALL;
    quick.timeLimit = 31.0f; // the service takes matches of 30 s or more
    quick.scoreLimit = 0;
    quick.bots = 1;
    config.rooms = {quick};
    REQUIRE_MESSAGE(rooms.Configure(config, &error), error);
    TicketedServer server(rooms);
    auto ann = Ticketed(rooms, server, 1, 101, "Ann", "Quick");
    auto bo = Ticketed(rooms, server, 2, 102, "Bo", "Quick");
    std::vector<Player*> all = {ann.get(), bo.get()};
    Pump(rooms, all, 2);
    REQUIRE(bo->session.GetState() == ClientSession::State::PLAYING);
    const auto accounts = rooms.Accounts();
    CHECK(std::set<std::int64_t>(accounts.begin(), accounts.end()) == std::set<std::int64_t>{101, 102});

    // Rank tiers from the account service show on the players' tanks, and
    // reach the clients.
    rooms.SetRankTiers({{102, 3}});
    Pump(rooms, all, 12);
    const HostedRoom& room = *rooms.FindRoom("Quick");
    const auto tierOf = [&](std::uint32_t clientId)
    {
        return room.GetRoom().GetWorld().FindTank(room.GetRoom().TankOf(clientId))->rankTier;
    };
    CHECK(tierOf(1) == 0);
    CHECK(tierOf(2) == 3);
    const auto view = bo->session.View(1.0f);
    const auto mine = std::find_if(view.tanks.begin(), view.tanks.end(),
                                   [&](const sim::Tank& t)
                                   {
                                       return t.id == bo->session.LocalTankId();
                                   });
    REQUIRE(mine != view.tanks.end());
    CHECK(mine->rankTier == 3);
    rooms.SetRankTiers({{101, 4}}); // each set replaces the last
    Pump(rooms, all);
    CHECK(tierOf(1) == 4);
    CHECK(tierOf(2) == 0);

    // Bo drops out for five seconds and comes back on a new connection.
    Pump(rooms, all, 600);
    rooms.OnDisconnect(2);
    all = {ann.get()};
    Pump(rooms, all, 300);
    auto bo2 = Ticketed(rooms, server, 3, 102, "Bo", "Quick");
    all = {ann.get(), bo2.get()};
    Pump(rooms, all, 2);
    REQUIRE(bo2->session.GetState() == ClientSession::State::PLAYING);
    CHECK(rooms.TakeResults().empty());

    // The match runs out.
    std::vector<MatchResult> results;
    for (int i = 0; i < 2000 && results.empty(); ++i)
    {
        Pump(rooms, all);
        results = rooms.TakeResults();
    }
    REQUIRE(results.size() == 1);
    const MatchResult& r = results[0];
    CHECK(r.room == "Quick");
    CHECK(r.mode == "ffa");
    CHECK(r.teams == 1);
    CHECK(r.teamScores.size() == 1);
    CHECK(r.duration == doctest::Approx(31.0).epsilon(0.01));
    REQUIRE(r.players.size() == 2); // the bot isn't in it
    const auto& annPart = r.players[0].accountId == 101 ? r.players[0] : r.players[1];
    const auto& boPart = r.players[0].accountId == 102 ? r.players[0] : r.players[1];
    CHECK(annPart.name == "Ann");
    CHECK(annPart.seconds == doctest::Approx(r.duration).epsilon(0.02));
    CHECK(boPart.seconds == doctest::Approx(r.duration - 5.0).epsilon(0.05)); // one entry, both connections
    CHECK(boPart.ticketId != std::array<std::uint8_t, 16>{});

    // The next match starts from nothing; a match with one signed-in player isn't reported.
    rooms.OnDisconnect(3);
    all = {ann.get()};
    for (int i = 0; i < 2700; ++i)
    {
        Pump(rooms, all);
    }
    CHECK(rooms.TakeResults().empty());

    // As the account service reads it.
    const std::array<std::uint8_t, 16> reportId{1, 2, 3};
    const auto json = nlohmann::json::parse(MatchReportJson(r, reportId, 1'900'000'000));
    CHECK(json.at("report_id") == "01020300000000000000000000000000");
    CHECK(json.at("mode") == "ffa");
    CHECK(json.at("ended") == 1'900'000'000);
    CHECK(json.at("players").size() == 2);
    CHECK(json.at("players")[0].at("ticket_id").get<std::string>().size() == 32);
    CHECK(json.at("team_scores").size() == 1);
}

TEST_CASE("Moderation: bans drop players, mutes silence them, and reports carry the reported player's chat")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(TwoRooms(), &error), error);
    TicketedServer server(rooms);
    constexpr std::int64_t NOW = TicketedServer::NOW;
    auto ann = Ticketed(rooms, server, 1, 101, "Ann", "Free for all");
    auto bo = Ticketed(rooms, server, 2, 102, "Bo", "Free for all");
    auto cy = Ticketed(rooms, server, 3, 103, "Cy", "Lobby");
    std::vector<Player*> all = {ann.get(), bo.get(), cy.get()};
    Pump(rooms, all, 2);
    for (Player* p : all)
    {
        p->session.TakeChat();
    }

    // Bo says things; Ann reports him (by name, any case). Only Bo's lines
    // go with it, as said (before the filter), and only Ann's account and his.
    bo->Send(bo->session.ChatSend(net::ChatChannel::ROOM, "first"));
    ann->Send(ann->session.ChatSend(net::ChatChannel::ROOM, "stop it"));
    bo->Send(bo->session.ChatSend(net::ChatChannel::DIRECT, "no", "Ann"));
    Pump(rooms, all);
    ann->Send(net::Encode(net::ReportPlayer{"bo", net::ReportCategory::CHAT, "  rude \x07 all game "}));
    Pump(rooms, all);
    CHECK(SystemSaid(*ann, "your report about Bo went to the moderators"));
    auto reports = rooms.TakeReports();
    REQUIRE(reports.size() == 1);
    CHECK(reports[0].reporter == 101);
    CHECK(reports[0].reported == 102);
    CHECK(reports[0].category == net::ReportCategory::CHAT);
    CHECK(reports[0].details == "rude all game");
    REQUIRE(reports[0].chat.size() == 2);
    CHECK(reports[0].chat[0].text == "first");
    CHECK(reports[0].chat[0].channel == "room");
    CHECK(reports[0].chat[1].channel == "dm");
    CHECK(reports[0].chat[1].fromAccount == 102);
    CHECK(reports[0].chat[1].at == NOW);
    const auto json = nlohmann::json::parse(PlayerReportJson(reports[0]));
    CHECK(json["category"] == "chat");
    CHECK(json["chat"].size() == 2);
    CHECK(json["chat"][0]["from"] == 102);

    // Not straight after the last one; not oneself; not someone absent.
    ann->Send(net::Encode(net::ReportPlayer{"Cy", net::ReportCategory::OTHER, ""}));
    Pump(rooms, all);
    CHECK(SystemSaid(*ann, "wait a moment"));
    Pump(rooms, all, static_cast<int>(15 * sim::TICK_RATE));
    for (Player* p : all)
    {
        p->session.TakeChat();
    }
    ann->Send(net::Encode(net::ReportPlayer{"Ann", net::ReportCategory::OTHER, ""}));
    Pump(rooms, all);
    CHECK(SystemSaid(*ann, "That's you"));
    ann->Send(net::Encode(net::ReportPlayer{"Dee", net::ReportCategory::OTHER, ""}));
    Pump(rooms, all);
    CHECK(SystemSaid(*ann, "No one named 'Dee'"));
    // Cy, in another room, can be reported (with no chat of his seen).
    ann->Send(net::Encode(net::ReportPlayer{"Cy", net::ReportCategory::CHEATING, ""}));
    Pump(rooms, all);
    reports = rooms.TakeReports();
    REQUIRE(reports.size() == 1);
    CHECK(reports[0].chat.empty());

    // Muted by the moderators: Ann's chat goes nowhere, and she is told why.
    SanctionMap sanctions;
    sanctions[101].mute = Sanction{"Spam", NOW + 3600};
    rooms.SetSanctions(sanctions);
    for (Player* p : all)
    {
        p->session.TakeChat();
    }
    ann->Send(ann->session.ChatSend(net::ChatChannel::ROOM, "hello?"));
    Pump(rooms, all);
    CHECK(SystemSaid(*ann, "You are muted for 1 more hour: Spam"));
    CHECK(DirectOf(*bo).empty());
    // Lifted (the next heartbeat no longer names it): heard again.
    rooms.SetSanctions({});
    ann->Send(ann->session.ChatSend(net::ChatChannel::ROOM, "hello"));
    Pump(rooms, all);
    CHECK(DirectOf(*bo).size() == 1);
    // A mute that has run out doesn't count.
    sanctions[101].mute = Sanction{"Spam", NOW - 1};
    rooms.SetSanctions(sanctions);
    ann->Send(ann->session.ChatSend(net::ChatChannel::ROOM, "again"));
    Pump(rooms, all);
    CHECK(DirectOf(*bo).size() == 1);

    // Banned: Bo is dropped, told why; he can't come back while it lasts.
    sanctions.clear();
    sanctions[102].ban = Sanction{"Cheating", 0};
    rooms.SetSanctions(sanctions);
    bool dropped = false;
    for (const auto& p : rooms.TakeOutgoing())
    {
        if (p.clientId == 2 && p.disconnectAfter && net::PeekType(p.bytes) == net::MessageType::REJECT)
        {
            dropped = net::DecodeReject(p.bytes)->reason == "You are banned until it is lifted: Cheating";
        }
    }
    CHECK(dropped);
    const auto accounts = rooms.Accounts();
    CHECK(std::find(accounts.begin(), accounts.end(), 102) == accounts.end());
    rooms.OnDisconnect(2);
    auto again = Ticketed(rooms, server, 4, 102, "Bo", "Free for all");
    Pump(rooms, {again.get()});
    CHECK(again->session.GetState() == ClientSession::State::REJECTED);
    CHECK(again->session.RejectReason() == "You are banned until it is lifted: Cheating");
}

TEST_CASE("Moderation: reports round-trip, sanctions parse, and how long they last reads well")
{
    const net::ReportPlayer report{"Some One", net::ReportCategory::GRIEFING, "blocked the spawn"};
    const auto bytes = net::Encode(report);
    CHECK(net::DecodeReportPlayer(bytes) == report);
    CHECK_FALSE(net::DecodeReportPlayer(std::span(bytes).first(bytes.size() - 1)));
    auto bad = bytes;
    const auto other = net::Encode(net::ReportPlayer{report.name, net::ReportCategory::CHEATING, report.details});
    const auto at = std::mismatch(bad.begin(), bad.end(), other.begin()).first;
    REQUIRE(at != bad.end());
    *at = 9; // no such category
    CHECK_FALSE(net::DecodeReportPlayer(bad));
    CHECK(net::ParseReportCategory("cheating") == net::ReportCategory::CHEATING);
    CHECK_FALSE(net::ParseReportCategory("rudeness"));

    const auto parsed = ParseSanctions(
        R"({"7":{"ban":{"reason":"Cheating","until":0}},"8":{"mute":{"reason":"Spam","until":1900000600}},)"
        R"("x":{"ban":{}},"9":"no","10":{}})");
    REQUIRE(parsed.size() == 2);
    CHECK(parsed.at(7).ban == Sanction{"Cheating", 0});
    CHECK_FALSE(parsed.at(7).mute);
    CHECK(parsed.at(8).mute == Sanction{"Spam", 1900000600});
    CHECK(ParseSanctions("not json").empty());

    constexpr std::int64_t NOW = 1'900'000'000;
    CHECK(DescribeUntil({"", 0}, NOW) == "until it is lifted");
    CHECK(DescribeUntil({"", NOW + 30}, NOW) == "for 1 more minute");
    CHECK(DescribeUntil({"", NOW + 3 * 3600}, NOW) == "for 3 more hours");
    CHECK(DescribeUntil({"", NOW + 7 * 86400}, NOW) == "for 7 more days");
}

TEST_CASE("A map made in the editor plays through a local server, and reloads when saved")
{
    // A map as the editor makes one: a new map, a spawn point and a box.
    const auto dir = std::filesystem::temp_directory_path() / "tankgame_playtest" / "maps";
    std::filesystem::create_directories(dir);
    const auto file = dir / "editor_made.json";
    edit::MapDocument doc = edit::MapDocument::Blank();
    std::string error;
    const auto spawn = edit::NewEntity(doc, "spawn", {10.0f, 0.0f, 0.0f});
    const auto box = edit::NewEntity(doc, "box", {0.0f, 0.0f, 20.0f});
    REQUIRE(spawn);
    REQUIRE(box);
    REQUIRE(doc.Apply("place", edit::AddEntities({*spawn, *box})));
    REQUIRE_MESSAGE(doc.Save(file, &error), error);

    // The editor's play-test server: one room on that file, watched.
    ServerConfig config;
    RoomSpec spec;
    spec.name = "Play-test";
    spec.map = file.string();
    spec.mode = sim::GameMode::FREE_FOR_ALL;
    spec.bots = 1;
    config.rooms = {spec};
    config.landing = "Play-test";
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(config, &error), error);
    rooms.SetWatchMaps(true);
    HostedRoom* room = rooms.FindRoom("Play-test");
    REQUIRE(room);
    const std::size_t solidsBefore = room->GetRoom().GetWorld().Solids().size();

    const sim::Loadout sniper = GetDefs().presets.at("sniper").loadout;
    Player ann(rooms, 1, MakeHello("Ann"));
    Pump(rooms, {&ann}, 3);
    REQUIRE(ann.session.GetState() == ClientSession::State::PLAYING);
    CHECK(rooms.RoomOf(1)->Name() == "Play-test");
    ann.Send(ann.session.LoadoutRequest(sniper));
    Pump(rooms, {&ann}, 30);
    CHECK(ann.session.Stats().snapshotsReceived > 0);

    // Saved again with another box: the room is built again and Ann is moved
    // into it, build kept; the bot comes back too.
    const auto second = edit::NewEntity(doc, "box", {-20.0f, 0.0f, 0.0f});
    REQUIRE(second);
    REQUIRE(doc.Apply("place", edit::AddEntities({*second})));
    REQUIRE_MESSAGE(doc.Save(file, &error), error);
    std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(5));
    Pump(rooms, {&ann}, static_cast<int>(sim::TICK_RATE * 2));
    CHECK(ann.session.RoomChanges() == 1);
    REQUIRE(ann.session.GetState() == ClientSession::State::PLAYING);
    room = rooms.FindRoom("Play-test");
    REQUIRE(room);
    CHECK(rooms.RoomOf(1) == room);
    CHECK(room->GetRoom().GetWorld().Solids().size() == solidsBefore + 1);
    CHECK(ann.session.GetWorld()->GetMap().entities.size() == 3);
    REQUIRE(room->GetRoom().GetWorld().FindTank(ann.session.LocalTankId()));
    CHECK(room->GetRoom().GetWorld().FindTank(ann.session.LocalTankId())->loadout == sniper);
    CHECK(room->GetRoom().GetWorld().Tanks().size() == 2); // Ann and the bot

    // A save that doesn't load leaves the room playing as it was.
    std::ofstream(file) << "{ not json";
    std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(10));
    Pump(rooms, {&ann}, static_cast<int>(sim::TICK_RATE * 2));
    CHECK(ann.session.RoomChanges() == 1);
    CHECK(ann.session.GetState() == ClientSession::State::PLAYING);
    CHECK(rooms.FindRoom("Play-test") == room);

    // The console command reloads it too, once it loads again.
    REQUIRE_MESSAGE(doc.Save(file, &error), error);
    CHECK(rooms.RunCommand("reload").front() == "reloaded 'Play-test'");
    Pump(rooms, {&ann}, 3);
    CHECK(ann.session.RoomChanges() == 2);
    CHECK(ann.session.GetState() == ClientSession::State::PLAYING);
    CHECK(rooms.RunCommand("reload Nowhere").front() == "no room called 'Nowhere'");
    std::filesystem::remove_all(dir.parent_path());
}

TEST_CASE("Room names from players: valid text, nothing hidden, filtered, and no look-alikes by case")
{
    CHECK(IsValidRoomName("Ann's room"));
    CHECK(IsValidRoomName("\xc3\x89t\xc3\xa9")); // Été
    for (const char* bad : {"\xff\xfe", "half \xc3",
                            "a\xe2\x80\xae"
                            "b",
                            "a\xe2\x80\x8b"
                            "b",
                            "tab\there", "two  spaces", " x", "x "})
    {
        CAPTURE(bad);
        CHECK_FALSE(IsValidRoomName(bad));
    }
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(ServerConfig{}, &error), error);
    rooms.GetChatFilter().AddWord("zorkle");
    Player ann(rooms, 1, MakeHello("Ann"));
    Pump(rooms, {&ann});
    const auto tryName = [&](const std::string& name)
    {
        ann.Send(ann.session.CreateRoom(OwnRoom(name)));
        Pump(rooms, {&ann});
        return Refusal(ann);
    };
    CHECK(tryName("\xff\xfe").find("room name") != std::string::npos);
    CHECK(tryName("Zorkle club") == "that room name isn't allowed here");
    CHECK(tryName("LOBBY").find("already a room named") != std::string::npos);
    CHECK(rooms.RoomCount() == 1);

    // Whatever gets into a report, writing it never throws.
    MatchResult result;
    result.room = "\xff\xfe";
    result.players.resize(2);
    std::string json;
    CHECK_NOTHROW(json = MatchReportJson(result, {}, 0));
    CHECK(nlohmann::json::accept(json));
}

TEST_CASE("A client that floods is dropped at once, and the others play on")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(ServerConfig{}, &error), error);
    Player ann(rooms, 1, MakeHello("Ann"));
    Player bo(rooms, 2, MakeHello("Bo"));
    Pump(rooms, {&ann, &bo}, 3);
    REQUIRE(rooms.RoomOf(2) != nullptr);

    // A player's real traffic never comes near: inputs every tick, for half a minute.
    for (int i = 0; i < 1800; ++i)
    {
        bo.Send(bo.session.Tick({}));
        Pump(rooms, {&ann, &bo});
    }
    CHECK(rooms.RoomOf(2) != nullptr);
    // Nor does catching up after a stall of several seconds.
    for (int i = 0; i < 400; ++i)
    {
        bo.Send(bo.session.Tick({}));
    }
    Pump(rooms, {&ann, &bo});
    CHECK(rooms.RoomOf(2) != nullptr);

    int sent = 0;
    const auto junk = net::Encode(net::Ready{});
    for (; sent < 100000 && rooms.RoomOf(1); ++sent)
    {
        ann.Send(junk);
    }
    CHECK(sent < 2000);
    CHECK(rooms.GetRoom(0).GetRoom().PlayerCount() == 1); // its tank went with it
    bool told = false;
    for (const auto& p : rooms.TakeOutgoing())
    {
        told = told || (p.clientId == 1 && p.disconnectAfter && net::PeekType(p.bytes) == net::MessageType::REJECT);
    }
    CHECK(told);
    ann.Send(net::Encode(MakeHello("Ann"))); // not heard any more
    CHECK(rooms.RoomOf(1) == nullptr);
    CHECK(rooms.TakeOutgoing().empty());
    Pump(rooms, {&bo}, 5);
    CHECK(bo.session.GetState() == ClientSession::State::PLAYING);
    CHECK(rooms.PlayerCount() == 1);
}

TEST_CASE("Requests that cost the server something are limited per client")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(TwoRooms(), &error), error);
    TicketedServer server(rooms);
    auto ann = Ticketed(rooms, server, 1, 101, "Ann", "Lobby");
    auto bo = Ticketed(rooms, server, 2, 102, "Bo", "Lobby");
    std::vector<Player*> all = {ann.get(), bo.get()};
    Pump(rooms, all, 2);
    const auto answers = [&](std::uint32_t id, net::MessageType type)
    {
        int n = 0;
        for (const auto& p : rooms.TakeOutgoing())
        {
            n += p.clientId == id && net::PeekType(p.bytes) == type;
        }
        return n;
    };

    for (int i = 0; i < 200; ++i)
    {
        ann->Send(net::Encode(net::RoomListRequest{false}));
    }
    CHECK(answers(1, net::MessageType::ROOM_LIST) <= 10);

    // Moving back and forth: a couple of dozen, then refused until time passes.
    const std::uint32_t ffa = rooms.FindRoom("Free for all")->Id();
    for (int i = 0; i < 100; ++i)
    {
        ann->Send(net::Encode(net::JoinRoom{ffa}));
        ann->Send(net::Encode(net::LeaveRoom{}));
    }
    CHECK(answers(1, net::MessageType::WELCOME) <= 20);
    Pump(rooms, all, 120);
    REQUIRE(rooms.RoomOf(1));

    // Block lists: however many come at once, the last one counts.
    for (int i = 0; i < 50; ++i)
    {
        ann->Send(net::Encode(net::BlockList{}));
    }
    ann->Send(net::Encode(net::BlockList{{102}}));
    Pump(rooms, all, 130);
    DirectOf(*ann);
    REQUIRE(rooms.RoomOf(1) == rooms.RoomOf(2));
    bo->Send(bo->session.ChatSend(net::ChatChannel::ROOM, "hello"));
    Pump(rooms, all);
    CHECK(DirectOf(*ann).empty());
}

TEST_CASE("Connections that never say Hello are dropped, and one refused isn't heard again")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(ServerConfig{}, &error), error);
    const auto rejects = [&](std::uint32_t id)
    {
        int n = 0;
        for (const auto& p : rooms.TakeOutgoing())
        {
            n += p.clientId == id && p.disconnectAfter;
        }
        return n;
    };
    rooms.OnConnect(1);
    for (int i = 0; i < 5 * 60; ++i)
    {
        rooms.Tick();
    }
    rooms.OnPacket(1, net::Encode(net::Ready{})); // not a Hello: buys no time
    CHECK(rejects(1) == 0);
    for (int i = 0; i < 6 * 60; ++i)
    {
        rooms.Tick();
    }
    CHECK(rejects(1) == 1);

    // Refused by the manager (no such room) or by the room (a bad loadout).
    rooms.OnConnect(2);
    rooms.OnPacket(2, net::Encode(MakeHello("Bo", "Now\xffhere")));
    for (int i = 0; i < 20; ++i)
    {
        rooms.OnPacket(2, net::Encode(MakeHello("Bo")));
    }
    CHECK(rejects(2) == 1);
    CHECK(rooms.RoomOf(2) == nullptr);
    rooms.OnConnect(3);
    net::Hello bad = MakeHello("Cy");
    bad.loadout.main = "nope";
    rooms.OnPacket(3, net::Encode(bad));
    CHECK(rejects(3) == 1);
    CHECK(rooms.RoomOf(3) == nullptr);
    rooms.OnPacket(3, net::Encode(MakeHello("Cy")));
    CHECK(rejects(3) == 0);
    CHECK(rooms.PlayerCount() == 0);
}

TEST_CASE("A player's room stays theirs when they connect again")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    SUBCASE("by account")
    {
        REQUIRE_MESSAGE(rooms.Configure(ServerConfig{}, &error), error);
        TicketedServer server(rooms);
        auto ann = Ticketed(rooms, server, 1, 101, "Ann", "");
        Pump(rooms, {ann.get()}, 2);
        ann->Send(ann->session.CreateRoom(OwnRoom("Ann's room")));
        Pump(rooms, {ann.get()}, 2);
        REQUIRE(rooms.RoomCount() == 2);
        rooms.OnDisconnect(1);
        auto again = Ticketed(rooms, server, 2, 101, "Ann", "");
        Pump(rooms, {again.get()}, 2);
        again->Send(again->session.CreateRoom(OwnRoom("Another")));
        Pump(rooms, {again.get()}, 2);
        CHECK(Refusal(*again) == "you already have a room open");
        CHECK(rooms.RoomCount() == 2);
    }
    SUBCASE("by address, without accounts")
    {
        REQUIRE_MESSAGE(rooms.Configure(ServerConfig{}, &error), error);
        constexpr std::uint32_t HOME = 0x0100007f;
        const auto open = [&](std::uint32_t id, std::uint32_t address, const std::string& name)
        {
            rooms.OnConnect(id, {}, address);
            rooms.OnPacket(id, net::Encode(MakeHello("P" + std::to_string(id))));
            rooms.OnPacket(id, net::Encode(net::Ready{}));
            const std::size_t before = rooms.RoomCount();
            rooms.OnPacket(id, net::Encode(OwnRoom(name)));
            rooms.FinishBuilds();
            return rooms.RoomCount() > before;
        };
        CHECK(open(1, HOME, "One"));
        CHECK(open(2, HOME, "Two")); // someone else in the same house
        rooms.OnDisconnect(1);
        CHECK_FALSE(open(3, HOME, "Three")); // left one behind
        CHECK(open(4, 0x0200007f, "Four"));
    }
}

TEST_CASE("Kicked players are out of their room at once")
{
    std::string error;
    RoomManager rooms(GetDefs(), DataDir());
    REQUIRE_MESSAGE(rooms.Configure(ServerConfig{}, &error), error);
    Player ann(rooms, 1, MakeHello("Ann"));
    Player bo(rooms, 2, MakeHello("Bo"));
    Pump(rooms, {&ann, &bo}, 2);
    REQUIRE(rooms.GetRoom(0).GetRoom().GetWorld().Tanks().size() == 2);
    rooms.RunCommand("kick Bo");
    CHECK(rooms.RoomOf(2) == nullptr);
    CHECK(rooms.GetRoom(0).GetRoom().GetWorld().Tanks().size() == 1);
    bo.Send(bo.session.Tick({}));
    Pump(rooms, {&ann, &bo});
    CHECK(bo.session.GetState() == ClientSession::State::REJECTED);
    rooms.OnDisconnect(2); // when the connection ends
    CHECK(rooms.PlayerCount() == 1);
}
