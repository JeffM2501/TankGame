// The server's rooms: the config file, building rooms, routing connections
// to the room their Hello names.

#include "core/Paths.h"
#include "game/ClientSession.h"
#include "game/Protocol.h"
#include "game/RoomManager.h"
#include "net/Messages.h"
#include "net/Net.h"
#include "net/Ticket.h"
#include "sim/Defs.h"
#include "sim/SimConfig.h"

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
        CHECK(config->playerRooms.enabled); // on by default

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
        CHECK_FALSE(loadServerConfig(writeTemp("tg_bad5.json", R"({ "playerRooms": { "modes": ["lobby"] } })"), &error));
        CHECK(error.find("playerRooms") != std::string::npos);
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

    Player(RoomManager& r, std::uint32_t clientId, const net::Hello& h, const net::PublicKey& connectionKey = {})
        : rooms(r), id(clientId), session(defs(), h)
    {
        rooms.onConnect(id, connectionKey);
        rooms.onPacket(id, session.helloPacket());
    }
    void send(const std::vector<std::uint8_t>& bytes) { rooms.onPacket(id, bytes); }
};

// Delivers what the manager sent, and readies players that got a Welcome.
void pump(RoomManager& rooms, std::vector<Player*> players, int ticks = 1)
{
    for (int i = 0; i < ticks; ++i) {
        rooms.finishBuilds(); // player rooms build in the background; tests wait for them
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

TEST_CASE("Player rooms config")
{
    std::string error;
    const auto config = loadServerConfig(writeTemp("tg_player_rooms.json", R"({
      "playerRooms": { "maps": ["twin_bases"], "modes": ["ctf", "tdm"], "scripts": ["examples/kill_points"],
                       "maxBots": 4, "maxScoreLimit": 10, "maxTimeLimit": 5, "maxRooms": 2, "perPlayer": 2,
                       "closeAfter": 30 }
    })"), &error);
    REQUIRE_MESSAGE(config, error);
    const PlayerRoomRules& rules = config->playerRooms;
    CHECK(rules.enabled);
    CHECK(rules.maps == std::vector<std::string>{"twin_bases"});
    CHECK(rules.modes == std::vector<sim::GameMode>{sim::GameMode::CaptureTheFlag, sim::GameMode::TeamDeathmatch});
    CHECK(rules.maxBots == 4);
    CHECK(rules.maxTimeLimit == doctest::Approx(300.0f));
    CHECK(rules.maxRooms == 2);
    CHECK(rules.perPlayer == 2);
    CHECK(rules.closeAfter == doctest::Approx(30.0f));

    const auto off = loadServerConfig(writeTemp("tg_no_player_rooms.json", R"({ "playerRooms": false })"), &error);
    REQUIRE(off);
    CHECK_FALSE(off->playerRooms.enabled);

    // The room list tells clients what they may open.
    {
        RoomManager offering(defs(), dataDir());
        REQUIRE_MESSAGE(offering.configure(*config, &error), error);
        const net::PlayerRoomOffer offer = offering.roomList(0).offer;
        CHECK(offer.enabled);
        CHECK(offer.maps == std::vector<std::string>{"twin_bases"});
        CHECK(offer.modes == std::vector<std::uint8_t>{static_cast<std::uint8_t>(sim::GameMode::CaptureTheFlag),
                                                       static_cast<std::uint8_t>(sim::GameMode::TeamDeathmatch)});
        CHECK(offer.scripts == std::vector<std::string>{"examples/kill_points"});
        CHECK(offer.maxBots == 4);
        CHECK(offer.maxScoreLimit == 10);
        CHECK(offer.maxTimeLimit == doctest::Approx(300.0f));
        RoomManager closed(defs(), dataDir());
        REQUIRE_MESSAGE(closed.configure(*off, &error), error);
        CHECK(closed.roomList(0).offer == net::PlayerRoomOffer{});
    }

    // Left out, the maps are every map that ships.
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(ServerConfig{}, &error), error);
    const auto& maps = rooms.playerRules().maps;
    CHECK(std::find(maps.begin(), maps.end(), "twin_bases") != maps.end());
    CHECK(std::find(maps.begin(), maps.end(), "gatehouse") != maps.end());
}

namespace {

net::CreateRoom ownRoom(const std::string& name, const std::string& map = "twin_bases",
                        sim::GameMode mode = sim::GameMode::CaptureTheFlag)
{
    net::CreateRoom r;
    r.name = name;
    r.map = map;
    r.mode = static_cast<std::uint8_t>(mode);
    r.bots = 2;
    r.botSkill = static_cast<std::uint8_t>(BotSkill::Easy);
    r.scoreLimit = 2;
    r.timeLimit = 120.0f;
    return r;
}

std::string refusal(Player& p)
{
    const auto result = p.session.takeRoomResult();
    if (!result)
        return "(no answer)";
    return result->status == net::RoomResult::Status::Refused ? result->reason : "(moved)";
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
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(config, &error), error);
    Player ann(rooms, 1, hello("Ann"));
    Player bo(rooms, 2, hello("Bo"));
    Player cy(rooms, 3, hello("Cy"));
    std::vector<Player*> all = {&ann, &bo, &cy};
    pump(rooms, all);

    // Ann opens one and lands in it.
    net::CreateRoom annsRoom = ownRoom("Ann's room");
    annsRoom.scripts = {"examples/kill_points"};
    ann.send(ann.session.createRoom(annsRoom));
    pump(rooms, all, 3);
    CHECK(refusal(ann) == "(moved)");
    REQUIRE(rooms.roomCount() == 2);
    HostedRoom& mine = rooms.room(1);
    const std::uint32_t annsRoomId = mine.id();
    CHECK(mine.name() == "Ann's room");
    CHECK_FALSE(mine.permanent());
    CHECK(mine.owner() == 1);
    CHECK(mine.config().mode == sim::GameMode::CaptureTheFlag);
    CHECK(mine.config().scoreLimit == 2);
    CHECK(mine.config().timeLimit == doctest::Approx(120.0f));
    CHECK(mine.room().botCount() == 2);
    CHECK(rooms.roomOf(1) == &mine);
    CHECK(ann.session.state() == ClientSession::State::Playing);
    CHECK(ann.session.welcome().mapName == "twin_bases");

    // It's in the list, marked as a player room.
    bo.send(bo.session.roomListRequest(false));
    pump(rooms, all);
    REQUIRE(bo.session.roomList());
    REQUIRE(bo.session.roomList()->rooms.size() == 2);
    CHECK(bo.session.roomList()->rooms[0].permanent);
    CHECK_FALSE(bo.session.roomList()->rooms[1].permanent);
    CHECK(bo.session.roomList()->rooms[1].name == "Ann's room");

    // What the rules refuse.
    const auto tryRoom = [&](Player& p, const net::CreateRoom& r) {
        p.send(p.session.createRoom(r));
        pump(rooms, all);
        return refusal(p);
    };
    CHECK(tryRoom(ann, ownRoom("Another")) == "you already have a room open");
    CHECK(tryRoom(bo, ownRoom("Ann's room")).find("already a room named") != std::string::npos);
    CHECK(tryRoom(bo, ownRoom(" spaced")).find("room name") != std::string::npos);
    CHECK(tryRoom(bo, ownRoom("Bo's", "no_such_map")).find("isn't offered") != std::string::npos);
    CHECK(tryRoom(bo, ownRoom("Bo's", "../../secrets")).find("isn't offered") != std::string::npos);
    CHECK(tryRoom(bo, ownRoom("Bo's", "twin_bases", sim::GameMode::Lobby)) == "that mode isn't offered here");
    net::CreateRoom r = ownRoom("Bo's");
    r.bots = 5;
    CHECK(tryRoom(bo, r) == "at most 4 bots");
    r = ownRoom("Bo's");
    r.scoreLimit = 11;
    CHECK(tryRoom(bo, r) == "score limit: 0 to 10");
    r = ownRoom("Bo's");
    r.timeLimit = 601.0f;
    CHECK(tryRoom(bo, r) == "time limit: up to 10 minutes");
    r = ownRoom("Bo's");
    r.timeLimit = std::numeric_limits<float>::quiet_NaN();
    CHECK(tryRoom(bo, r).find("time limit") != std::string::npos);
    r = ownRoom("Bo's");
    r.scripts = {"examples/sudden_death"};
    CHECK(tryRoom(bo, r) == "script 'examples/sudden_death' isn't offered here");
    r = ownRoom("Bo's");
    r.teams = 9;
    CHECK(tryRoom(bo, r).find("teams") != std::string::npos);
    // An offered map that can't host the mode: Proving Ground has no flags.
    CHECK(tryRoom(bo, ownRoom("Bo's", "proving_ground")).find("flag") != std::string::npos);
    CHECK(rooms.roomCount() == 2);
    CHECK(rooms.roomOf(2) == &rooms.room(0));

    // Bo opens one in team deathmatch; then the server is at its two.
    CHECK(tryRoom(bo, ownRoom("Bo's", "gatehouse", sim::GameMode::TeamDeathmatch)) == "(moved)");
    pump(rooms, all, 2);
    REQUIRE(rooms.roomCount() == 3);
    CHECK(bo.session.state() == ClientSession::State::Playing);
    CHECK(tryRoom(cy, ownRoom("Cy's")) == "the server has as many player rooms as it allows");

    // Others can join a player room, and it stays open while anyone is in it.
    cy.send(cy.session.joinRoom(mine.id()));
    pump(rooms, all, 2);
    CHECK(rooms.roomOf(3) == &mine);
    ann.send(ann.session.leaveRoom());
    pump(rooms, all, 3 * static_cast<int>(sim::kTickRate));
    CHECK(rooms.roomCount() == 3);
    CHECK(rooms.findRoom("Ann's room"));

    // Empty (bots don't count) for closeAfter seconds, it closes. Bo's room,
    // after Ann's in the list, keeps its players through the shuffle.
    cy.send(cy.session.leaveRoom());
    pump(rooms, all, 2 * static_cast<int>(sim::kTickRate) - 5);
    CHECK(rooms.findRoom("Ann's room"));
    pump(rooms, all, 10);
    CHECK_FALSE(rooms.findRoom("Ann's room"));
    REQUIRE(rooms.roomCount() == 2);
    CHECK(rooms.roomOf(2) == rooms.findRoom("Bo's"));
    CHECK(rooms.roomOf(2)->room().playerCount() == 1);
    pump(rooms, all, 10);
    CHECK(bo.session.state() == ClientSession::State::Playing);
    // Ann may open another now; a gone room is refused by id.
    cy.send(cy.session.joinRoom(annsRoomId));
    pump(rooms, all);
    CHECK(refusal(cy) == "that room is gone");
    CHECK(tryRoom(ann, ownRoom("Ann's second")) == "(moved)");

    // Leaving the server counts as leaving the room.
    rooms.onDisconnect(2);
    pump(rooms, all, 2 * static_cast<int>(sim::kTickRate) + 2);
    CHECK_FALSE(rooms.findRoom("Bo's"));
    CHECK(rooms.findRoom("Ann's second"));
}

TEST_CASE("A server can keep players from opening rooms")
{
    std::string error;
    ServerConfig config;
    config.playerRooms.enabled = false;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(config, &error), error);
    Player ann(rooms, 1, hello("Ann"));
    pump(rooms, {&ann});
    ann.send(ann.session.createRoom(ownRoom("Ann's room")));
    pump(rooms, {&ann});
    CHECK(refusal(ann) == "this server doesn't let players open rooms");
    CHECK(rooms.roomCount() == 1);
}

