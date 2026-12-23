// The server's rooms: the config file, building rooms, routing connections
// to the room their Hello names.

#include "core/Paths.h"
#include "game/ClientSession.h"
#include "game/Protocol.h"
#include "game/RoomManager.h"
#include "net/Messages.h"
#include "net/Net.h"
#include "sim/Defs.h"
#include "sim/SimConfig.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

using namespace tg;
using namespace tg::game;

namespace {

const sim::Defs& defs()
{
    static const sim::Defs d = [] {
        const auto dir = findDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto loaded = sim::loadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

std::filesystem::path dataDir()
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    return *dir;
}

std::filesystem::path writeTemp(const std::string& name, const std::string& text)
{
    const auto path = std::filesystem::temp_directory_path() / name;
    std::ofstream(path) << text;
    return path;
}

net::Hello hello(const std::string& name, const std::string& room = "")
{
    net::Hello h;
    h.protocolVersion = net::kProtocolVersion;
    h.playerName = name;
    h.loadout = toWire(defs().defaultLoadout("medium"));
    h.room = room;
    return h;
}

// The two-room server the tests share: the lobby, a CTF room and a free-for-all room.
ServerConfig twoRooms()
{
    ServerConfig config;
    RoomSpec ctf;
    ctf.name = "Twin Bases CTF";
    ctf.map = "twin_bases";
    ctf.mode = sim::GameMode::CaptureTheFlag;
    ctf.bots = 2;
    RoomSpec ffa;
    ffa.name = "Free for all";
    ffa.mode = sim::GameMode::FreeForAll;
    config.rooms = {ctf, ffa};
    return config;
}

} // namespace

TEST_CASE("Server config files")
{
    std::string error;
    SUBCASE("a full config")
    {
        const auto file = writeTemp("tg_server_config.json", R"({
          // comments are fine
          "contentRate": 128,
          "lobby": { "map": "gatehouse", "bots": 1 },
          "landing": "Duel",
          "rooms": [
            { "name": "Duel", "map": "proving_ground", "mode": "ffa", "scoreLimit": 5, "timeLimit": 3,
              "bots": 1, "botSkill": "hard", "botLoadout": "sniper", "scripts": ["examples/kill_points"] },
            { "name": "Bases", "map": "twin_bases", "mode": "ctf", "teams": 2, "friendlyFire": true }
          ]
        })");
        const auto config = loadServerConfig(file, &error);
        REQUIRE_MESSAGE(config, error);
        CHECK(config->contentBytesPerSecond == 128 * 1024);
        CHECK(config->lobby.map == "gatehouse");
        CHECK(config->lobby.bots == 1);
        CHECK(config->landing == "Duel");
        REQUIRE(config->rooms.size() == 2);
        const RoomSpec& duel = config->rooms[0];
        CHECK(duel.mode == sim::GameMode::FreeForAll);
        CHECK(duel.scoreLimit == 5);
        CHECK(duel.timeLimit == doctest::Approx(180.0f));
        CHECK(duel.botSkill == BotSkill::Hard);
        CHECK(duel.botLoadout == "sniper");
        CHECK(duel.scripts == std::vector<std::string>{"examples/kill_points"});
        CHECK_FALSE(config->rooms[1].scoreLimit); // the mode's default
        CHECK(config->rooms[1].friendlyFire);

        RoomManager rooms(defs(), dataDir());
        REQUIRE_MESSAGE(rooms.configure(*config, &error), error);
        REQUIRE(rooms.roomCount() == 3);
        CHECK(rooms.room(0).name() == kLobbyName);
        CHECK(rooms.room(0).config().mode == sim::GameMode::Lobby);
        CHECK(rooms.room(0).config().mapName == "gatehouse");
        CHECK(rooms.room(1).config().scoreLimit == 5);
        CHECK(rooms.room(1).room().world().tanks().size() == 1);
        CHECK(rooms.room(2).config().scoreLimit == defs().match.defaultsFor(sim::GameMode::CaptureTheFlag).scoreLimit);
    }
    SUBCASE("mistakes are named")
    {
        CHECK_FALSE(loadServerConfig(writeTemp("tg_bad1.json", R"({ "rooms": [ { "name": "A", "mode": "race" } ] })"),
                                     &error));
        CHECK(error.find("room 1") != std::string::npos);
        CHECK(error.find("race") != std::string::npos);
        CHECK_FALSE(loadServerConfig(writeTemp("tg_bad2.json", R"({ "rooms": [ { "name": "A", "botSkill": "max" } ] })"),
                                     &error));
        CHECK(error.find("max") != std::string::npos);
        CHECK_FALSE(loadServerConfig(writeTemp("tg_bad3.json", R"({ "rooms": [ { "name": "A", "mode": "lobby" } ] })"),
                                     &error));
        CHECK_FALSE(loadServerConfig(writeTemp("tg_bad4.json", "{ not json"), &error));
        CHECK_FALSE(loadServerConfig(std::filesystem::temp_directory_path() / "tg_no_such_config.json", &error));
    }
}

