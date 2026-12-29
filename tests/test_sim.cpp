#include "core/Paths.h"
#include "sim/Collision.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/World.h"

#include <doctest/doctest.h>

#include <glm/gtc/constants.hpp>

#include <algorithm>

using namespace tg;
using namespace tg::sim;

namespace
{

constexpr float DT = 1.0f / 60.0f;

const Defs& RepoDefs()
{
    static const Defs defs = []
    {
        const auto dir = FindDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto d = LoadDefs(*dir, &error);
        REQUIRE_MESSAGE(d, error);
        return *d;
    }();
    return defs;
}

// A 100x100 map with one spawn at the origin facing +Z and optional extras.
Map TestMap(const Json& extraEntities = Json::array())
{
    Json entities = Json::array();
    entities.push_back(
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, 0}}, {"yaw", 0}}}, {"spawn", {{"team", 0}}}});
    for (const auto& e : extraEntities)
    {
        entities.push_back(e);
    }
    const Json j = {{"format", 1}, {"name", "test"}, {"size", {100, 100}}, {"entities", entities}};
    std::string error;
    auto map = ParseMap(j, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

Json BoxEntity(glm::vec3 pos, glm::vec3 size, float yaw = 0.0f)
{
    return {{"id", Guid::Generate()},
            {"transform", {{"position", {pos.x, pos.y, pos.z}}, {"yaw", yaw}}},
            {"box", {{"size", {size.x, size.y, size.z}}}}};
}

void Run(World& world, std::uint32_t id, const TankInput& input, int ticks)
{
    for (int i = 0; i < ticks; ++i)
    {
        world.SetInput(id, input);
        world.Step(DT);
    }
}

} // namespace

TEST_CASE("Repo data loads")
{
    const Defs& defs = RepoDefs();
    REQUIRE(defs.FindChassis("medium"));
    CHECK(defs.FindChassis("medium")->topSpeed == 15.0f);
    CHECK(defs.FindChassis("light")->hitPoints == 50.0f);
    CHECK(defs.FindChassis("heavy")->capacitor == 200.0f);
    REQUIRE(defs.FindWeapon("blaster"));
    CHECK(defs.FindWeapon("blaster")->chargeCost == 10.0f);

    const auto dir = FindDataDir();
    std::string error;
    const auto map = LoadMapFile(*dir / "maps" / "proving_ground.json", &error);
    REQUIRE_MESSAGE(map, error);
    CHECK(map->entities.size() > 10);
    World world(defs, *map);
    CHECK(world.SpawnPoints().size() == 2);
    CHECK(world.Targets().size() == 6);
}

TEST_CASE("Map parser rejects bad input")
{
    std::string error;
    CHECK_FALSE(ParseMap(Json::array(), &error));
    CHECK_FALSE(ParseMap({{"format", 99}, {"entities", Json::array()}}, &error));
    CHECK(error.find("format") != std::string::npos);
    CHECK_FALSE(ParseMap({{"format", 1}}, &error));

    const Guid id = Guid::Generate();
    const Json dup = {{"format", 1}, {"entities", {{{"id", id}}, {{"id", id}}}}};
    CHECK_FALSE(ParseMap(dup, &error));
    CHECK(error.find("duplicate") != std::string::npos);

    const Json noBox = {{"format", 1}, {"entities", {{{"id", Guid::Generate()}, {"target", {{"hp", 10}}}}}}};
    CHECK_FALSE(ParseMap(noBox, &error));

    const Json badSize = {{"format", 1}, {"entities", {BoxEntity({0, 0, 0}, {0, 1, 1})}}};
    CHECK_FALSE(ParseMap(badSize, &error));

    const Json badPos = {{"format", 1},
                         {"entities", {{{"id", Guid::Generate()}, {"transform", {{"position", "here"}}}}}}};
    CHECK_FALSE(ParseMap(badPos, &error));
}