namespace {

// What a room's world looks like, to compare two runs of it.
std::string fingerprint(const HostedRoom& r)
{
    const sim::World& w = r.room().world();
    std::string s = std::format("t{} p{} |", w.match().elapsed, w.projectiles().size());
    for (const sim::Tank& t : w.tanks())
        s += std::format(" {}:{:.4f},{:.4f},{:.4f} hp{:.3f} s{} k{} {}", t.id, t.position.x, t.position.y,
                         t.position.z, t.hitPoints, t.score, t.kills, t.alive ? 'a' : 'd');
    for (int team = 0; team < r.config().teams; ++team)
        s += std::format(" T{}", w.match().teamScores[static_cast<std::size_t>(team)]);
    return s;
}

} // namespace

TEST_CASE("A room plays the same alone or beside busy rooms on worker threads")
{
    std::string error;
    RoomSpec watched;
    watched.name = "Watched";
    watched.map = "twin_bases";
    watched.mode = sim::GameMode::CaptureTheFlag;
    watched.bots = 6;
    watched.botSkill = BotSkill::Hard;

    ServerConfig alone;
    alone.rooms = {watched};
    ServerConfig crowded = alone;
    for (const char* map : {"gatehouse", "proving_ground", "twin_bases"}) {
        RoomSpec busy;
        busy.name = std::string("Busy ") + map;
        busy.map = map;
        busy.mode = sim::GameMode::FreeForAll;
        busy.bots = 8;
        crowded.rooms.push_back(busy);
    }
    RoomManager solo(defs(), dataDir(), 0);
    RoomManager many(defs(), dataDir(), 3);
    REQUIRE_MESSAGE(solo.configure(alone, &error), error);
    REQUIRE_MESSAGE(many.configure(crowded, &error), error);
    CHECK(many.workerCount() == 3);
    const HostedRoom& a = *solo.findRoom("Watched");
    const HostedRoom& b = *many.findRoom("Watched");
    for (int tick = 1; tick <= 600; ++tick) {
        solo.tick();
        many.tick();
        (void)solo.takeOutgoing();
        (void)many.takeOutgoing();
        if (tick % 30 == 0) {
            CAPTURE(tick);
            REQUIRE(fingerprint(a) == fingerprint(b));
        }
    }
    // The busy rooms really did play.
    int shots = 0;
    for (std::size_t i = 0; i < many.roomCount(); ++i)
        for (const sim::Tank& t : many.room(i).room().world().tanks())
            shots += t.kills + (t.alive ? 0 : 1);
    CHECK(shots > 0);
    CHECK(b.lastTickSeconds() > 0.0);
}