TEST_CASE("Rooms are checked as they are built")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(twoRooms(), &error), error);
    CHECK(rooms.roomCount() == 3);

    RoomSpec spec;
    spec.name = "Free for all";
    CHECK_FALSE(rooms.addRoom(spec, &error)); // taken
    CHECK(error.find("two rooms") != std::string::npos);
    for (const char* bad : {"", " padded", "padded ", "this name is far too long for a room, really"}) {
        spec.name = bad;
        CHECK_FALSE(rooms.addRoom(spec, &error));
    }
    spec.name = "Nowhere";
    spec.map = "no_such_map";
    CHECK_FALSE(rooms.addRoom(spec, &error));
    CHECK(error.find("room 'Nowhere'") != std::string::npos);
    spec.map = "proving_ground";
    spec.mode = sim::GameMode::CaptureTheFlag; // no flag bases there
    CHECK_FALSE(rooms.addRoom(spec, &error));
    CHECK(error.find("flag base") != std::string::npos);
    spec.mode = sim::GameMode::FreeForAll;
    spec.scripts = {"examples/nope"};
    CHECK_FALSE(rooms.addRoom(spec, &error));
    spec.scripts = {};
    CHECK(rooms.addRoom(spec, &error));
    CHECK(rooms.roomCount() == 4);
    CHECK(rooms.findRoom("Nowhere"));
    CHECK_FALSE(rooms.setLanding("Elsewhere"));

    ServerConfig badLanding = twoRooms();
    badLanding.landing = "Elsewhere";
    RoomManager other(defs(), dataDir());
    CHECK_FALSE(other.configure(badLanding, &error));
    CHECK(error.find("Elsewhere") != std::string::npos);
}

TEST_CASE("Connections go to the room their Hello names")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(twoRooms(), &error), error);
    HostedRoom& lobby = rooms.room(0);
    HostedRoom& ctf = *rooms.findRoom("Twin Bases CTF");
    HostedRoom& ffa = *rooms.findRoom("Free for all");

    std::map<std::uint32_t, std::vector<net::MessageType>> received;
    std::map<std::uint32_t, net::Welcome> welcomes;
    std::map<std::uint32_t, std::string> rejected;
    std::set<std::uint32_t> dropped;
    auto pump = [&] {
        for (const auto& p : rooms.takeOutgoing()) {
            const auto type = net::peekType(p.bytes).value_or(net::MessageType{});
            received[p.clientId].push_back(type);
            if (type == net::MessageType::Welcome)
                welcomes[p.clientId] = *net::decodeWelcome(p.bytes);
            if (type == net::MessageType::Reject)
                rejected[p.clientId] = net::decodeReject(p.bytes)->reason;
            if (p.disconnectAfter)
                dropped.insert(p.clientId);
        }
    };
    auto join = [&](std::uint32_t id, const net::Hello& h) {
        rooms.onConnect(id);
        rooms.onPacket(id, net::encode(net::Ready{})); // before the Hello: ignored
        rooms.onPacket(id, net::encode(h));
        rooms.onPacket(id, net::encode(net::Ready{}));
        pump();
    };

    join(1, hello("Ann"));                    // no room: the lobby
    join(2, hello("Bo", "Twin Bases CTF"));
    join(3, hello("Cy", "Free for all"));
    join(4, hello("Di", "Nowhere"));
    rooms.tick();
    pump();

    CHECK(rooms.roomOf(1) == &lobby);
    CHECK(rooms.roomOf(2) == &ctf);
    CHECK(rooms.roomOf(3) == &ffa);
    CHECK(rooms.roomOf(4) == nullptr);
    CHECK(welcomes[1].mapName == "proving_ground");
    CHECK(welcomes[1].mode == static_cast<std::uint8_t>(sim::GameMode::Lobby));
    CHECK(welcomes[2].mapName == "twin_bases");
    CHECK(welcomes[3].mode == static_cast<std::uint8_t>(sim::GameMode::FreeForAll));
    CHECK(rejected[4] == "no room named 'Nowhere'");
    CHECK(dropped.contains(4));
    for (std::uint32_t id : {1u, 2u, 3u})
        CHECK(std::count(received[id].begin(), received[id].end(), net::MessageType::Joined) == 1);
    CHECK(lobby.room().world().tanks().size() == 1);
    CHECK(ctf.room().world().tanks().size() == 3); // Bo and two bots
    CHECK(ffa.room().world().tanks().size() == 1);
    CHECK(rooms.playerCount() == 3);

    // Each room ticks on its own clock; packets reach only their own room.
    CHECK(lobby.room().world().tickCount() == ctf.room().world().tickCount());
    rooms.onDisconnect(2);
    CHECK(ctf.room().world().tanks().size() == 2);
    CHECK(lobby.room().world().tanks().size() == 1);
    CHECK(rooms.roomOf(2) == nullptr);
    CHECK(rooms.playerCount() == 2);

    // A protocol mismatch is still explained, wherever the Hello was headed.
    net::Hello old = hello("Ed", "Free for all");
    old.protocolVersion = net::kProtocolVersion - 1;
    join(5, old);
    CHECK(rejected[5].find("protocol") != std::string::npos);

    // Landing somewhere else: newcomers without a room go there.
    REQUIRE(rooms.setLanding("Free for all"));
    join(6, hello("Fay"));
    CHECK(rooms.roomOf(6) == &ffa);
}