TEST_CASE("Collision primitives")
{
    const auto box = CollisionBox::FromSize({0, 0, 0}, {4, 2, 4}, 0.0f);
    CHECK_FALSE(CircleBoxPushOut({5, 0}, 1.0f, box));
    const auto push = CircleBoxPushOut({2.5f, 0}, 1.0f, box);
    REQUIRE(push);
    CHECK(push->x == doctest::Approx(0.5f));
    CHECK(push->y == doctest::Approx(0.0f));

    // Rotated 45 degrees: the corner now points along +X at distance sqrt(8).
    const auto rotated = CollisionBox::FromSize({0, 0, 0}, {4, 2, 4}, glm::quarter_pi<float>());
    CHECK(CircleOverlapsBox({3.2f, 0}, 0.5f, rotated));
    CHECK_FALSE(CircleOverlapsBox({3.5f, 0}, 0.5f, rotated));

    const auto t = SweepSphereBox({-10, 1, 0}, {10, 1, 0}, 0.0f, box);
    REQUIRE(t);
    CHECK(*t == doctest::Approx(0.4f));                              // hits the face at x = -2
    CHECK_FALSE(SweepSphereBox({-10, 5, 0}, {10, 5, 0}, 0.0f, box)); // passes above
}

TEST_CASE("Tank drives forward at top speed and turns")
{
    World world(RepoDefs(), TestMap());
    const auto id = world.AddTank("medium", "blaster");
    REQUIRE(id != 0);
    Run(world, id, TankInput{}, 10); // settle on the ground
    CHECK(world.FindTank(id)->grounded);

    Run(world, id, TankInput{1.0f}, 60);
    CHECK(world.FindTank(id)->position.z == doctest::Approx(15.0f).epsilon(0.01));

    TankInput turn;
    turn.turn = 1.0f;
    Run(world, id, turn, 60);
    CHECK(world.FindTank(id)->hullYaw == doctest::Approx(glm::radians(100.0f)).epsilon(0.01));
}

TEST_CASE("Tank cannot pass through a wall")
{
    World world(RepoDefs(), TestMap(Json::array({BoxEntity({0, 0, 10}, {20, 4, 1})})));
    const auto id = world.AddTank("medium", "blaster");
    Run(world, id, TankInput{1.0f}, 120);
    const Tank* t = world.FindTank(id);
    // Wall's near face is at z = 9.5; tank radius 1.8.
    CHECK(t->position.z <= doctest::Approx(9.5f - 1.8f).epsilon(0.001));
    CHECK(t->position.z > 7.0f);
}

TEST_CASE("Tank climbs a low step and lands on a box with Jump Jets")
{
    const Json extras = Json::array({BoxEntity({0, 0, 8}, {6, 0.3f, 8}), BoxEntity({0, 0, 14}, {6, 1.2f, 4})});
    World world(RepoDefs(), TestMap(extras));
    Loadout loadout{"medium", "blaster", "", {}, "jumpjets"};
    const auto id = world.AddTank(loadout);

    // Drive onto the 0.3 m step without jumping.
    Run(world, id, TankInput{1.0f}, 25);
    CHECK(world.FindTank(id)->position.y == doctest::Approx(0.3f));

    // The 1.2 m box blocks us...
    Run(world, id, TankInput{1.0f}, 60);
    CHECK(world.FindTank(id)->position.y == doctest::Approx(0.3f));
    CHECK(world.FindTank(id)->position.z < 12.0f);

    // ...until we rise above it on the jets, then drift forward and land on it.
    TankInput jets;
    jets.active = true;
    constexpr int JET_TICKS = 22;
    Run(world, id, jets, JET_TICKS);
    CHECK(world.FindTank(id)->position.y > 1.2f);
    // The jets drain charge while the chassis recharges it, never above full.
    const TankStats& stats = world.FindTank(id)->stats;
    const float net = (RepoDefs().FindAccessory("jumpjets")->drain - stats.recharge) * JET_TICKS / 60.0f;
    CHECK(world.FindTank(id)->charge == doctest::Approx(std::min(stats.capacitor, stats.capacitor - net)));
    Run(world, id, TankInput{1.0f}, 10);
    Run(world, id, TankInput{}, 60);
    const Tank* t = world.FindTank(id);
    CHECK(t->position.y == doctest::Approx(1.2f));
    CHECK(t->grounded);
}