namespace {

std::vector<net::ChatMessage> chatOf(Player& p)
{
    return p.session.takeChat();
}

std::vector<std::string> textsOf(Player& p)
{
    std::vector<std::string> out;
    for (const auto& line : p.session.takeChat())
        out.push_back(line.text);
    return out;
}

bool saw(const std::vector<std::string>& lines, const std::string& text)
{
    return std::find(lines.begin(), lines.end(), text) != lines.end();
}

} // namespace

TEST_CASE("Chat goes to the room, the team or one player, cleaned, filtered and limited")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(twoRooms(), &error), error);
    HostedRoom& ctf = *rooms.findRoom("Twin Bases CTF");

    Player ann(rooms, 1, hello("Ann", "Twin Bases CTF"));
    Player bo(rooms, 2, hello("Bo", "Twin Bases CTF"));
    Player cy(rooms, 3, hello("Cy", "Twin Bases CTF"));
    Player di(rooms, 4, hello("Di", "Free for all"));
    std::vector<Player*> all = {&ann, &bo, &cy, &di};
    pump(rooms, all, 2);
    REQUIRE(ann.session.state() == ClientSession::State::Playing);
    CHECK(saw(textsOf(ann), "Cy joined")); // joins are announced to the room
    CHECK(textsOf(di).empty());            // and nowhere else
    textsOf(bo);
    textsOf(cy);

    // Names are cleaned, made unique and filtered.
    Player ann2(rooms, 5, hello("  ANN\xe2\x80\x8b "));
    Player rude(rooms, 6, hello("fuckface"));
    all.push_back(&ann2);
    all.push_back(&rude);
    pump(rooms, all);
    CHECK(rooms.nameOf(5) == "ANN 2");
    CHECK(rooms.nameOf(6) == "Player 6");

    // The room: everyone in it, nobody outside it.
    ann.send(ann.session.chatSend(net::ChatChannel::Room, "  hello\x1b  room  "));
    pump(rooms, all);
    for (Player* p : {&ann, &bo, &cy}) {
        const auto lines = chatOf(*p);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].channel == net::ChatChannel::Room);
        CHECK(lines[0].from == "Ann");
        CHECK(lines[0].fromClient == 1);
        CHECK(lines[0].text == "hello room");
        CHECK_FALSE(lines[0].filtered);
    }
    CHECK(chatOf(di).empty());

    // The team: only Ann's team.
    const auto teamOf = [&](std::uint32_t id) { return ctf.room().world().findTank(ctf.room().tankOf(id))->team; };
    ann.send(ann.session.chatSend(net::ChatChannel::Team, "flag is open"));
    pump(rooms, all);
    for (Player* p : {&ann, &bo, &cy}) {
        const bool sameTeam = teamOf(p->id) == teamOf(1);
        const auto lines = chatOf(*p);
        CHECK(lines.size() == (sameTeam ? 1u : 0u));
        if (!lines.empty()) {
            CHECK(lines[0].channel == net::ChatChannel::Team);
            CHECK(lines[0].team == teamOf(1));
        }
    }
    // A room without teams says so.
    di.send(di.session.chatSend(net::ChatChannel::Team, "anyone?"));
    pump(rooms, all);
    CHECK(textsOf(di) == std::vector<std::string>{"This room has no teams: your message went nowhere"});

    // One player, by name in any case, with a copy to the sender.
    ann.send(ann.session.chatSend(net::ChatChannel::Direct, "psst", "cY"));
    pump(rooms, all);
    for (Player* p : {&ann, &cy}) {
        const auto lines = chatOf(*p);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].channel == net::ChatChannel::Direct);
        CHECK(lines[0].from == "Ann");
        CHECK(lines[0].to == "Cy");
        CHECK(lines[0].text == "psst");
    }
    CHECK(chatOf(bo).empty());
    ann.send(ann.session.chatSend(net::ChatChannel::Direct, "hi", "Di")); // in another room
    pump(rooms, all);
    CHECK(textsOf(ann) == std::vector<std::string>{"No one named 'Di' in this room"});
    CHECK(chatOf(di).empty());

    // The filter masks words and marks the line.
    bo.send(bo.session.chatSend(net::ChatChannel::Room, "what the fuck"));
    pump(rooms, all);
    const auto filtered = chatOf(cy);
    REQUIRE(filtered.size() == 1);
    CHECK(filtered[0].text == "what the ****");
    CHECK(filtered[0].filtered);
    textsOf(ann);
    textsOf(bo);

    // Five at once, then one every second and a half.
    for (int i = 0; i < 7; ++i)
        cy.send(cy.session.chatSend(net::ChatChannel::Room, "spam " + std::to_string(i)));
    pump(rooms, all);
    const auto spam = textsOf(bo);
    CHECK(spam.size() == 5);
    const auto told = textsOf(cy);
    CHECK(std::count(told.begin(), told.end(), "You're sending messages too quickly: wait a moment") == 2);
    textsOf(ann);

    // The operator: say, mute, unmute, kick.
    for (Player* p : all)
        textsOf(*p);
    CHECK(rooms.command("say  Server restarting soon ") == std::vector<std::string>{"[Server] Server restarting soon"});
    pump(rooms, all);
    for (Player* p : all) {
        const auto lines = chatOf(*p);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].channel == net::ChatChannel::System);
        CHECK(lines[0].from == "Server");
        CHECK(lines[0].text == "Server restarting soon");
    }
    CHECK(rooms.command("mute bo 2") == std::vector<std::string>{"muted Bo for 2 minutes"});
    bo.send(bo.session.chatSend(net::ChatChannel::Room, "let me talk"));
    pump(rooms, all);
    CHECK(textsOf(bo) == std::vector<std::string>{"You've been muted for 2 minutes", "You are muted for 2 more minutes"});
    CHECK(chatOf(ann).empty());
    CHECK(rooms.command("unmute #2") == std::vector<std::string>{"unmuted Bo"});
    CHECK(rooms.command("kick \"Nobody Here\"") == std::vector<std::string>{"no player 'Nobody Here' (players lists them)"});
    CHECK(rooms.command("frobnicate").front().starts_with("unknown command"));
    const auto list = rooms.command("players");
    CHECK(list.size() == 6);
    CHECK(rooms.command("kick Di too loud") == std::vector<std::string>{"kicked Di"});
    bool kicked = false;
    for (const auto& p : rooms.takeOutgoing())
        if (p.clientId == 4 && p.disconnectAfter && net::peekType(p.bytes) == net::MessageType::Reject)
            kicked = net::decodeReject(p.bytes)->reason == "kicked: too loud";
    CHECK(kicked);

    // Leaving is announced too.
    textsOf(ann);
    cy.send(cy.session.leaveRoom());
    pump(rooms, all);
    CHECK(saw(textsOf(ann), "Cy left for Lobby"));
    rooms.onDisconnect(2);
    pump(rooms, all);
    CHECK(saw(textsOf(ann), "Bo left the server"));
}