namespace {

// A player on a RoomManager: a ClientSession whose packets go straight to the manager.
struct Player {
    RoomManager& rooms;
    std::uint32_t id;
    ClientSession session;
    bool autoReady = true; // answer each Welcome with Ready, as the client does once content is in

    Player(RoomManager& r, std::uint32_t clientId, const net::Hello& h) : rooms(r), id(clientId), session(defs(), h)
    {
        rooms.onConnect(id);
        rooms.onPacket(id, session.helloPacket());
    }
    void send(const std::vector<std::uint8_t>& bytes) { rooms.onPacket(id, bytes); }
};

// Delivers what the manager sent, and readies players that got a Welcome.
void pump(RoomManager& rooms, std::vector<Player*> players, int ticks = 1)
{
    for (int i = 0; i < ticks; ++i) {
        rooms.tick();
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto& p : rooms.takeOutgoing())
                for (Player* player : players)
                    if (player->id == p.clientId)
                        player->session.onPacket(p.bytes);
            for (Player* player : players)
                if (player->autoReady && player->session.state() == ClientSession::State::Welcomed)
                    player->send(player->session.start(rooms.roomOf(player->id)->map()));
        }
    }
}

} // namespace

TEST_CASE("Players move between rooms over one connection")
{
    std::string error;
    ServerConfig config = twoRooms();
    RoomSpec full;
    full.name = "Full";
    full.mode = sim::GameMode::FreeForAll;
    full.bots = sim::kMaxPlayersPerRoom;
    config.rooms.push_back(full);
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(config, &error), error);
    HostedRoom& lobby = rooms.room(0);
    HostedRoom& ctf = *rooms.findRoom("Twin Bases CTF");

    Player ann(rooms, 1, hello("Ann"));
    Player bo(rooms, 2, hello("Bo"));
    pump(rooms, {&ann, &bo});
    REQUIRE(ann.session.state() == ClientSession::State::Playing);
    CHECK(lobby.room().world().tanks().size() == 2);

    // The list, from Ann's point of view.
    ann.send(ann.session.roomListRequest(false));
    pump(rooms, {&ann, &bo});
    REQUIRE(ann.session.roomList());
    const net::RoomList& list = *ann.session.roomList();
    REQUIRE(list.rooms.size() == 4);
    CHECK(list.yourRoom == lobby.id());
    CHECK(list.rooms[0].name == kLobbyName);
    CHECK(list.rooms[0].players == 2);
    CHECK(list.rooms[0].mode == static_cast<std::uint8_t>(sim::GameMode::Lobby));
    CHECK(list.rooms[1].name == "Twin Bases CTF");
    CHECK(list.rooms[1].bots == 2);
    CHECK(list.rooms[1].scores == std::vector<std::int32_t>{0, 0});
    CHECK(list.rooms[1].timeLimit == doctest::Approx(900.0f));
    CHECK(list.rooms[2].scores.size() == 1); // free-for-all: the leader's score
    CHECK(list.rooms[3].bots == sim::kMaxPlayersPerRoom);

    // Ann picks a sniper build in the lobby, then moves: it goes with her.
    const sim::Loadout sniper = defs().presets.at("sniper").loadout;
    ann.send(ann.session.loadoutRequest(sniper));
    pump(rooms, {&ann, &bo});
    ann.send(ann.session.joinRoom(ctf.id()));
    pump(rooms, {&ann, &bo}, 3);
    CHECK(ann.session.roomChanges() == 1);
    REQUIRE(ann.session.state() == ClientSession::State::Playing);
    CHECK(ann.session.welcome().mapName == "twin_bases");
    CHECK(rooms.roomOf(1) == &ctf);
    CHECK(lobby.room().world().tanks().size() == 1);
    REQUIRE(ctf.room().world().findTank(ann.session.localTankId()));
    const sim::Tank& annTank = *ctf.room().world().findTank(ann.session.localTankId());
    CHECK(annTank.name == "Ann");
    CHECK(annTank.loadout == sniper);
    CHECK(ann.session.world()->map().name == ctf.map().name);
    // She plays there: snapshots come in.
    pump(rooms, {&ann, &bo}, 30);
    CHECK(ann.session.stats().snapshotsReceived > 0);

    // Refusals leave her where she is.
    ann.send(ann.session.joinRoom(ctf.id()));
    pump(rooms, {&ann, &bo});
    auto result = ann.session.takeRoomResult();
    REQUIRE(result);
    CHECK(result->status == net::RoomResult::Status::Refused);
    CHECK(result->reason.find("already") != std::string::npos);
    ann.send(ann.session.joinRoom(rooms.findRoom("Full")->id()));
    pump(rooms, {&ann, &bo});
    result = ann.session.takeRoomResult();
    REQUIRE(result);
    CHECK(result->reason == "Full is full");
    ann.send(ann.session.joinRoom(9999));
    pump(rooms, {&ann, &bo});
    result = ann.session.takeRoomResult();
    REQUIRE(result);
    CHECK(result->reason == "that room is gone");
    CHECK(rooms.roomOf(1) == &ctf);
    CHECK(ann.session.roomChanges() == 1);

    // Back to the lobby.
    ann.send(ann.session.leaveRoom());
    pump(rooms, {&ann, &bo}, 3);
    CHECK(ann.session.roomChanges() == 2);
    CHECK(ann.session.state() == ClientSession::State::Playing);
    CHECK(rooms.roomOf(1) == &lobby);
    CHECK(lobby.room().world().tanks().size() == 2);
    CHECK(ctf.room().world().tanks().size() == 2); // the bots
    ann.send(ann.session.leaveRoom());
    pump(rooms, {&ann, &bo});
    result = ann.session.takeRoomResult();
    REQUIRE(result);
    CHECK(result->status == net::RoomResult::Status::Refused);

    // Moving while still loading the room (before Ready) works too.
    bo.autoReady = false;
    bo.send(bo.session.joinRoom(ctf.id()));
    pump(rooms, {&ann, &bo});
    REQUIRE(bo.session.state() == ClientSession::State::Welcomed);
    bo.send(bo.session.leaveRoom());
    pump(rooms, {&ann, &bo});
    bo.autoReady = true;
    pump(rooms, {&ann, &bo}, 2);
    CHECK(bo.session.roomChanges() == 2);
    CHECK(bo.session.state() == ClientSession::State::Playing);
    CHECK(rooms.roomOf(2) == &lobby);
    CHECK(ctf.room().playerCount() == 0);
    CHECK(lobby.room().world().tanks().size() == 2);
}

