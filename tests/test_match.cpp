// Game modes: free-for-all, team deathmatch and capture the flag; match end
// and restart; match state on the wire; bots playing capture the flag.

#include "core/Json.h"
#include "core/Paths.h"
#include "game/Protocol.h"
#include "game/ServerRoom.h"
#include "game/Snapshot.h"
#include "net/Messages.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/SimConfig.h"
#include "sim/World.h"
#include "sim/MapBinary.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>

#include <algorithm>

using namespace tg;
using namespace tg::sim;

namespace {

// The stock capture the flag script's defaults (data/scripts/modes/ctf.json).
constexpr int kReturnScore = 1;
constexpr int kCaptureScore = 5;
constexpr float kFlagReturnTime = 30.0f;

constexpr float kDt = 1.0f / 60.0f;

const Defs& defs()
{
    static const Defs d = [] {
        const auto dir = findDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto loaded = loadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

// 200x200 open arena: team 0 spawns at z = -60 with its flag at z = -80,
// team 1 spawns at z = +60 with its flag at z = +80.
Map flagArena()
{
    const Json entities = Json::array({
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, -60}}, {"yaw", 0}}}, {"spawn", {{"team", 0}}}},
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, 60}}, {"yaw", 180}}}, {"spawn", {{"team", 1}}}},
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, -80}}}}, {"flag", {{"team", 0}}}},
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, 80}}}}, {"flag", {{"team", 1}}}},
    });
    std::string error;
    auto map = parseMap({{"format", 1}, {"name", "flag arena"}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

WorldRules rules(GameMode mode, int teams, int scoreLimit = 0, float timeLimit = 0.0f, bool friendlyFire = false)
{
    WorldRules r;
    r.mode = mode;
    r.teams = teams;
    r.scoreLimit = scoreLimit;
    r.timeLimit = timeLimit;
    r.friendlyFire = friendlyFire;
    return r;
}

// Steps the world, keeping every event.
struct Runner {
    World& world;
    std::vector<SimEvent> events;

    void step(int ticks = 1)
    {
        for (int i = 0; i < ticks; ++i) {
            world.step(kDt);
            events.insert(events.end(), world.events().begin(), world.events().end());
        }
    }
    [[nodiscard]] int count(SimEvent::Type type) const
    {
        return static_cast<int>(std::count_if(events.begin(), events.end(), [&](const SimEvent& e) { return e.type == type; }));
    }
    [[nodiscard]] const SimEvent* last(SimEvent::Type type) const
    {
        for (auto it = events.rbegin(); it != events.rend(); ++it)
            if (it->type == type)
                return &*it;
        return nullptr;
    }

    // Puts the victim 12 m in front of the shooter and fires until it dies.
    bool kill(std::uint32_t shooter, std::uint32_t victim)
    {
        const glm::vec3 at = world.findTank(shooter)->position;
        world.setTankState(shooter, at, 0.0f);
        world.setTankState(victim, at + glm::vec3(0.0f, 0.0f, 12.0f), 0.0f);
        for (int i = 0; i < 1200; ++i) {
            TankInput fire;
            fire.fire = true;
            world.setInput(shooter, fire);
            world.setInput(victim, {});
            step();
            if (!world.findTank(victim)->alive)
                break;
        }
        world.setInput(shooter, {});
        return !world.findTank(victim)->alive;
    }

    void waitForRespawn(std::uint32_t tank)
    {
        for (int i = 0; i < 60 * 15 && !world.findTank(tank)->alive; ++i)
            step();
        REQUIRE(world.findTank(tank)->alive);
    }
};

} // namespace

TEST_CASE("Rules are made consistent: free-for-all has one team")
{
    const Map map = flagArena();
    CHECK(World(defs(), map, rules(GameMode::FreeForAll, 3)).rules().teams == 1);
    CHECK(World(defs(), map, rules(GameMode::TeamDeathmatch, 1)).rules().mode == GameMode::FreeForAll);
    CHECK(World(defs(), map, rules(GameMode::TeamDeathmatch, 9)).rules().teams == kMaxTeams);
    // Flags exist only in capture the flag.
    CHECK(World(defs(), map, rules(GameMode::TeamDeathmatch, 2)).flags().empty());
    CHECK(World(defs(), map, rules(GameMode::CaptureTheFlag, 2)).flags().size() == 2);

    CHECK(parseMode("ctf") == GameMode::CaptureTheFlag);
    CHECK_FALSE(parseMode("koth"));
    CHECK(std::string(teamName(1)) == "Blue");
    CHECK(defs().match.defaultsFor(GameMode::CaptureTheFlag).scoreLimit > 0);

    CHECK(game::checkMapForMode(map, GameMode::CaptureTheFlag, 2).empty());
    CHECK_FALSE(game::checkMapForMode(map, GameMode::CaptureTheFlag, 3).empty()); // no green flag
    CHECK(game::checkMapForMode(map, GameMode::TeamDeathmatch, 4).empty());

    std::string error;
    CHECK_FALSE(parseMap({{"format", 1},
                          {"entities", Json::array({{{"id", Guid::generate()}, {"flag", {{"team", 7}}}}})}},
                         &error));
    CHECK(error.find("flag team") != std::string::npos);
}

TEST_CASE("Free-for-all: kills score, the score limit ends the match, then a new one starts")
{
    World world(defs(), flagArena(), rules(GameMode::FreeForAll, 1, 2));
    Runner run{world, {}};
    const std::uint32_t hunter = world.addTank("medium", "blaster");
    const std::uint32_t a = world.addTank("light", "blaster");
    const std::uint32_t b = world.addTank("light", "blaster");
    world.setTankName(hunter, "Hunter");
    CHECK(world.findTank(hunter)->name == "Hunter");

    REQUIRE(run.kill(hunter, a));
    CHECK(world.findTank(hunter)->kills == 1);
    CHECK(world.findTank(hunter)->score == 1);
    CHECK(world.findTank(a)->deaths == 1);
    CHECK(world.playing());

    REQUIRE(run.kill(hunter, b));
    CHECK(world.findTank(hunter)->score == 2);
    REQUIRE_FALSE(world.playing());
    CHECK(world.match().winnerTank == hunter);
    const SimEvent* ended = run.last(SimEvent::Type::MatchEnded);
    REQUIRE(ended);
    CHECK(ended->a == hunter);
    CHECK(world.projectiles().empty());

    // Intermission: input does nothing.
    const glm::vec3 before = world.findTank(hunter)->position;
    TankInput drive;
    drive.forward = 1.0f;
    drive.fire = true;
    world.setInput(hunter, drive);
    run.step(60);
    CHECK(glm::distance(world.findTank(hunter)->position, before) < 1e-4f);
    CHECK(world.projectiles().empty());

    // The next match: scores reset, everyone respawned.
    world.setInput(hunter, {});
    run.step(static_cast<int>(defs().match.intermission * 60.0f) + 5);
    CHECK(world.playing());
    CHECK(world.match().number == 2);
    CHECK(run.count(SimEvent::Type::MatchStarted) == 1);
    for (const Tank& t : world.tanks()) {
        CHECK(t.alive);
        CHECK(t.score == 0);
        CHECK(t.kills == 0);
        CHECK(t.deaths == 0);
    }
}

TEST_CASE("Team deathmatch: kills count for the team, friendly fire costs a point")
{
    World world(defs(), flagArena(), rules(GameMode::TeamDeathmatch, 2, 0, 0.0f, true));
    Runner run{world, {}};
    const std::uint32_t red = world.addTank("medium", "blaster", 0);
    const std::uint32_t blue = world.addTank("light", "blaster", 1);
    const std::uint32_t redMate = world.addTank("light", "blaster", 0);

    REQUIRE(run.kill(red, blue));
    CHECK(world.match().teamScores[0] == 1);
    CHECK(world.match().teamScores[1] == 0);
    CHECK(world.findTank(red)->score == 1);

    REQUIRE(run.kill(red, redMate));
    CHECK(world.match().teamScores[0] == 0);
    CHECK(world.findTank(red)->score == 0);
    CHECK(world.findTank(red)->kills == 1); // team kills aren't kills
    CHECK(world.findTank(redMate)->deaths == 1);
}

TEST_CASE("Time limit: the leader wins, or it's a draw")
{
    {
        World world(defs(), flagArena(), rules(GameMode::FreeForAll, 1, 0, 1.0f));
        Runner run{world, {}};
        world.addTank("medium", "blaster");
        world.addTank("medium", "blaster");
        run.step(55);
        CHECK(world.playing());
        run.step(10);
        REQUIRE_FALSE(world.playing());
        CHECK(world.match().winnerTank == 0); // 0-0: draw
    }
    {
        World world(defs(), flagArena(), rules(GameMode::TeamDeathmatch, 3, 0, 1.0f));
        Runner run{world, {}};
        world.setTeamScore(2, 4);
        world.setTeamScore(0, 3);
        run.step(65);
        REQUIRE_FALSE(world.playing());
        CHECK(world.match().winnerTeam == 2);
        const SimEvent* ended = run.last(SimEvent::Type::MatchEnded);
        REQUIRE(ended);
        CHECK(ended->index == 3); // team + 1
    }
    {
        World world(defs(), flagArena(), rules(GameMode::TeamDeathmatch, 2));
        world.setTeamScore(0, 1);
        world.setTeamScore(1, 1);
        world.endMatchNow();
        CHECK_FALSE(world.playing());
        CHECK(world.match().winnerTeam == -1);
    }
}

TEST_CASE("Capture the flag: take, drop, return, capture")
{
    World world(defs(), flagArena(), rules(GameMode::CaptureTheFlag, 2, 2));
    Runner run{world, {}};
    const std::uint32_t red = world.addTank("light", "blaster", 0);
    const std::uint32_t blue = world.addTank("medium", "blaster", 1);
    const Flag* blueFlag = &world.flags()[1];
    const Flag* redFlag = &world.flags()[0];
    REQUIRE(blueFlag->team == 1);
    REQUIRE(redFlag->team == 0);

    // Red touches the blue flag and picks it up.
    world.setTankState(red, {0.0f, 0.0f, 79.0f}, 0.0f);
    run.step();
    CHECK(blueFlag->state == Flag::State::Carried);
    CHECK(blueFlag->carrier == red);
    CHECK(world.carriedFlag(red) == blueFlag);
    CHECK(run.count(SimEvent::Type::FlagTaken) == 1);

    // Blue destroys the carrier: the flag drops where it fell.
    world.setTankState(blue, {0.0f, 0.0f, 50.0f}, 0.0f);
    world.setTankState(red, {0.0f, 0.0f, 62.0f}, 0.0f);
    REQUIRE(run.kill(blue, red));
    CHECK(blueFlag->state == Flag::State::Dropped);
    CHECK(blueFlag->carrier == 0);
    CHECK(run.count(SimEvent::Type::FlagDropped) == 1);
    CHECK(blueFlag->returnTimer > 0.0f);

    // Blue touches its own dropped flag: it goes home, and blue scores for it.
    const int blueScore = world.findTank(blue)->score;
    world.setTankState(blue, blueFlag->position, 0.0f);
    run.step();
    CHECK(blueFlag->state == Flag::State::Home);
    CHECK(blueFlag->position == blueFlag->home);
    CHECK(world.findTank(blue)->score == blueScore + kReturnScore);
    const SimEvent* returned = run.last(SimEvent::Type::FlagReturned);
    REQUIRE(returned);
    CHECK(returned->a == blue);

    // No capture while your own flag is away: blue holds red's flag.
    run.waitForRespawn(red);
    world.setTankState(blue, {0.0f, 0.0f, -79.0f}, 0.0f);
    world.setTankState(red, {0.0f, 0.0f, 79.0f}, 0.0f);
    run.step();
    CHECK(redFlag->carrier == blue);
    CHECK(blueFlag->carrier == red);
    world.setTankState(red, {0.0f, 0.0f, -79.5f}, 0.0f); // red is home, but its flag isn't
    run.step();
    CHECK(run.count(SimEvent::Type::FlagCaptured) == 0);
    CHECK(blueFlag->carrier == red);

    // Blue's carrier leaves the room: red's flag drops, red returns it, then captures.
    world.removeTank(blue);
    CHECK(redFlag->state == Flag::State::Dropped);
    world.setTankState(red, redFlag->position, 0.0f);
    run.step();
    REQUIRE(run.count(SimEvent::Type::FlagCaptured) == 1);
    CHECK(world.match().teamScores[0] == 1);
    CHECK(world.findTank(red)->captures == 1);
    CHECK(world.findTank(red)->score >= kCaptureScore);
    CHECK(blueFlag->state == Flag::State::Home);
    CHECK(redFlag->state == Flag::State::Home);
    const SimEvent* captured = run.last(SimEvent::Type::FlagCaptured);
    REQUIRE(captured);
    CHECK(captured->a == red);
    CHECK(captured->index == 1);
    CHECK(captured->b == 0);
    CHECK(world.playing()); // limit is 2
}

TEST_CASE("Capture the flag: a dropped flag goes home on its own; reaching the limit ends the match")
{
    World world(defs(), flagArena(), rules(GameMode::CaptureTheFlag, 2, 1));
    Runner run{world, {}};
    const std::uint32_t red = world.addTank("light", "blaster", 0);
    const std::uint32_t blue = world.addTank("medium", "blaster", 1);
    const Flag& blueFlag = world.flags()[1];

    world.setTankState(red, {0.0f, 0.0f, 79.0f}, 0.0f);
    run.step();
    world.setTankState(blue, {0.0f, 0.0f, 40.0f}, 0.0f);
    world.setTankState(red, {0.0f, 0.0f, 52.0f}, 0.0f);
    REQUIRE(run.kill(blue, red));
    REQUIRE(blueFlag.state == Flag::State::Dropped);
    world.setTankState(blue, {50.0f, 0.0f, 0.0f}, 0.0f); // nobody near the flag
    run.step(static_cast<int>(kFlagReturnTime * 60.0f) + 2);
    CHECK(blueFlag.state == Flag::State::Home);
    const SimEvent* returned = run.last(SimEvent::Type::FlagReturned);
    REQUIRE(returned);
    CHECK(returned->a == 0);

    run.waitForRespawn(red);
    world.setTankState(red, {0.0f, 0.0f, 79.0f}, 0.0f);
    run.step();
    world.setTankState(red, {0.0f, 0.0f, -79.0f}, 0.0f);
    run.step();
    REQUIRE_FALSE(world.playing());
    CHECK(world.match().winnerTeam == 0);
    // The restart sends the flags home and resets the team scores.
    run.step(static_cast<int>(defs().match.intermission * 60.0f) + 5);
    CHECK(world.playing());
    CHECK(world.match().teamScores[0] == 0);
    CHECK(blueFlag.state == Flag::State::Home);
}

TEST_CASE("Capture the flag: a teammate beside the carrier doesn't take the captured flag from across the map")
{
    // The carrier and a teammate reach home together. The teammate touches the
    // carried flag in the same tick the carrier captures it, so the capture
    // must not leave that touch to pick up the flag once it's back at its base.
    World world(defs(), flagArena(), rules(GameMode::CaptureTheFlag, 2, 5));
    Runner run{world, {}};
    const std::uint32_t carrier = world.addTank("light", "blaster", 0);
    const std::uint32_t mate = world.addTank("light", "blaster", 0);
    const Flag& blueFlag = world.flags()[1];

    world.setTankState(carrier, {0.0f, 0.0f, 79.0f}, 0.0f);
    world.setTankState(mate, {10.0f, 0.0f, -60.0f}, 0.0f);
    run.step();
    REQUIRE(blueFlag.carrier == carrier);

    world.setTankState(carrier, {0.0f, 0.0f, -79.0f}, 0.0f);
    world.setTankState(mate, {1.0f, 0.0f, -79.0f}, 0.0f);
    run.step();
    CHECK(run.count(SimEvent::Type::FlagCaptured) == 1);
    CHECK(blueFlag.state == Flag::State::Home);
    CHECK(blueFlag.carrier == 0);

    // Both stay home: nothing more to capture.
    run.step(10);
    CHECK(run.count(SimEvent::Type::FlagCaptured) == 1);
    CHECK(world.match().teamScores[0] == 1);
    CHECK(world.findTank(mate)->captures == 0);
    CHECK(blueFlag.state == Flag::State::Home);
}

TEST_CASE("Snapshots carry names, scores, match state and flags")
{
    World world(defs(), flagArena(), rules(GameMode::CaptureTheFlag, 2, 3, 600.0f));
    Runner run{world, {}};
    const std::uint32_t red = world.addTank("light", "blaster", 0);
    const std::uint32_t blue = world.addTank("medium", "blaster", 1);
    world.setTankName(red, "Ruby");
    world.setTankName(blue, "Sapphire");
    world.setTeamScore(1, 2);
    world.setTankState(red, {0.0f, 0.0f, 79.0f}, 0.0f);
    run.step(90);

    const game::WorldSnapshot snap = game::captureSnapshot(world, {});
    const auto full = game::encodeSnapshot({snap.tick, 0, 0}, snap, nullptr);
    const auto decoded = game::decodeSnapshot(full, nullptr, defs());
    REQUIRE(decoded);
    CHECK(decoded->findTank(red)->name == "Ruby");
    CHECK(decoded->findTank(blue)->name == "Sapphire");
    CHECK(decoded->match.teamScores[1] == 2);
    CHECK(decoded->match.elapsed == doctest::Approx(1.0f)); // whole seconds on the wire
    REQUIRE(decoded->flags.size() == 2);
    CHECK(decoded->flags[1].state == Flag::State::Carried);
    CHECK(decoded->flags[1].carrier == red);
    CHECK(decoded->flags[0].home == world.flags()[0].home);

    // A kill changes the scores; the delta carries them.
    REQUIRE(run.kill(blue, red));
    const game::WorldSnapshot next = game::captureSnapshot(world, {});
    const auto delta = game::encodeSnapshot({next.tick, snap.tick, 0}, next, &snap);
    const auto decodedDelta = game::decodeSnapshot(delta, &*decoded, defs());
    REQUIRE(decodedDelta);
    CHECK(decodedDelta->findTank(blue)->kills == 1);
    CHECK(decodedDelta->findTank(red)->deaths == 1);
    CHECK(decodedDelta->flags[1].state == Flag::State::Dropped);
    CHECK(decodedDelta->findTank(red)->name == "Ruby"); // unchanged, from the baseline

    // Nothing changed: the match block costs a single byte.
    const auto same = game::encodeSnapshot({next.tick + 2, next.tick, 0}, next, &next);
    CHECK(same.size() < 32);
}

TEST_CASE("Welcome carries the mode and limits")
{
    net::Welcome w;
    w.teams = 2;
    w.mode = static_cast<std::uint8_t>(GameMode::CaptureTheFlag);
    w.scoreLimit = 5;
    w.timeLimit = 900.0f;
    const auto back = net::decodeWelcome(net::encode(w));
    REQUIRE(back);
    CHECK(back->mode == w.mode);
    CHECK(back->scoreLimit == 5);
    CHECK(back->timeLimit == 900.0f);
}

// Two free-for-all bots facing each other 40 m apart, optionally with a wall between.
double firstBotShot(bool wall, game::BotSkill skill, int seconds)
{
    Json entities = Json::array({
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, -20}}, {"yaw", 0}}}, {"spawn", {{"radius", 0}}}},
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, 20}}, {"yaw", 180}}}, {"spawn", {{"radius", 0}}}},
    });
    if (wall)
        entities.push_back({{"id", Guid::generate()},
                            {"transform", {{"position", {0, 0, 0}}}},
                            {"box", {{"size", {200, 12, 2}}, {"material", "wall"}}}});
    std::string error;
    const auto map = parseMap({{"format", 1}, {"name", "duel"}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    game::RoomConfig config;
    config.mode = GameMode::FreeForAll;
    config.teams = 1;
    config.botSkill = skill;
    game::ServerRoom room(defs(), *map, config);
    REQUIRE(room.addBot("medium") != 0);
    REQUIRE(room.addBot("medium") != 0);
    for (int tick = 0; tick < 60 * seconds; ++tick) {
        room.tick();
        for (const SimEvent& e : room.world().events())
            if (e.type == SimEvent::Type::ShotFired)
                return tick / 60.0;
    }
    return -1.0;
}

TEST_CASE("Bots need to see a target, and take a moment to react")
{
    CHECK(game::parseBotSkill("easy") == game::BotSkill::Easy);
    CHECK(game::parseBotSkill("hard") == game::BotSkill::Hard);
    CHECK(game::parseBotSkill("training") == game::BotSkill::Training);
    CHECK(std::string(game::botSkillName(game::BotSkill::Training)) == "training");
    CHECK_FALSE(game::parseBotSkill("godlike"));

    // Behind a tall wall they never see each other in the first two seconds.
    CHECK(firstBotShot(true, game::BotSkill::Hard, 2) < 0.0);
    // In the open they fire, but not before reacting.
    for (const auto skill : {game::BotSkill::Training, game::BotSkill::Easy, game::BotSkill::Normal, game::BotSkill::Hard}) {
        const double first = firstBotShot(false, skill, 10);
        INFO("skill ", game::botSkillName(skill), ": first shot at ", first, " s");
        CHECK(first >= 0.2);
        if (skill == game::BotSkill::Training)
            CHECK(first >= 1.3); // reacts in 1.35 s at the quickest
    }
}

TEST_CASE("Bots play capture the flag on Twin Bases")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    std::string error;
    const auto compiled = compileMapFile(*dir / "maps" / "twin_bases.json", &error);
    REQUIRE_MESSAGE(compiled, error);
    const Map* map = &compiled->map;
    REQUIRE(game::checkMapForMode(*map, GameMode::CaptureTheFlag, 2).empty());

    game::RoomConfig config;
    config.mapName = "twin_bases";
    config.mode = GameMode::CaptureTheFlag;
    config.teams = 2;
    config.scoreLimit = 0; // keep playing
    game::ServerRoom room(defs(), *map, config);
    for (int i = 0; i < 8; ++i)
        REQUIRE(room.addBot(i % 2 ? "light" : "medium") != 0);

    int taken = 0, captured = 0, kills = 0;
    for (int tick = 0; tick < 60 * 300; ++tick) {
        room.tick();
        for (const SimEvent& e : room.world().events()) {
            taken += e.type == SimEvent::Type::FlagTaken;
            captured += e.type == SimEvent::Type::FlagCaptured;
            kills += e.type == SimEvent::Type::TankDestroyed;
        }
    }
    MESSAGE("5 minutes of bot CTF: ", taken, " flags taken, ", captured, " captures, ", kills, " kills");
    CHECK(taken > 0);
    CHECK(kills > 0);
    for (const Tank& t : room.world().tanks())
        CHECK(t.name.rfind("Bot ", 0) == 0);
}