namespace {

// A server with accounts, for the tests below: its ticket checker, and
// tickets for players (account id, name) bound to their connection keys.
struct TicketedServer {
    net::PublicKey serverKey{};
    net::PublicKey signerPublic{};
    std::array<std::uint8_t, 64> signerSecret{};
    std::unique_ptr<net::TicketChecker> checker;
    static constexpr std::int64_t kNow = 1'900'000'000;

    explicit TicketedServer(RoomManager& rooms)
    {
        net::cryptoInit();
        randombytes_buf(serverKey.data(), serverKey.size());
        crypto_sign_keypair(signerPublic.data(), signerSecret.data());
        checker = std::make_unique<net::TicketChecker>(serverKey);
        checker->setKeys({{1, signerPublic}});
        rooms.requireTickets(checker.get(), [] { return kNow; });
    }

    // A Hello with a ticket, and the connection key it is for.
    std::pair<net::Hello, net::PublicKey> hello(std::int64_t account, const std::string& name, const std::string& room)
    {
        net::PublicKey connection{};
        randombytes_buf(connection.data(), connection.size());
        net::Ticket t;
        t.keyId = 1;
        randombytes_buf(t.id.data(), t.id.size());
        t.accountId = account;
        t.serverKey = serverKey;
        t.clientKey = connection;
        t.expires = kNow + 60;
        t.name = name;
        net::Hello h = ::hello(name, room);
        h.ticket = net::signTicket(t, signerSecret);
        return {h, connection};
    }
};

std::unique_ptr<Player> ticketed(RoomManager& rooms, TicketedServer& server, std::uint32_t id, std::int64_t account,
                                 const std::string& name, const std::string& room)
{
    auto [h, key] = server.hello(account, name, room);
    return std::make_unique<Player>(rooms, id, h, key);
}

std::vector<net::ChatMessage> directOf(Player& p)
{
    std::vector<net::ChatMessage> out;
    for (auto& line : p.session.takeChat())
        if (line.channel != net::ChatChannel::System)
            out.push_back(std::move(line));
    return out;
}

bool systemSaid(Player& p, const std::string& part)
{
    for (const auto& line : p.session.takeChat())
        if (line.channel == net::ChatChannel::System && line.text.find(part) != std::string::npos)
            return true;
    return false;
}

} // namespace

TEST_CASE("Seasonal DMs: players reach those who messaged them this season, in any room")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(twoRooms(), &error), error);
    TicketedServer server(rooms);
    rooms.setSeason("2026-Q4");
    auto ann = ticketed(rooms, server, 1, 101, "Ann", "Twin Bases CTF");
    auto bo = ticketed(rooms, server, 2, 102, "Bo", "Twin Bases CTF");
    auto di = ticketed(rooms, server, 3, 103, "Di", "Free for all");
    std::vector<Player*> all = {ann.get(), bo.get(), di.get()};
    pump(rooms, all, 2);
    REQUIRE(di->session.state() == ClientSession::State::Playing);
    for (Player* p : all)
        p->session.takeChat();
    (void)rooms.takeDmContactsChanged();

    // Di is in another room and has never messaged Ann: Ann can't reach her.
    ann->send(ann->session.chatSend(net::ChatChannel::Direct, "hi Di", "Di"));
    pump(rooms, all);
    CHECK(systemSaid(*ann, "messaged you this season"));
    CHECK(directOf(*di).empty());

    // Ann DMs Bo in her room: Bo may now reach Ann from anywhere.
    ann->send(ann->session.chatSend(net::ChatChannel::Direct, "hello Bo", "Bo"));
    pump(rooms, all);
    CHECK(directOf(*bo).size() == 1);
    CHECK(rooms.takeDmContactsChanged());
    CHECK(rooms.dmContacts().mayMessage(102, 101));
    CHECK_FALSE(rooms.dmContacts().mayMessage(101, 102)); // Bo hasn't messaged Ann yet

    // Bo moves to the other room and still reaches Ann.
    rooms.onDisconnect(2);
    auto bo2 = ticketed(rooms, server, 4, 102, "Bo", "Free for all");
    all = {ann.get(), bo2.get(), di.get()};
    pump(rooms, all, 2);
    bo2->session.takeChat();
    ann->session.takeChat();
    bo2->send(bo2->session.chatSend(net::ChatChannel::Direct, "still here", "ann"));
    pump(rooms, all);
    const auto toAnn = directOf(*ann);
    REQUIRE(toAnn.size() == 1);
    CHECK(toAnn[0].text == "still here");
    CHECK(toAnn[0].from == "Bo");
    CHECK(directOf(*bo2).size() == 1); // senders see their own DMs
    // And now Ann may answer Bo across rooms too.
    ann->send(ann->session.chatSend(net::ChatChannel::Direct, "good", "Bo"));
    pump(rooms, all);
    CHECK(directOf(*bo2).size() == 1);
    CHECK(directOf(*ann).size() == 1);

    // A new season: the lists start over (but the first season heard keeps them).
    rooms.setSeason("2027-Q1");
    CHECK(rooms.takeDmContactsChanged());
    CHECK(rooms.dmContacts().heardFrom.empty());
    bo2->send(bo2->session.chatSend(net::ChatChannel::Direct, "new season", "Ann"));
    pump(rooms, all);
    CHECK(directOf(*ann).empty());
    CHECK(systemSaid(*bo2, "messaged you this season"));
}