TEST_CASE("Subscribers get the room list when it changes")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(twoRooms(), &error), error);
    Player ann(rooms, 1, hello("Ann"));
    Player bo(rooms, 2, hello("Bo"));
    pump(rooms, {&ann, &bo});
    ann.send(ann.session.roomListRequest(true));
    bo.send(bo.session.roomListRequest(false));
    pump(rooms, {&ann, &bo});
    CHECK(ann.session.roomListsReceived() == 1);
    CHECK(bo.session.roomListsReceived() == 1);

    // Match clocks tick, so the list changes every second: Ann hears, Bo (who asked once) doesn't.
    pump(rooms, {&ann, &bo}, 3 * static_cast<int>(sim::kTickRate));
    CHECK(ann.session.roomListsReceived() >= 3);
    CHECK(ann.session.roomListsReceived() <= 4);
    CHECK(bo.session.roomListsReceived() == 1);
    CHECK(ann.session.roomList()->rooms[1].elapsed >= 2.0f);

    // Unsubscribing stops it.
    ann.send(ann.session.roomListRequest(false));
    pump(rooms, {&ann, &bo});
    const auto heard = ann.session.roomListsReceived();
    pump(rooms, {&ann, &bo}, 2 * static_cast<int>(sim::kTickRate));
    CHECK(ann.session.roomListsReceived() == heard);
}
