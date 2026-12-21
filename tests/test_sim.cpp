#include "core/Paths.h"
#include "sim/Collision.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/World.h"

#include <doctest/doctest.h>

#include <glm/gtc/constants.hpp>

using namespace tg;
using namespace tg::sim;

namespace {

constexpr float kDt = 1.0f / 60.0f;

const Defs& repoDefs()
{
    static const Defs defs = [] {
        const auto dir = findDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto d = loadDefs(*dir, &error);
        REQUIRE_MESSAGE(d, error);
        return *d;
    }();
    return defs;
}

// A 100x100 map with one spawn at the origin facing +Z and optional extras.
Map testMap(const Json& extraEntities = Json::array())
{
    Json entities = Json::array();
    entities.push_back({{"id", Guid::generate()}, {"transform", {{"position", {0, 0, 0}}, {"yaw", 0}}},
                        {"spawn", {{"team", 0}}}});
    for (const auto& e : extraEntities)
        entities.push_back(e);
    const Json j = {{"format", 1}, {"name", "test"}, {"size", {100, 100}}, {"entities", entities}};
    std::string error;
    auto map = parseMap(j, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

Json boxEntity(glm::vec3 pos, glm::vec3 size, float yaw = 0.0f)
{
    return {{"id", Guid::generate()},
            {"transform", {{"position", {pos.x, pos.y, pos.z}}, {"yaw", yaw}}},
            {"box", {{"size", {size.x, size.y, size.z}}}}};
}

void run(World& world, std::uint32_t id, const TankInput& input, int ticks)
{
    for (int i = 0; i < ticks; ++i) {
        world.setInput(id, input);
        world.step(kDt);
    }
}

} // namespace

TEST_CASE("Repo data loads")
{
    const Defs& defs = repoDefs();
    REQUIRE(defs.findChassis("medium"));
    CHECK(defs.findChassis("medium")->topSpeed == 15.0f);
    CHECK(defs.findChassis("light")->hitPoints == 50.0f);
    CHECK(defs.findChassis("heavy")->capacitor == 200.0f);
    REQUIRE(defs.findWeapon("blaster"));
    CHECK(defs.findWeapon("blaster")->chargeCost == 10.0f);

    const auto dir = findDataDir();
    std::string error;
    const auto map = loadMapFile(*dir / "maps" / "proving_ground.json", &error);
    REQUIRE_MESSAGE(map, error);
    CHECK(map->entities.size() > 10);
    World world(defs, *map);
    CHECK(world.spawnPoints().size() == 2);
    CHECK(world.targets().size() == 6);
}

TEST_CASE("Map parser rejects bad input")
{
    std::string error;
    CHECK_FALSE(parseMap(Json::array(), &error));
    CHECK_FALSE(parseMap({{"format", 99}, {"entities", Json::array()}}, &error));
    CHECK(error.find("format") != std::string::npos);
    CHECK_FALSE(parseMap({{"format", 1}}, &error));

    const Guid id = Guid::generate();
    const Json dup = {{"format", 1}, {"entities", {{{"id", id}}, {{"id", id}}}}};
    CHECK_FALSE(parseMap(dup, &error));
    CHECK(error.find("duplicate") != std::string::npos);

    const Json noBox = {{"format", 1}, {"entities", {{{"id", Guid::generate()}, {"target", {{"hp", 10}}}}}}};
    CHECK_FALSE(parseMap(noBox, &error));

    const Json badSize = {{"format", 1}, {"entities", {boxEntity({0, 0, 0}, {0, 1, 1})}}};
    CHECK_FALSE(parseMap(badSize, &error));

    const Json badPos = {{"format", 1},
                         {"entities", {{{"id", Guid::generate()}, {"transform", {{"position", "here"}}}}}}};
    CHECK_FALSE(parseMap(badPos, &error));
}

TEST_CASE("Collision primitives")
{
    const auto box = CollisionBox::fromSize({0, 0, 0}, {4, 2, 4}, 0.0f);
    CHECK_FALSE(circleBoxPushOut({5, 0}, 1.0f, box));
    const auto push = circleBoxPushOut({2.5f, 0}, 1.0f, box);
    REQUIRE(push);
    CHECK(push->x == doctest::Approx(0.5f));
    CHECK(push->y == doctest::Approx(0.0f));

    // Rotated 45 degrees: the corner now points along +X at distance sqrt(8).
    const auto rotated = CollisionBox::fromSize({0, 0, 0}, {4, 2, 4}, glm::quarter_pi<float>());
    CHECK(circleOverlapsBox({3.2f, 0}, 0.5f, rotated));
    CHECK_FALSE(circleOverlapsBox({3.5f, 0}, 0.5f, rotated));

    const auto t = sweepSphereBox({-10, 1, 0}, {10, 1, 0}, 0.0f, box);
    REQUIRE(t);
    CHECK(*t == doctest::Approx(0.4f)); // hits the face at x = -2
    CHECK_FALSE(sweepSphereBox({-10, 5, 0}, {10, 5, 0}, 0.0f, box)); // passes above
}

TEST_CASE("Tank drives forward at top speed and turns")
{
    World world(repoDefs(), testMap());
    const auto id = world.addTank("medium", "blaster");
    REQUIRE(id != 0);
    run(world, id, TankInput{}, 10); // settle on the ground
    CHECK(world.findTank(id)->grounded);

    run(world, id, TankInput{1.0f}, 60);
    CHECK(world.findTank(id)->position.z == doctest::Approx(15.0f).epsilon(0.01));

    TankInput turn;
    turn.turn = 1.0f;
    run(world, id, turn, 60);
    CHECK(world.findTank(id)->hullYaw == doctest::Approx(glm::radians(100.0f)).epsilon(0.01));
}

TEST_CASE("Tank cannot pass through a wall")
{
    World world(repoDefs(), testMap(Json::array({boxEntity({0, 0, 10}, {20, 4, 1})})));
    const auto id = world.addTank("medium", "blaster");
    run(world, id, TankInput{1.0f}, 120);
    const Tank* t = world.findTank(id);
    // Wall's near face is at z = 9.5; tank radius 1.8.
    CHECK(t->position.z <= doctest::Approx(9.5f - 1.8f).epsilon(0.001));
    CHECK(t->position.z > 7.0f);
}

TEST_CASE("Tank climbs a low step and lands on a box with Jump Jets")
{
    const Json extras = Json::array({boxEntity({0, 0, 8}, {6, 0.3f, 8}), boxEntity({0, 0, 14}, {6, 1.2f, 4})});
    World world(repoDefs(), testMap(extras));
    Loadout loadout{"medium", "blaster", "", {}, "jumpjets"};
    const auto id = world.addTank(loadout);

    // Drive onto the 0.3 m step without jumping.
    run(world, id, TankInput{1.0f}, 25);
    CHECK(world.findTank(id)->position.y == doctest::Approx(0.3f));

    // The 1.2 m box blocks us...
    run(world, id, TankInput{1.0f}, 60);
    CHECK(world.findTank(id)->position.y == doctest::Approx(0.3f));
    CHECK(world.findTank(id)->position.z < 12.0f);

    // ...until we rise above it on the jets, then drift forward and land on it.
    TankInput jets;
    jets.active = true;
    run(world, id, jets, 22);
    CHECK(world.findTank(id)->position.y > 1.2f);
    // Jets drain 15 J/s, exactly the medium chassis' recharge: the charge holds steady.
    CHECK(world.findTank(id)->charge == doctest::Approx(world.findTank(id)->stats.capacitor));
    run(world, id, TankInput{1.0f}, 10);
    run(world, id, TankInput{}, 60);
    const Tank* t = world.findTank(id);
    CHECK(t->position.y == doctest::Approx(1.2f));
    CHECK(t->grounded);
}

TEST_CASE("Blaster spends charge, respects cooldown and destroys a target")
{
    Json target = boxEntity({0, 0, 20}, {2, 3, 2});
    target["target"] = {{"hp", 50}, {"respawn", 1}};
    World world(repoDefs(), testMap(Json::array({target})));
    const auto id = world.addTank("medium", "blaster");
    run(world, id, TankInput{}, 10);

    TankInput fire;
    fire.fire = true;
    world.setInput(id, fire);
    world.step(kDt);
    CHECK(world.projectiles().size() == 1);
    // The capacitor was already full, so recharge is capped before the shot is paid for.
    CHECK(world.findTank(id)->charge == doctest::Approx(90.0f));

    // Cooldown is 0.25 s: holding fire for 0.2 s more fires nothing new.
    run(world, id, fire, 12);
    CHECK(world.projectiles().size() <= 1);

    // Two hits of 25 destroy the 50 HP target.
    bool destroyed = false;
    for (int i = 0; i < 120 && !destroyed; ++i) {
        world.setInput(id, fire);
        world.step(kDt);
        for (const auto& e : world.events())
            destroyed |= e.type == SimEvent::Type::TargetDestroyed;
    }
    CHECK(destroyed);
    CHECK_FALSE(world.targets()[0].alive);

    // It respawns after 1 s.
    run(world, id, TankInput{}, 70);
    CHECK(world.targets()[0].alive);
    CHECK(world.targets()[0].hitPoints == 50.0f);
}

TEST_CASE("Out of charge means no shot; charge recovers")
{
    World world(repoDefs(), testMap());
    const auto id = world.addTank("light", "blaster"); // 50 J capacitor, 10 J/s
    TankInput fire;
    fire.fire = true;
    // Firing drains 40 J/s against 10 J/s recharge: empty within ~2 s, after
    // which every shot fires as soon as 10 J is back, so charge stays below 10.
    run(world, id, fire, 180);
    CHECK(world.findTank(id)->charge < 10.0f);

    run(world, id, TankInput{}, 120);
    CHECK(world.findTank(id)->charge >= 20.0f);
}

TEST_CASE("Tanks damage each other and respawn")
{
    Json entities = Json::array();
    entities.push_back({{"id", Guid::generate()}, {"transform", {{"position", {0, 0, 20}}, {"yaw", 180}}},
                        {"spawn", {{"team", 1}}}});
    World world(repoDefs(), testMap(entities));
    const auto shooter = world.addTank("medium", "blaster", 0);
    const auto victim = world.addTank("light", "blaster", 1); // 50 HP, 2 s respawn
    REQUIRE(world.findTank(victim)->position.z == doctest::Approx(20.0f));

    TankInput fire;
    fire.fire = true;
    bool destroyed = false;
    for (int i = 0; i < 120 && !destroyed; ++i) {
        world.setInput(shooter, fire);
        world.step(kDt);
        for (const auto& e : world.events())
            destroyed |= e.type == SimEvent::Type::TankDestroyed && e.a == victim && e.b == shooter;
    }
    CHECK(destroyed);
    CHECK_FALSE(world.findTank(victim)->alive);

    run(world, shooter, TankInput{}, 130);
    CHECK(world.findTank(victim)->alive);
    CHECK(world.findTank(victim)->hitPoints == 50.0f);
}

TEST_CASE("Raycast finds the nearest surface")
{
    World world(repoDefs(), testMap(Json::array({boxEntity({0, 0, 10}, {4, 4, 2})})));
    CHECK(world.raycast({0, 1, 0}, {0, 0, 1}, 100.0f) == doctest::Approx(9.0f));
    CHECK(world.raycast({0, 10, 0}, {0, -1, 0}, 100.0f) == doctest::Approx(10.0f)); // ground
    CHECK(world.raycast({0, 10, 0}, {0, 1, 0}, 50.0f) == doctest::Approx(50.0f));   // sky
}

TEST_CASE("Aim ray from the spawn reaches the first obstacle")
{
    const auto dir = findDataDir();
    std::string error;
    const auto map = loadMapFile(*dir / "maps" / "proving_ground.json", &error);
    REQUIRE(map);
    World world(repoDefs(), *map);
    const auto id = world.addTank("medium", "blaster");
    run(world, id, TankInput{}, 10);
    const Tank* t = world.findTank(id);
    const float d = world.raycast(t->muzzle(), t->aimDirection(), 300.0f, id);
    // Spawn A faces +Z; the first cover box is about 8.5 m ahead of the muzzle.
    CHECK(d == doctest::Approx(8.56f).epsilon(0.01));
}