TEST_CASE("Account blocks: the server keeps a blocked player's chat and DMs away")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(twoRooms(), &error), error);
    TicketedServer server(rooms);
    auto ann = ticketed(rooms, server, 1, 101, "Ann", "Free for all");
    auto bo = ticketed(rooms, server, 2, 102, "Bo", "Free for all");
    auto cy = ticketed(rooms, server, 3, 103, "Cy", "Free for all");
    std::vector<Player*> all = {ann.get(), bo.get(), cy.get()};
    pump(rooms, all, 2);
    for (Player* p : all)
        p->session.takeChat();

    // Ann blocks Bo's account.
    ann->send(net::encode(net::BlockList{{102}}));
    bo->send(bo->session.chatSend(net::ChatChannel::Room, "hello all"));
    pump(rooms, all);
    CHECK(directOf(*ann).empty());
    CHECK(directOf(*cy).size() == 1);
    CHECK(directOf(*bo).size() == 1); // Bo sees his own line, as ever

    // Bo's DM to Ann looks sent to Bo, but never arrives.
    bo->send(bo->session.chatSend(net::ChatChannel::Direct, "psst", "Ann"));
    pump(rooms, all);
    CHECK(directOf(*ann).empty());
    const auto echo = directOf(*bo);
    REQUIRE(echo.size() == 1);
    CHECK(echo[0].to == "Ann");
    CHECK_FALSE(rooms.dmContacts().mayMessage(102, 101)); // and earns no contact

    // Ann can't DM Bo while she blocks him, and is told why.
    ann->send(ann->session.chatSend(net::ChatChannel::Direct, "go away", "Bo"));
    pump(rooms, all);
    CHECK(systemSaid(*ann, "You've blocked Bo"));
    CHECK(directOf(*bo).empty());

    // Each list replaces the last: unblocked, Bo is heard again.
    ann->send(net::encode(net::BlockList{}));
    bo->send(bo->session.chatSend(net::ChatChannel::Room, "back"));
    pump(rooms, all);
    CHECK(directOf(*ann).size() == 1);
}

TEST_CASE("Block lists round-trip, capped")
{
    net::BlockList list{{1, 2, -3, std::numeric_limits<std::int64_t>::max()}};
    const auto bytes = net::encode(list);
    const auto back = net::decodeBlockList(bytes);
    REQUIRE(back);
    CHECK(*back == list);
    CHECK_FALSE(net::decodeBlockList(std::span(bytes).first(bytes.size() - 1)));
    auto longer = bytes;
    longer.push_back(0);
    CHECK_FALSE(net::decodeBlockList(longer));

    net::BlockList many;
    many.accounts.resize(net::kMaxBlockList + 50, 7);
    const auto capped = net::decodeBlockList(net::encode(many));
    REQUIRE(capped);
    CHECK(capped->accounts.size() == net::kMaxBlockList);
    auto tooMany = net::encode(net::BlockList{});
    tooMany[1] = 0xFF; // a count past the cap
    tooMany[2] = 0xFF;
    CHECK_FALSE(net::decodeBlockList(tooMany));
}

TEST_CASE("The seasonal DM list: seasons, and its file")
{
    DmContacts c;
    CHECK(c.record(1, 2));
    CHECK_FALSE(c.record(1, 2));
    CHECK(c.mayMessage(2, 1));
    CHECK_FALSE(c.mayMessage(1, 2));
    CHECK(c.setSeason("2026-Q4")); // the first season heard keeps what's there
    CHECK(c.mayMessage(2, 1));
    CHECK_FALSE(c.setSeason("2026-Q4"));
    CHECK_FALSE(c.setSeason(""));
    c.record(3, 2);
    c.record(5, 4);

    const auto file = std::filesystem::temp_directory_path() / "tg_dm_contacts.json";
    std::filesystem::remove(file);
    std::string error;
    const auto missing = loadDmContacts(file, &error);
    REQUIRE(missing);
    CHECK(missing->heardFrom.empty());
    REQUIRE_MESSAGE(saveDmContacts(file, c, &error), error);
    const auto back = loadDmContacts(file, &error);
    REQUIRE_MESSAGE(back, error);
    CHECK(*back == c);

    CHECK(c.setSeason("2027-Q1"));
    CHECK(c.heardFrom.empty());
    CHECK(c.season == "2027-Q1");

    std::ofstream(file) << "{ not json";
    CHECK_FALSE(loadDmContacts(file, &error));
    std::ofstream(file) << R"({"season": "x", "heard_from": {"7": ["not a number"]}})";
    CHECK_FALSE(loadDmContacts(file, &error));
    std::filesystem::remove(file);
}