TEST_CASE("Blaster spends charge, respects cooldown and destroys a target")
{
    Json target = BoxEntity({0, 0, 20}, {2, 3, 2});
    target["target"] = {{"hp", 50}, {"respawn", 1}};
    World world(RepoDefs(), TestMap(Json::array({target})));
    const auto id = world.AddTank("medium", "blaster");
    Run(world, id, TankInput{}, 10);

    TankInput fire;
    fire.fire = true;
    world.SetInput(id, fire);
    world.Step(DT);
    CHECK(world.Projectiles().size() == 1);
    // The capacitor was already full, so recharge is capped before the shot is paid for.
    CHECK(world.FindTank(id)->charge == doctest::Approx(90.0f));

    // Cooldown is 0.25 s: holding fire for 0.2 s more fires nothing new.
    Run(world, id, fire, 12);
    CHECK(world.Projectiles().size() <= 1);

    // Two hits of 25 destroy the 50 HP target.
    bool destroyed = false;
    for (int i = 0; i < 120 && !destroyed; ++i)
    {
        world.SetInput(id, fire);
        world.Step(DT);
        for (const auto& e : world.Events())
        {
            destroyed |= e.type == SimEvent::Type::TARGET_DESTROYED;
        }
    }
    CHECK(destroyed);
    CHECK_FALSE(world.Targets()[0].alive);

    // It respawns after 1 s.
    Run(world, id, TankInput{}, 70);
    CHECK(world.Targets()[0].alive);
    CHECK(world.Targets()[0].hitPoints == 50.0f);
}

TEST_CASE("Out of charge means no shot; charge recovers")
{
    World world(RepoDefs(), TestMap());
    const auto id = world.AddTank("light", "blaster"); // 50 J capacitor, 10 J/s
    TankInput fire;
    fire.fire = true;
    // Firing drains 40 J/s against 10 J/s recharge: empty within ~2 s, after
    // which every shot fires as soon as 10 J is back, so charge stays below 10.
    Run(world, id, fire, 180);
    CHECK(world.FindTank(id)->charge < 10.0f);

    Run(world, id, TankInput{}, 120);
    CHECK(world.FindTank(id)->charge >= 20.0f);
}

TEST_CASE("Tanks damage each other and respawn")
{
    Json entities = Json::array();
    entities.push_back(
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, 20}}, {"yaw", 180}}}, {"spawn", {{"team", 1}}}});
    World world(RepoDefs(), TestMap(entities));
    const auto shooter = world.AddTank("medium", "blaster", 0);
    const auto victim = world.AddTank("light", "blaster", 1); // 50 HP, 2 s respawn
    REQUIRE(world.FindTank(victim)->position.z == doctest::Approx(20.0f));

    TankInput fire;
    fire.fire = true;
    bool destroyed = false;
    for (int i = 0; i < 120 && !destroyed; ++i)
    {
        world.SetInput(shooter, fire);
        world.Step(DT);
        for (const auto& e : world.Events())
        {
            destroyed |= e.type == SimEvent::Type::TANK_DESTROYED && e.a == victim && e.b == shooter;
        }
    }
    CHECK(destroyed);
    CHECK_FALSE(world.FindTank(victim)->alive);

    Run(world, shooter, TankInput{}, 130);
    CHECK(world.FindTank(victim)->alive);
    CHECK(world.FindTank(victim)->hitPoints == 50.0f);
}

TEST_CASE("Raycast finds the nearest surface")
{
    World world(RepoDefs(), TestMap(Json::array({BoxEntity({0, 0, 10}, {4, 4, 2})})));
    CHECK(world.Raycast({0, 1, 0}, {0, 0, 1}, 100.0f) == doctest::Approx(9.0f));
    CHECK(world.Raycast({0, 10, 0}, {0, -1, 0}, 100.0f) == doctest::Approx(10.0f)); // ground
    CHECK(world.Raycast({0, 10, 0}, {0, 1, 0}, 50.0f) == doctest::Approx(50.0f));   // sky
}

TEST_CASE("Aim ray from the spawn reaches the first obstacle")
{
    const auto dir = FindDataDir();
    std::string error;
    const auto map = LoadMapFile(*dir / "maps" / "proving_ground.json", &error);
    REQUIRE(map);
    World world(RepoDefs(), *map);
    const auto id = world.AddTank("medium", "blaster");
    Run(world, id, TankInput{}, 10);
    const Tank* t = world.FindTank(id);
    const float d = world.Raycast(t->Muzzle(), t->AimDirection(), 300.0f, id);
    // Spawn A faces +Z; the first cover box is about 8.5 m ahead of the muzzle.
    CHECK(d == doctest::Approx(8.56f).epsilon(0.01));
}
