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

namespace
{

// The stock capture the flag script's defaults (data/scripts/modes/ctf.json).
constexpr int RETURN_SCORE = 1;
constexpr int CAPTURE_SCORE = 5;
constexpr float FLAG_RETURN_TIME = 30.0f;

constexpr float DT = 1.0f / 60.0f;

const Defs& GetDefs()
{
    static const Defs d = []
    {
        const auto dir = FindDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto loaded = LoadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

// 200x200 open arena: team 0 spawns at z = -60 with its flag at z = -80,
// team 1 spawns at z = +60 with its flag at z = +80.
Map FlagArena()
{
    const Json entities = Json::array({
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, -60}}, {"yaw", 0}}}, {"spawn", {{"team", 0}}}},
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, 60}}, {"yaw", 180}}}, {"spawn", {{"team", 1}}}},
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, -80}}}}, {"flag", {{"team", 0}}}},
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, 80}}}}, {"flag", {{"team", 1}}}},
    });
    std::string error;
    auto map = ParseMap({{"format", 1}, {"name", "flag arena"}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

WorldRules Rules(GameMode mode, int teams, int scoreLimit = 0, float timeLimit = 0.0f, bool friendlyFire = false)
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
struct Runner
{
    World& world;
    std::vector<SimEvent> events;

    void Step(int ticks = 1)
    {
        for (int i = 0; i < ticks; ++i)
        {
            world.Step(DT);
            events.insert(events.end(), world.Events().begin(), world.Events().end());
        }
    }
    [[nodiscard]] int Count(SimEvent::Type type) const
    {
        return static_cast<int>(std::count_if(events.begin(), events.end(),
                                              [&](const SimEvent& e)
                                              {
                                                  return e.type == type;
                                              }));
    }
    [[nodiscard]] const SimEvent* Last(SimEvent::Type type) const
    {
        for (auto it = events.rbegin(); it != events.rend(); ++it)
        {
            if (it->type == type)
            {
                return &*it;
            }
        }
        return nullptr;
    }

    // Puts the victim 12 m in front of the shooter and fires until it dies.
    bool Kill(std::uint32_t shooter, std::uint32_t victim)
    {
        const glm::vec3 at = world.FindTank(shooter)->position;
        world.SetTankState(shooter, at, 0.0f);
        world.SetTankState(victim, at + glm::vec3(0.0f, 0.0f, 12.0f), 0.0f);
        for (int i = 0; i < 1200; ++i)
        {
            TankInput fire;
            fire.fire = true;
            world.SetInput(shooter, fire);
            world.SetInput(victim, {});
            Step();
            if (!world.FindTank(victim)->alive)
            {
                break;
            }
        }
        world.SetInput(shooter, {});
        return !world.FindTank(victim)->alive;
    }

    void WaitForRespawn(std::uint32_t tank)
    {
        for (int i = 0; i < 60 * 15 && !world.FindTank(tank)->alive; ++i)
        {
            Step();
        }
        REQUIRE(world.FindTank(tank)->alive);
    }
};

} // namespace

TEST_CASE("Rules are made consistent: free-for-all has one team")
{
    const Map map = FlagArena();
    CHECK(World(GetDefs(), map, Rules(GameMode::FREE_FOR_ALL, 3)).Rules().teams == 1);
    CHECK(World(GetDefs(), map, Rules(GameMode::TEAM_DEATHMATCH, 1)).Rules().mode == GameMode::FREE_FOR_ALL);
    CHECK(World(GetDefs(), map, Rules(GameMode::TEAM_DEATHMATCH, 9)).Rules().teams == MAX_TEAMS);
    // Flags exist only in capture the flag.
    CHECK(World(GetDefs(), map, Rules(GameMode::TEAM_DEATHMATCH, 2)).Flags().empty());
    CHECK(World(GetDefs(), map, Rules(GameMode::CAPTURE_THE_FLAG, 2)).Flags().size() == 2);

    CHECK(ParseMode("ctf") == GameMode::CAPTURE_THE_FLAG);
    CHECK_FALSE(ParseMode("koth"));
    CHECK(std::string(TeamName(1)) == "Blue");
    CHECK(GetDefs().match.DefaultsFor(GameMode::CAPTURE_THE_FLAG).scoreLimit > 0);

    CHECK(game::CheckMapForMode(map, GameMode::CAPTURE_THE_FLAG, 2).empty());
    CHECK_FALSE(game::CheckMapForMode(map, GameMode::CAPTURE_THE_FLAG, 3).empty()); // no green flag
    CHECK(game::CheckMapForMode(map, GameMode::TEAM_DEATHMATCH, 4).empty());

    std::string error;
    CHECK_FALSE(ParseMap(
        {{"format", 1}, {"entities", Json::array({{{"id", Guid::Generate()}, {"flag", {{"team", 7}}}}})}}, &error));
    CHECK(error.find("flag team") != std::string::npos);
}

TEST_CASE("Free-for-all: kills score, the score limit ends the match, then a new one starts")
{
    World world(GetDefs(), FlagArena(), Rules(GameMode::FREE_FOR_ALL, 1, 2));
    Runner run{world, {}};
    const std::uint32_t hunter = world.AddTank("medium", "blaster");
    const std::uint32_t a = world.AddTank("light", "blaster");
    const std::uint32_t b = world.AddTank("light", "blaster");
    world.SetTankName(hunter, "Hunter");
    CHECK(world.FindTank(hunter)->name == "Hunter");

    REQUIRE(run.Kill(hunter, a));
    CHECK(world.FindTank(hunter)->kills == 1);
    CHECK(world.FindTank(hunter)->score == 1);
    CHECK(world.FindTank(a)->deaths == 1);
    CHECK(world.Playing());

    REQUIRE(run.Kill(hunter, b));
    CHECK(world.FindTank(hunter)->score == 2);
    REQUIRE_FALSE(world.Playing());
    CHECK(world.Match().winnerTank == hunter);
    const SimEvent* ended = run.Last(SimEvent::Type::MATCH_ENDED);
    REQUIRE(ended);
    CHECK(ended->a == hunter);
    CHECK(world.Projectiles().empty());

    // Intermission: input does nothing.
    const glm::vec3 before = world.FindTank(hunter)->position;
    TankInput drive;
    drive.forward = 1.0f;
    drive.fire = true;
    world.SetInput(hunter, drive);
    run.Step(60);
    CHECK(glm::distance(world.FindTank(hunter)->position, before) < 1e-4f);
    CHECK(world.Projectiles().empty());

    // The next match: scores reset, everyone respawned.
    world.SetInput(hunter, {});
    run.Step(static_cast<int>(GetDefs().match.intermission * 60.0f) + 5);
    CHECK(world.Playing());
    CHECK(world.Match().number == 2);
    CHECK(run.Count(SimEvent::Type::MATCH_STARTED) == 1);
    for (const Tank& t : world.Tanks())
    {
        CHECK(t.alive);
        CHECK(t.score == 0);
        CHECK(t.kills == 0);
        CHECK(t.deaths == 0);
    }
}

TEST_CASE("Team deathmatch: kills count for the team, friendly fire costs a point")
{
    World world(GetDefs(), FlagArena(), Rules(GameMode::TEAM_DEATHMATCH, 2, 0, 0.0f, true));
    Runner run{world, {}};
    const std::uint32_t red = world.AddTank("medium", "blaster", 0);
    const std::uint32_t blue = world.AddTank("light", "blaster", 1);
    const std::uint32_t redMate = world.AddTank("light", "blaster", 0);

    REQUIRE(run.Kill(red, blue));
    CHECK(world.Match().teamScores[0] == 1);
    CHECK(world.Match().teamScores[1] == 0);
    CHECK(world.FindTank(red)->score == 1);

    REQUIRE(run.Kill(red, redMate));
    CHECK(world.Match().teamScores[0] == 0);
    CHECK(world.FindTank(red)->score == 0);
    CHECK(world.FindTank(red)->kills == 1); // team kills aren't kills
    CHECK(world.FindTank(redMate)->deaths == 1);
}

TEST_CASE("Time limit: the leader wins, or it's a draw")
{
    {
        World world(GetDefs(), FlagArena(), Rules(GameMode::FREE_FOR_ALL, 1, 0, 1.0f));
        Runner run{world, {}};
        world.AddTank("medium", "blaster");
        world.AddTank("medium", "blaster");
        run.Step(55);
        CHECK(world.Playing());
        run.Step(10);
        REQUIRE_FALSE(world.Playing());
        CHECK(world.Match().winnerTank == 0); // 0-0: draw
    }
    {
        World world(GetDefs(), FlagArena(), Rules(GameMode::TEAM_DEATHMATCH, 3, 0, 1.0f));
        Runner run{world, {}};
        world.SetTeamScore(2, 4);
        world.SetTeamScore(0, 3);
        run.Step(65);
        REQUIRE_FALSE(world.Playing());
        CHECK(world.Match().winnerTeam == 2);
        const SimEvent* ended = run.Last(SimEvent::Type::MATCH_ENDED);
        REQUIRE(ended);
        CHECK(ended->index == 3); // team + 1
    }
    {
        World world(GetDefs(), FlagArena(), Rules(GameMode::TEAM_DEATHMATCH, 2));
        world.SetTeamScore(0, 1);
        world.SetTeamScore(1, 1);
        world.EndMatchNow();
        CHECK_FALSE(world.Playing());
        CHECK(world.Match().winnerTeam == -1);
    }
}

TEST_CASE("Capture the flag: take, drop, return, capture")
{
    World world(GetDefs(), FlagArena(), Rules(GameMode::CAPTURE_THE_FLAG, 2, 2));
    Runner run{world, {}};
    const std::uint32_t red = world.AddTank("light", "blaster", 0);
    const std::uint32_t blue = world.AddTank("medium", "blaster", 1);
    const Flag* blueFlag = &world.Flags()[1];
    const Flag* redFlag = &world.Flags()[0];
    REQUIRE(blueFlag->team == 1);
    REQUIRE(redFlag->team == 0);

    // Red touches the blue flag and picks it up.
    world.SetTankState(red, {0.0f, 0.0f, 79.0f}, 0.0f);
    run.Step();
    CHECK(blueFlag->state == Flag::State::CARRIED);
    CHECK(blueFlag->carrier == red);
    CHECK(world.CarriedFlag(red) == blueFlag);
    CHECK(run.Count(SimEvent::Type::FLAG_TAKEN) == 1);

    // Blue destroys the carrier: the flag drops where it fell.
    world.SetTankState(blue, {0.0f, 0.0f, 50.0f}, 0.0f);
    world.SetTankState(red, {0.0f, 0.0f, 62.0f}, 0.0f);
    REQUIRE(run.Kill(blue, red));
    CHECK(blueFlag->state == Flag::State::DROPPED);
    CHECK(blueFlag->carrier == 0);
    CHECK(run.Count(SimEvent::Type::FLAG_DROPPED) == 1);
    CHECK(blueFlag->returnTimer > 0.0f);

    // Blue touches its own dropped flag: it goes home, and blue scores for it.
    const int blueScore = world.FindTank(blue)->score;
    world.SetTankState(blue, blueFlag->position, 0.0f);
    run.Step();
    CHECK(blueFlag->state == Flag::State::HOME);
    CHECK(blueFlag->position == blueFlag->home);
    CHECK(world.FindTank(blue)->score == blueScore + RETURN_SCORE);
    const SimEvent* returned = run.Last(SimEvent::Type::FLAG_RETURNED);
    REQUIRE(returned);
    CHECK(returned->a == blue);

    // No capture while your own flag is away: blue holds red's flag.
    run.WaitForRespawn(red);
    world.SetTankState(blue, {0.0f, 0.0f, -79.0f}, 0.0f);
    world.SetTankState(red, {0.0f, 0.0f, 79.0f}, 0.0f);
    run.Step();
    CHECK(redFlag->carrier == blue);
    CHECK(blueFlag->carrier == red);
    world.SetTankState(red, {0.0f, 0.0f, -79.5f}, 0.0f); // red is home, but its flag isn't
    run.Step();
    CHECK(run.Count(SimEvent::Type::FLAG_CAPTURED) == 0);
    CHECK(blueFlag->carrier == red);

    // Blue's carrier leaves the room: red's flag drops, red returns it, then captures.
    world.RemoveTank(blue);
    CHECK(redFlag->state == Flag::State::DROPPED);
    world.SetTankState(red, redFlag->position, 0.0f);
    run.Step();
    REQUIRE(run.Count(SimEvent::Type::FLAG_CAPTURED) == 1);
    CHECK(world.Match().teamScores[0] == 1);
    CHECK(world.FindTank(red)->captures == 1);
    CHECK(world.FindTank(red)->score >= CAPTURE_SCORE);
    CHECK(blueFlag->state == Flag::State::HOME);
    CHECK(redFlag->state == Flag::State::HOME);
    const SimEvent* captured = run.Last(SimEvent::Type::FLAG_CAPTURED);
    REQUIRE(captured);
    CHECK(captured->a == red);
    CHECK(captured->index == 1);
    CHECK(captured->b == 0);
    CHECK(world.Playing()); // limit is 2
}

TEST_CASE("Capture the flag: a dropped flag goes home on its own; reaching the limit ends the match")
{
    World world(GetDefs(), FlagArena(), Rules(GameMode::CAPTURE_THE_FLAG, 2, 1));
    Runner run{world, {}};
    const std::uint32_t red = world.AddTank("light", "blaster", 0);
    const std::uint32_t blue = world.AddTank("medium", "blaster", 1);
    const Flag& blueFlag = world.Flags()[1];

    world.SetTankState(red, {0.0f, 0.0f, 79.0f}, 0.0f);
    run.Step();
    world.SetTankState(blue, {0.0f, 0.0f, 40.0f}, 0.0f);
    world.SetTankState(red, {0.0f, 0.0f, 52.0f}, 0.0f);
    REQUIRE(run.Kill(blue, red));
    REQUIRE(blueFlag.state == Flag::State::DROPPED);
    world.SetTankState(blue, {50.0f, 0.0f, 0.0f}, 0.0f); // nobody near the flag
    run.Step(static_cast<int>(FLAG_RETURN_TIME * 60.0f) + 2);
    CHECK(blueFlag.state == Flag::State::HOME);
    const SimEvent* returned = run.Last(SimEvent::Type::FLAG_RETURNED);
    REQUIRE(returned);
    CHECK(returned->a == 0);

    run.WaitForRespawn(red);
    world.SetTankState(red, {0.0f, 0.0f, 79.0f}, 0.0f);
    run.Step();
    world.SetTankState(red, {0.0f, 0.0f, -79.0f}, 0.0f);
    run.Step();
    REQUIRE_FALSE(world.Playing());
    CHECK(world.Match().winnerTeam == 0);
    // The restart sends the flags home and resets the team scores.
    run.Step(static_cast<int>(GetDefs().match.intermission * 60.0f) + 5);
    CHECK(world.Playing());
    CHECK(world.Match().teamScores[0] == 0);
    CHECK(blueFlag.state == Flag::State::HOME);
}

TEST_CASE("Capture the flag: a teammate beside the carrier doesn't take the captured flag from across the map")
{
    // The carrier and a teammate reach home together. The teammate touches the
    // carried flag in the same tick the carrier captures it, so the capture
    // must not leave that touch to pick up the flag once it's back at its base.
    World world(GetDefs(), FlagArena(), Rules(GameMode::CAPTURE_THE_FLAG, 2, 5));
    Runner run{world, {}};
    const std::uint32_t carrier = world.AddTank("light", "blaster", 0);
    const std::uint32_t mate = world.AddTank("light", "blaster", 0);
    const Flag& blueFlag = world.Flags()[1];

    world.SetTankState(carrier, {0.0f, 0.0f, 79.0f}, 0.0f);
    world.SetTankState(mate, {10.0f, 0.0f, -60.0f}, 0.0f);
    run.Step();
    REQUIRE(blueFlag.carrier == carrier);

    world.SetTankState(carrier, {0.0f, 0.0f, -79.0f}, 0.0f);
    world.SetTankState(mate, {1.0f, 0.0f, -79.0f}, 0.0f);
    run.Step();
    CHECK(run.Count(SimEvent::Type::FLAG_CAPTURED) == 1);
    CHECK(blueFlag.state == Flag::State::HOME);
    CHECK(blueFlag.carrier == 0);

    // Both stay home: nothing more to capture.
    run.Step(10);
    CHECK(run.Count(SimEvent::Type::FLAG_CAPTURED) == 1);
    CHECK(world.Match().teamScores[0] == 1);
    CHECK(world.FindTank(mate)->captures == 0);
    CHECK(blueFlag.state == Flag::State::HOME);
}

TEST_CASE("Snapshots carry names, scores, match state and flags")
{
    World world(GetDefs(), FlagArena(), Rules(GameMode::CAPTURE_THE_FLAG, 2, 3, 600.0f));
    Runner run{world, {}};
    const std::uint32_t red = world.AddTank("light", "blaster", 0);
    const std::uint32_t blue = world.AddTank("medium", "blaster", 1);
    world.SetTankName(red, "Ruby");
    world.SetTankName(blue, "Sapphire");
    world.SetTeamScore(1, 2);
    world.SetTankState(red, {0.0f, 0.0f, 79.0f}, 0.0f);
    run.Step(90);

    const game::WorldSnapshot snap = game::CaptureSnapshot(world, {});
    const auto full = game::EncodeSnapshot({snap.tick, 0, 0}, snap, nullptr);
    const auto decoded = game::DecodeSnapshot(full, nullptr, GetDefs());
    REQUIRE(decoded);
    CHECK(decoded->FindTank(red)->name == "Ruby");
    CHECK(decoded->FindTank(blue)->name == "Sapphire");
    CHECK(decoded->match.teamScores[1] == 2);
    CHECK(decoded->match.elapsed == doctest::Approx(1.0f)); // whole seconds on the wire
    REQUIRE(decoded->flags.size() == 2);
    CHECK(decoded->flags[1].state == Flag::State::CARRIED);
    CHECK(decoded->flags[1].carrier == red);
    CHECK(decoded->flags[0].home == world.Flags()[0].home);

    // A kill changes the scores; the delta carries them.
    REQUIRE(run.Kill(blue, red));
    const game::WorldSnapshot next = game::CaptureSnapshot(world, {});
    const auto delta = game::EncodeSnapshot({next.tick, snap.tick, 0}, next, &snap);
    const auto decodedDelta = game::DecodeSnapshot(delta, &*decoded, GetDefs());
    REQUIRE(decodedDelta);
    CHECK(decodedDelta->FindTank(blue)->kills == 1);
    CHECK(decodedDelta->FindTank(red)->deaths == 1);
    CHECK(decodedDelta->flags[1].state == Flag::State::DROPPED);
    CHECK(decodedDelta->FindTank(red)->name == "Ruby"); // unchanged, from the baseline

    // Nothing changed: the match block costs a single byte.
    const auto same = game::EncodeSnapshot({next.tick + 2, next.tick, 0}, next, &next);
    CHECK(same.size() < 32);
}

TEST_CASE("Welcome carries the mode and limits")
{
    net::Welcome w;
    w.teams = 2;
    w.mode = static_cast<std::uint8_t>(GameMode::CAPTURE_THE_FLAG);
    w.scoreLimit = 5;
    w.timeLimit = 900.0f;
    const auto back = net::DecodeWelcome(net::Encode(w));
    REQUIRE(back);
    CHECK(back->mode == w.mode);
    CHECK(back->scoreLimit == 5);
    CHECK(back->timeLimit == 900.0f);
}

// Two free-for-all bots facing each other 40 m apart, optionally with a wall between.
double FirstBotShot(bool wall, game::BotSkill skill, int seconds)
{
    Json entities = Json::array({
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, -20}}, {"yaw", 0}}}, {"spawn", {{"radius", 0}}}},
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, 20}}, {"yaw", 180}}}, {"spawn", {{"radius", 0}}}},
    });
    if (wall)
    {
        entities.push_back({{"id", Guid::Generate()},
                            {"transform", {{"position", {0, 0, 0}}}},
                            {"box", {{"size", {200, 12, 2}}, {"material", "wall"}}}});
    }
    std::string error;
    const auto map = ParseMap({{"format", 1}, {"name", "duel"}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    game::RoomConfig config;
    config.mode = GameMode::FREE_FOR_ALL;
    config.teams = 1;
    config.botSkill = skill;
    game::ServerRoom room(GetDefs(), *map, config);
    REQUIRE(room.AddBot("medium") != 0);
    REQUIRE(room.AddBot("medium") != 0);
    for (int tick = 0; tick < 60 * seconds; ++tick)
    {
        room.Tick();
        for (const SimEvent& e : room.GetWorld().Events())
        {
            if (e.type == SimEvent::Type::SHOT_FIRED)
            {
                return tick / 60.0;
            }
        }
    }
    return -1.0;
}

TEST_CASE("Bots need to see a target, and take a moment to react")
{
    CHECK(game::ParseBotSkill("easy") == game::BotSkill::EASY);
    CHECK(game::ParseBotSkill("hard") == game::BotSkill::HARD);
    CHECK(game::ParseBotSkill("training") == game::BotSkill::TRAINING);
    CHECK(std::string(game::BotSkillName(game::BotSkill::TRAINING)) == "training");
    CHECK_FALSE(game::ParseBotSkill("godlike"));

    // Behind a tall wall they never see each other in the first two seconds.
    CHECK(FirstBotShot(true, game::BotSkill::HARD, 2) < 0.0);
    // In the open they fire, but not before reacting.
    for (const auto skill :
         {game::BotSkill::TRAINING, game::BotSkill::EASY, game::BotSkill::NORMAL, game::BotSkill::HARD})
    {
        const double first = FirstBotShot(false, skill, 10);
        INFO("skill ", game::BotSkillName(skill), ": first shot at ", first, " s");
        CHECK(first >= 0.2);
        if (skill == game::BotSkill::TRAINING)
        {
            CHECK(first >= 1.3); // reacts in 1.35 s at the quickest
        }
    }
}

TEST_CASE("Bots play capture the flag on Twin Bases")
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    std::string error;
    const auto compiled = CompileMapFile(*dir / "maps" / "twin_bases.json", &error);
    REQUIRE_MESSAGE(compiled, error);
    const Map* map = &compiled->map;
    REQUIRE(game::CheckMapForMode(*map, GameMode::CAPTURE_THE_FLAG, 2).empty());

    game::RoomConfig config;
    config.mapName = "twin_bases";
    config.mode = GameMode::CAPTURE_THE_FLAG;
    config.teams = 2;
    config.scoreLimit = 0; // keep playing
    game::ServerRoom room(GetDefs(), *map, config);
    for (int i = 0; i < 8; ++i)
    {
        REQUIRE(room.AddBot(i % 2 ? "light" : "medium") != 0);
    }

    int taken = 0, captured = 0, kills = 0;
    for (int tick = 0; tick < 60 * 300; ++tick)
    {
        room.Tick();
        for (const SimEvent& e : room.GetWorld().Events())
        {
            taken += e.type == SimEvent::Type::FLAG_TAKEN;
            captured += e.type == SimEvent::Type::FLAG_CAPTURED;
            kills += e.type == SimEvent::Type::TANK_DESTROYED;
        }
    }
    MESSAGE("5 minutes of bot CTF: ", taken, " flags taken, ", captured, " captures, ", kills, " kills");
    CHECK(taken > 0);
    CHECK(kills > 0);
    for (const Tank& t : room.GetWorld().Tanks())
    {
        CHECK(t.name.rfind("Bot ", 0) == 0);
    }
}