TEST_CASE("Finished matches are reported with each signed-in player's part, and rank tiers reach the tanks")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    ServerConfig config;
    RoomSpec quick;
    quick.name = "Quick";
    quick.mode = sim::GameMode::FreeForAll;
    quick.timeLimit = 31.0f; // the service takes matches of 30 s or more
    quick.scoreLimit = 0;
    quick.bots = 1;
    config.rooms = {quick};
    REQUIRE_MESSAGE(rooms.configure(config, &error), error);
    TicketedServer server(rooms);
    auto ann = ticketed(rooms, server, 1, 101, "Ann", "Quick");
    auto bo = ticketed(rooms, server, 2, 102, "Bo", "Quick");
    std::vector<Player*> all = {ann.get(), bo.get()};
    pump(rooms, all, 2);
    REQUIRE(bo->session.state() == ClientSession::State::Playing);
    const auto accounts = rooms.accounts();
    CHECK(std::set<std::int64_t>(accounts.begin(), accounts.end()) == std::set<std::int64_t>{101, 102});

    // Rank tiers from the account service show on the players' tanks, and
    // reach the clients.
    rooms.setRankTiers({{102, 3}});
    pump(rooms, all, 12);
    const HostedRoom& room = *rooms.findRoom("Quick");
    const auto tierOf = [&](std::uint32_t clientId) {
        return room.room().world().findTank(room.room().tankOf(clientId))->rankTier;
    };
    CHECK(tierOf(1) == 0);
    CHECK(tierOf(2) == 3);
    const auto view = bo->session.view(1.0f);
    const auto mine = std::find_if(view.tanks.begin(), view.tanks.end(),
                                   [&](const sim::Tank& t) { return t.id == bo->session.localTankId(); });
    REQUIRE(mine != view.tanks.end());
    CHECK(mine->rankTier == 3);
    rooms.setRankTiers({{101, 4}}); // each set replaces the last
    pump(rooms, all);
    CHECK(tierOf(1) == 4);
    CHECK(tierOf(2) == 0);

    // Bo drops out for five seconds and comes back on a new connection.
    pump(rooms, all, 600);
    rooms.onDisconnect(2);
    all = {ann.get()};
    pump(rooms, all, 300);
    auto bo2 = ticketed(rooms, server, 3, 102, "Bo", "Quick");
    all = {ann.get(), bo2.get()};
    pump(rooms, all, 2);
    REQUIRE(bo2->session.state() == ClientSession::State::Playing);
    CHECK(rooms.takeResults().empty());

    // The match runs out.
    std::vector<MatchResult> results;
    for (int i = 0; i < 2000 && results.empty(); ++i) {
        pump(rooms, all);
        results = rooms.takeResults();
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
    rooms.onDisconnect(3);
    all = {ann.get()};
    for (int i = 0; i < 2700; ++i)
        pump(rooms, all);
    CHECK(rooms.takeResults().empty());

    // As the account service reads it.
    const std::array<std::uint8_t, 16> reportId{1, 2, 3};
    const auto json = nlohmann::json::parse(matchReportJson(r, reportId, 1'900'000'000));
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
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(twoRooms(), &error), error);
    TicketedServer server(rooms);
    constexpr std::int64_t kNow = TicketedServer::kNow;
    auto ann = ticketed(rooms, server, 1, 101, "Ann", "Free for all");
    auto bo = ticketed(rooms, server, 2, 102, "Bo", "Free for all");
    auto cy = ticketed(rooms, server, 3, 103, "Cy", "Lobby");
    std::vector<Player*> all = {ann.get(), bo.get(), cy.get()};
    pump(rooms, all, 2);
    for (Player* p : all)
        p->session.takeChat();

    // Bo says things; Ann reports him (by name, any case). Only Bo's lines
    // go with it, as said (before the filter), and only Ann's account and his.
    bo->send(bo->session.chatSend(net::ChatChannel::Room, "first"));
    ann->send(ann->session.chatSend(net::ChatChannel::Room, "stop it"));
    bo->send(bo->session.chatSend(net::ChatChannel::Direct, "no", "Ann"));
    pump(rooms, all);
    ann->send(net::encode(net::ReportPlayer{"bo", net::ReportCategory::Chat, "  rude \x07 all game "}));
    pump(rooms, all);
    CHECK(systemSaid(*ann, "your report about Bo went to the moderators"));
    auto reports = rooms.takeReports();
    REQUIRE(reports.size() == 1);
    CHECK(reports[0].reporter == 101);
    CHECK(reports[0].reported == 102);
    CHECK(reports[0].category == net::ReportCategory::Chat);
    CHECK(reports[0].details == "rude all game");
    REQUIRE(reports[0].chat.size() == 2);
    CHECK(reports[0].chat[0].text == "first");
    CHECK(reports[0].chat[0].channel == "room");
    CHECK(reports[0].chat[1].channel == "dm");
    CHECK(reports[0].chat[1].fromAccount == 102);
    CHECK(reports[0].chat[1].at == kNow);
    const auto json = nlohmann::json::parse(playerReportJson(reports[0]));
    CHECK(json["category"] == "chat");
    CHECK(json["chat"].size() == 2);
    CHECK(json["chat"][0]["from"] == 102);

    // Not straight after the last one; not oneself; not someone absent.
    ann->send(net::encode(net::ReportPlayer{"Cy", net::ReportCategory::Other, ""}));
    pump(rooms, all);
    CHECK(systemSaid(*ann, "wait a moment"));
    pump(rooms, all, static_cast<int>(15 * sim::kTickRate));
    for (Player* p : all)
        p->session.takeChat();
    ann->send(net::encode(net::ReportPlayer{"Ann", net::ReportCategory::Other, ""}));
    pump(rooms, all);
    CHECK(systemSaid(*ann, "That's you"));
    ann->send(net::encode(net::ReportPlayer{"Dee", net::ReportCategory::Other, ""}));
    pump(rooms, all);
    CHECK(systemSaid(*ann, "No one named 'Dee'"));
    // Cy, in another room, can be reported (with no chat of his seen).
    ann->send(net::encode(net::ReportPlayer{"Cy", net::ReportCategory::Cheating, ""}));
    pump(rooms, all);
    reports = rooms.takeReports();
    REQUIRE(reports.size() == 1);
    CHECK(reports[0].chat.empty());

    // Muted by the moderators: Ann's chat goes nowhere, and she is told why.
    SanctionMap sanctions;
    sanctions[101].mute = Sanction{"Spam", kNow + 3600};
    rooms.setSanctions(sanctions);
    for (Player* p : all)
        p->session.takeChat();
    ann->send(ann->session.chatSend(net::ChatChannel::Room, "hello?"));
    pump(rooms, all);
    CHECK(systemSaid(*ann, "You are muted for 1 more hour: Spam"));
    CHECK(directOf(*bo).empty());
    // Lifted (the next heartbeat no longer names it): heard again.
    rooms.setSanctions({});
    ann->send(ann->session.chatSend(net::ChatChannel::Room, "hello"));
    pump(rooms, all);
    CHECK(directOf(*bo).size() == 1);
    // A mute that has run out doesn't count.
    sanctions[101].mute = Sanction{"Spam", kNow - 1};
    rooms.setSanctions(sanctions);
    ann->send(ann->session.chatSend(net::ChatChannel::Room, "again"));
    pump(rooms, all);
    CHECK(directOf(*bo).size() == 1);

    // Banned: Bo is dropped, told why; he can't come back while it lasts.
    sanctions.clear();
    sanctions[102].ban = Sanction{"Cheating", 0};
    rooms.setSanctions(sanctions);
    bool dropped = false;
    for (const auto& p : rooms.takeOutgoing())
        if (p.clientId == 2 && p.disconnectAfter && net::peekType(p.bytes) == net::MessageType::Reject)
            dropped = net::decodeReject(p.bytes)->reason == "You are banned until it is lifted: Cheating";
    CHECK(dropped);
    const auto accounts = rooms.accounts();
    CHECK(std::find(accounts.begin(), accounts.end(), 102) == accounts.end());
    rooms.onDisconnect(2);
    auto again = ticketed(rooms, server, 4, 102, "Bo", "Free for all");
    pump(rooms, {again.get()});
    CHECK(again->session.state() == ClientSession::State::Rejected);
    CHECK(again->session.rejectReason() == "You are banned until it is lifted: Cheating");
}

TEST_CASE("Moderation: reports round-trip, sanctions parse, and how long they last reads well")
{
    const net::ReportPlayer report{"Some One", net::ReportCategory::Griefing, "blocked the spawn"};
    const auto bytes = net::encode(report);
    CHECK(net::decodeReportPlayer(bytes) == report);
    CHECK_FALSE(net::decodeReportPlayer(std::span(bytes).first(bytes.size() - 1)));
    auto bad = bytes;
    const auto other = net::encode(net::ReportPlayer{report.name, net::ReportCategory::Cheating, report.details});
    const auto at = std::mismatch(bad.begin(), bad.end(), other.begin()).first;
    REQUIRE(at != bad.end());
    *at = 9; // no such category
    CHECK_FALSE(net::decodeReportPlayer(bad));
    CHECK(net::parseReportCategory("cheating") == net::ReportCategory::Cheating);
    CHECK_FALSE(net::parseReportCategory("rudeness"));

    const auto parsed = parseSanctions(
        R"({"7":{"ban":{"reason":"Cheating","until":0}},"8":{"mute":{"reason":"Spam","until":1900000600}},)"
        R"("x":{"ban":{}},"9":"no","10":{}})");
    REQUIRE(parsed.size() == 2);
    CHECK(parsed.at(7).ban == Sanction{"Cheating", 0});
    CHECK_FALSE(parsed.at(7).mute);
    CHECK(parsed.at(8).mute == Sanction{"Spam", 1900000600});
    CHECK(parseSanctions("not json").empty());

    constexpr std::int64_t now = 1'900'000'000;
    CHECK(describeUntil({"", 0}, now) == "until it is lifted");
    CHECK(describeUntil({"", now + 30}, now) == "for 1 more minute");
    CHECK(describeUntil({"", now + 3 * 3600}, now) == "for 3 more hours");
    CHECK(describeUntil({"", now + 7 * 86400}, now) == "for 7 more days");
}

#include "edit/MapDocument.h"
#include "edit/MapEdits.h"

TEST_CASE("A map made in the editor plays through a local server, and reloads when saved")
{
    // A map as the editor makes one: a new map, a spawn point and a box.
    const auto dir = std::filesystem::temp_directory_path() / "tankgame_playtest" / "maps";
    std::filesystem::create_directories(dir);
    const auto file = dir / "editor_made.json";
    edit::MapDocument doc = edit::MapDocument::blank();
    std::string error;
    const auto spawn = edit::newEntity(doc, "spawn", {10.0f, 0.0f, 0.0f});
    const auto box = edit::newEntity(doc, "box", {0.0f, 0.0f, 20.0f});
    REQUIRE(spawn);
    REQUIRE(box);
    REQUIRE(doc.apply("place", edit::addEntities({*spawn, *box})));
    REQUIRE_MESSAGE(doc.save(file, &error), error);

    // The editor's play-test server: one room on that file, watched.
    ServerConfig config;
    RoomSpec spec;
    spec.name = "Play-test";
    spec.map = file.string();
    spec.mode = sim::GameMode::FreeForAll;
    spec.bots = 1;
    config.rooms = {spec};
    config.landing = "Play-test";
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(config, &error), error);
    rooms.setWatchMaps(true);
    HostedRoom* room = rooms.findRoom("Play-test");
    REQUIRE(room);
    const std::size_t solidsBefore = room->room().world().solids().size();

    const sim::Loadout sniper = defs().presets.at("sniper").loadout;
    Player ann(rooms, 1, hello("Ann"));
    pump(rooms, {&ann}, 3);
    REQUIRE(ann.session.state() == ClientSession::State::Playing);
    CHECK(rooms.roomOf(1)->name() == "Play-test");
    ann.send(ann.session.loadoutRequest(sniper));
    pump(rooms, {&ann}, 30);
    CHECK(ann.session.stats().snapshotsReceived > 0);

    // Saved again with another box: the room is built again and Ann is moved
    // into it, build kept; the bot comes back too.
    const auto second = edit::newEntity(doc, "box", {-20.0f, 0.0f, 0.0f});
    REQUIRE(second);
    REQUIRE(doc.apply("place", edit::addEntities({*second})));
    REQUIRE_MESSAGE(doc.save(file, &error), error);
    std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(5));
    pump(rooms, {&ann}, static_cast<int>(sim::kTickRate * 2));
    CHECK(ann.session.roomChanges() == 1);
    REQUIRE(ann.session.state() == ClientSession::State::Playing);
    room = rooms.findRoom("Play-test");
    REQUIRE(room);
    CHECK(rooms.roomOf(1) == room);
    CHECK(room->room().world().solids().size() == solidsBefore + 1);
    CHECK(ann.session.world()->map().entities.size() == 3);
    REQUIRE(room->room().world().findTank(ann.session.localTankId()));
    CHECK(room->room().world().findTank(ann.session.localTankId())->loadout == sniper);
    CHECK(room->room().world().tanks().size() == 2); // Ann and the bot

    // A save that doesn't load leaves the room playing as it was.
    std::ofstream(file) << "{ not json";
    std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(10));
    pump(rooms, {&ann}, static_cast<int>(sim::kTickRate * 2));
    CHECK(ann.session.roomChanges() == 1);
    CHECK(ann.session.state() == ClientSession::State::Playing);
    CHECK(rooms.findRoom("Play-test") == room);

    // The console command reloads it too, once it loads again.
    REQUIRE_MESSAGE(doc.save(file, &error), error);
    CHECK(rooms.command("reload").front() == "reloaded 'Play-test'");
    pump(rooms, {&ann}, 3);
    CHECK(ann.session.roomChanges() == 2);
    CHECK(ann.session.state() == ClientSession::State::Playing);
    CHECK(rooms.command("reload Nowhere").front() == "no room called 'Nowhere'");
    std::filesystem::remove_all(dir.parent_path());
}

TEST_CASE("Room names from players: valid text, nothing hidden, filtered, and no look-alikes by case")
{
    CHECK(isValidRoomName("Ann's room"));
    CHECK(isValidRoomName("\xc3\x89t\xc3\xa9")); // Été
    for (const char* bad : {"\xff\xfe", "half \xc3", "a\xe2\x80\xae" "b", "a\xe2\x80\x8b" "b", "tab\there", "two  spaces", " x", "x "}) {
        CAPTURE(bad);
        CHECK_FALSE(isValidRoomName(bad));
    }
    std::string error;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(ServerConfig{}, &error), error);
    rooms.chatFilter().addWord("zorkle");
    Player ann(rooms, 1, hello("Ann"));
    pump(rooms, {&ann});
    const auto tryName = [&](const std::string& name) {
        ann.send(ann.session.createRoom(ownRoom(name)));
        pump(rooms, {&ann});
        return refusal(ann);
    };
    CHECK(tryName("\xff\xfe").find("room name") != std::string::npos);
    CHECK(tryName("Zorkle club") == "that room name isn't allowed here");
    CHECK(tryName("LOBBY").find("already a room named") != std::string::npos);
    CHECK(rooms.roomCount() == 1);

    // Whatever gets into a report, writing it never throws.
    MatchResult result;
    result.room = "\xff\xfe";
    result.players.resize(2);
    std::string json;
    CHECK_NOTHROW(json = matchReportJson(result, {}, 0));
    CHECK(nlohmann::json::accept(json));
}

TEST_CASE("A client that floods is dropped at once, and the others play on")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(ServerConfig{}, &error), error);
    Player ann(rooms, 1, hello("Ann"));
    Player bo(rooms, 2, hello("Bo"));
    pump(rooms, {&ann, &bo}, 3);
    REQUIRE(rooms.roomOf(2) != nullptr);

    // A player's real traffic never comes near: inputs every tick, for half a minute.
    for (int i = 0; i < 1800; ++i) {
        bo.send(bo.session.tick({}));
        pump(rooms, {&ann, &bo});
    }
    CHECK(rooms.roomOf(2) != nullptr);
    // Nor does catching up after a stall of several seconds.
    for (int i = 0; i < 400; ++i)
        bo.send(bo.session.tick({}));
    pump(rooms, {&ann, &bo});
    CHECK(rooms.roomOf(2) != nullptr);

    int sent = 0;
    const auto junk = net::encode(net::Ready{});
    for (; sent < 100000 && rooms.roomOf(1); ++sent)
        ann.send(junk);
    CHECK(sent < 2000);
    CHECK(rooms.room(0).room().playerCount() == 1); // its tank went with it
    bool told = false;
    for (const auto& p : rooms.takeOutgoing())
        told = told || (p.clientId == 1 && p.disconnectAfter && net::peekType(p.bytes) == net::MessageType::Reject);
    CHECK(told);
    ann.send(net::encode(hello("Ann"))); // not heard any more
    CHECK(rooms.roomOf(1) == nullptr);
    CHECK(rooms.takeOutgoing().empty());
    pump(rooms, {&bo}, 5);
    CHECK(bo.session.state() == ClientSession::State::Playing);
    CHECK(rooms.playerCount() == 1);
}

TEST_CASE("Requests that cost the server something are limited per client")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(twoRooms(), &error), error);
    TicketedServer server(rooms);
    auto ann = ticketed(rooms, server, 1, 101, "Ann", "Lobby");
    auto bo = ticketed(rooms, server, 2, 102, "Bo", "Lobby");
    std::vector<Player*> all = {ann.get(), bo.get()};
    pump(rooms, all, 2);
    const auto answers = [&](std::uint32_t id, net::MessageType type) {
        int n = 0;
        for (const auto& p : rooms.takeOutgoing())
            n += p.clientId == id && net::peekType(p.bytes) == type;
        return n;
    };

    for (int i = 0; i < 200; ++i)
        ann->send(net::encode(net::RoomListRequest{false}));
    CHECK(answers(1, net::MessageType::RoomList) <= 10);

    // Moving back and forth: a couple of dozen, then refused until time passes.
    const std::uint32_t ffa = rooms.findRoom("Free for all")->id();
    for (int i = 0; i < 100; ++i) {
        ann->send(net::encode(net::JoinRoom{ffa}));
        ann->send(net::encode(net::LeaveRoom{}));
    }
    CHECK(answers(1, net::MessageType::Welcome) <= 20);
    pump(rooms, all, 120);
    REQUIRE(rooms.roomOf(1));

    // Block lists: however many come at once, the last one counts.
    for (int i = 0; i < 50; ++i)
        ann->send(net::encode(net::BlockList{}));
    ann->send(net::encode(net::BlockList{{102}}));
    pump(rooms, all, 130);
    directOf(*ann);
    REQUIRE(rooms.roomOf(1) == rooms.roomOf(2));
    bo->send(bo->session.chatSend(net::ChatChannel::Room, "hello"));
    pump(rooms, all);
    CHECK(directOf(*ann).empty());
}

TEST_CASE("Connections that never say Hello are dropped, and one refused isn't heard again")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(ServerConfig{}, &error), error);
    const auto rejects = [&](std::uint32_t id) {
        int n = 0;
        for (const auto& p : rooms.takeOutgoing())
            n += p.clientId == id && p.disconnectAfter;
        return n;
    };
    rooms.onConnect(1);
    for (int i = 0; i < 5 * 60; ++i)
        rooms.tick();
    rooms.onPacket(1, net::encode(net::Ready{})); // not a Hello: buys no time
    CHECK(rejects(1) == 0);
    for (int i = 0; i < 6 * 60; ++i)
        rooms.tick();
    CHECK(rejects(1) == 1);

    // Refused by the manager (no such room) or by the room (a bad loadout).
    rooms.onConnect(2);
    rooms.onPacket(2, net::encode(hello("Bo", "Now\xffhere")));
    for (int i = 0; i < 20; ++i)
        rooms.onPacket(2, net::encode(hello("Bo")));
    CHECK(rejects(2) == 1);
    CHECK(rooms.roomOf(2) == nullptr);
    rooms.onConnect(3);
    net::Hello bad = hello("Cy");
    bad.loadout.main = "nope";
    rooms.onPacket(3, net::encode(bad));
    CHECK(rejects(3) == 1);
    CHECK(rooms.roomOf(3) == nullptr);
    rooms.onPacket(3, net::encode(hello("Cy")));
    CHECK(rejects(3) == 0);
    CHECK(rooms.playerCount() == 0);
}

TEST_CASE("A player's room stays theirs when they connect again")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    SUBCASE("by account")
    {
        REQUIRE_MESSAGE(rooms.configure(ServerConfig{}, &error), error);
        TicketedServer server(rooms);
        auto ann = ticketed(rooms, server, 1, 101, "Ann", "");
        pump(rooms, {ann.get()}, 2);
        ann->send(ann->session.createRoom(ownRoom("Ann's room")));
        pump(rooms, {ann.get()}, 2);
        REQUIRE(rooms.roomCount() == 2);
        rooms.onDisconnect(1);
        auto again = ticketed(rooms, server, 2, 101, "Ann", "");
        pump(rooms, {again.get()}, 2);
        again->send(again->session.createRoom(ownRoom("Another")));
        pump(rooms, {again.get()}, 2);
        CHECK(refusal(*again) == "you already have a room open");
        CHECK(rooms.roomCount() == 2);
    }
    SUBCASE("by address, without accounts")
    {
        REQUIRE_MESSAGE(rooms.configure(ServerConfig{}, &error), error);
        constexpr std::uint32_t kHome = 0x0100007f;
        const auto open = [&](std::uint32_t id, std::uint32_t address, const std::string& name) {
            rooms.onConnect(id, {}, address);
            rooms.onPacket(id, net::encode(hello("P" + std::to_string(id))));
            rooms.onPacket(id, net::encode(net::Ready{}));
            const std::size_t before = rooms.roomCount();
            rooms.onPacket(id, net::encode(ownRoom(name)));
            rooms.finishBuilds();
            return rooms.roomCount() > before;
        };
        CHECK(open(1, kHome, "One"));
        CHECK(open(2, kHome, "Two")); // someone else in the same house
        rooms.onDisconnect(1);
        CHECK_FALSE(open(3, kHome, "Three")); // left one behind
        CHECK(open(4, 0x0200007f, "Four"));
    }
}

TEST_CASE("Kicked players are out of their room at once")
{
    std::string error;
    RoomManager rooms(defs(), dataDir());
    REQUIRE_MESSAGE(rooms.configure(ServerConfig{}, &error), error);
    Player ann(rooms, 1, hello("Ann"));
    Player bo(rooms, 2, hello("Bo"));
    pump(rooms, {&ann, &bo}, 2);
    REQUIRE(rooms.room(0).room().world().tanks().size() == 2);
    rooms.command("kick Bo");
    CHECK(rooms.roomOf(2) == nullptr);
    CHECK(rooms.room(0).room().world().tanks().size() == 1);
    bo.send(bo.session.tick({}));
    pump(rooms, {&ann, &bo});
    CHECK(bo.session.state() == ClientSession::State::Rejected);
    rooms.onDisconnect(2); // when the connection ends
    CHECK(rooms.playerCount() == 1);
}
