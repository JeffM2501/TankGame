// Ramps and cylinders: the primitives, driving on them, shots and sight
// through the spatial grid, and bots climbing a ramp.

#include "core/Paths.h"
#include "game/ServerRoom.h"
#include "sim/Collision.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/World.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>

#include <cmath>
#include <random>

using namespace tg;
using namespace tg::sim;

namespace {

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

Json entity(glm::vec3 p, float yaw, Json shape)
{
    return {{"id", Guid::generate()},
            {"transform", {{"position", {p.x, p.y, p.z}}, {"yaw", yaw}}},
            {"shape", std::move(shape)}};
}

Json box(glm::vec3 p, glm::vec3 size, float yaw = 0.0f)
{
    return entity(p, yaw, {{"type", "box"}, {"size", {size.x, size.y, size.z}}});
}

Json ramp(glm::vec3 p, glm::vec3 size, float yaw = 0.0f)
{
    return entity(p, yaw, {{"type", "ramp"}, {"size", {size.x, size.y, size.z}}});
}

Json cylinder(glm::vec3 p, float radius, float height)
{
    return entity(p, 0.0f, {{"type", "cylinder"}, {"radius", radius}, {"height", height}});
}

Map makeMap(Json entities, glm::vec2 size = {200, 200})
{
    entities.push_back({{"id", Guid::generate()},
                        {"transform", {{"position", {0, 0, -80}}, {"yaw", 0}}},
                        {"spawn", {{"team", 0}}}});
    std::string error;
    auto map = parseMap({{"format", 2}, {"size", {size.x, size.y}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

std::uint32_t place(World& world, glm::vec3 pos, float yawDeg)
{
    const std::uint32_t id = world.addTank(Loadout{"medium", "blaster", "", {}, ""}, 0);
    REQUIRE(id != 0);
    world.setTankState(id, pos, glm::radians(yawDeg));
    return id;
}

void drive(World& world, std::uint32_t id, float forward, float yawDeg)
{
    TankInput in;
    in.forward = forward;
    in.aimYaw = glm::radians(yawDeg);
    world.setInput(id, in);
    world.step(kDt);
}

} // namespace

TEST_CASE("Ramp and cylinder primitives")
{
    const CollisionShape r = CollisionShape::make(ShapeKind::Ramp, {0, 0, 0}, {4, 2, 8}, 0.0f);
    CHECK(r.slope() == doctest::Approx(0.25f));
    CHECK(r.surfaceAt({0, 0}) == doctest::Approx(1.0f));
    CHECK(r.surfaceAt({0, 4}) == doctest::Approx(2.0f));
    CHECK(r.surfaceAt({0, -4}) == doctest::Approx(0.0f));
    CHECK(r.surfaceAt({1, 10}) == doctest::Approx(2.0f)); // clamped onto the footprint

    // Straight down onto the slope: hits its surface, through the slope.
    auto hit = sweepSphereShape({0, 10, 0}, {0, -1, 0}, 0.0f, r);
    REQUIRE(hit);
    CHECK(hit->t == doctest::Approx(9.0f / 11.0f));
    CHECK(hit->slope);
    // Along the ground into the low end: meets the slope where it is 0.5 m high.
    hit = sweepSphereShape({0, 0.5f, -10}, {0, 0.5f, 10}, 0.0f, r);
    REQUIRE(hit);
    CHECK(hit->t == doctest::Approx(0.4f));
    CHECK(hit->slope);
    // Into the high end: a wall.
    hit = sweepSphereShape({0, 1, 10}, {0, 1, -10}, 0.0f, r);
    REQUIRE(hit);
    CHECK(hit->t == doctest::Approx(0.3f));
    CHECK_FALSE(hit->slope);
    // Over it.
    CHECK_FALSE(sweepSphereShape({0, 2.5f, -10}, {0, 2.5f, 10}, 0.0f, r));

    // A quarter turn: it rises along +x.
    const CollisionShape turned = CollisionShape::make(ShapeKind::Ramp, {0, 0, 0}, {4, 2, 8}, glm::half_pi<float>());
    CHECK(turned.surfaceAt({4, 0}) == doctest::Approx(2.0f));
    CHECK(turned.surfaceAt({-4, 0}) == doctest::Approx(0.0f));

    const CollisionShape c = CollisionShape::make(ShapeKind::Cylinder, {10, 0, 0}, {4, 3, 0}, 0.0f);
    CHECK(c.half.z == 2.0f);
    CHECK(c.footprintRadius() == 2.0f);
    hit = sweepSphereShape({0, 1, 0}, {20, 1, 0}, 0.0f, c);
    REQUIRE(hit);
    CHECK(hit->t == doctest::Approx(0.4f));
    CHECK_FALSE(sweepSphereShape({0, 4, 0}, {20, 4, 0}, 0.0f, c));       // above
    CHECK_FALSE(sweepSphereShape({0, 1, 2.5f}, {20, 1, 2.5f}, 0.0f, c)); // beside
    CHECK(sweepSphereShape({0, 1, 2.5f}, {20, 1, 2.5f}, 0.6f, c));       // beside, but wide
    CHECK(sweepSphereShape({10, 10, 0}, {10, -1, 0}, 0.0f, c));          // onto the top
    const auto push = circleShapePushOut({12.5f, 0}, 1.0f, c);
    REQUIRE(push);
    CHECK(push->x == doctest::Approx(0.5f));
    CHECK(push->y == doctest::Approx(0.0f));
    CHECK(circleOverlapsShape({12.5f, 0}, 1.0f, c));
    CHECK_FALSE(circleOverlapsShape({13.5f, 0}, 1.0f, c));
}

TEST_CASE("Maps describe ramps and cylinders")
{
    std::string error;
    const Map map = makeMap({ramp({1, 0, 2}, {4, 2, 8}, 90), cylinder({5, 0, 5}, 1.5f, 6)});
    REQUIRE(map.entities.size() == 3);
    CHECK(map.entities[0].shape->type == ShapeType::Ramp);
    CHECK(map.entities[1].shape->type == ShapeType::Cylinder);
    CHECK(map.entities[1].shape->size == glm::vec3(3, 6, 3));
    World world(defs(), map);
    REQUIRE(world.solids().size() == 2);
    CHECK(world.solids()[0].shape.kind == ShapeKind::Ramp);
    CHECK(world.solids()[1].shape.kind == ShapeKind::Cylinder);

    Json target = ramp({0, 0, 0}, {2, 2, 2});
    target["target"] = {{"hp", 10}};
    CHECK_FALSE(parseMap({{"format", 2}, {"entities", Json::array({target})}}, &error));
    CHECK(error.find("box") != std::string::npos);
    CHECK_FALSE(parseMap({{"format", 2}, {"entities", Json::array({entity({0, 0, 0}, 0, {{"type", "cylinder"}})})}},
                         &error));
}

TEST_CASE("Tanks drive up a ramp onto a platform and back down")
{
    // A 14 degree ramp (z 4..16, 3 m high) up to a platform (z 16..28).
    World world(defs(), makeMap({ramp({0, 0, 10}, {8, 3, 12}), box({0, 0, 22}, {12, 3, 12})}));
    const std::uint32_t id = place(world, {0, 0, -5}, 0);
    const Tank& t = *world.findTank(id);
    float lastY = 0.0f;
    for (int i = 0; i < 90; ++i) {
        drive(world, id, 1.0f, 0.0f);
        CHECK(t.position.y >= lastY - 1e-4f); // never dips on the way up
        lastY = t.position.y;
        if (t.position.z > 4.5f && t.position.z < 14.0f) { // away from the ends, where the hull rests on an edge
            CHECK(t.grounded);
            CHECK(t.position.y == doctest::Approx((t.position.z - 4.0f) * 0.25f).epsilon(0.02));
        }
    }
    CHECK(t.position.z > 16.0f);
    CHECK(t.position.y == doctest::Approx(3.0f));
    CHECK(t.grounded);

    // Back down (reversing is slower): on the ground every tick, no hops.
    for (int i = 0; i < 180; ++i) {
        drive(world, id, -1.0f, 0.0f);
        CHECK(t.grounded);
    }
    CHECK(t.position.z < 2.0f);
    CHECK(t.position.y == 0.0f);
}

TEST_CASE("Too steep, or from the side, a ramp is a wall")
{
    // 45 degrees (steeper than movement.maxSlope).
    {
        World world(defs(), makeMap(Json::array({ramp({0, 0, 10}, {8, 6, 6})})));
        CHECK_FALSE(world.walkable(world.solids()[0].shape));
        const std::uint32_t id = place(world, {0, 0, -5}, 0);
        for (int i = 0; i < 90; ++i)
            drive(world, id, 1.0f, 0.0f);
        const Tank& t = *world.findTank(id);
        CHECK(t.position.y == 0.0f);
        CHECK(t.position.z < 7.0f - t.chassis->collisionRadius + 0.01f);
    }
    // The tall side of a gentle ramp, near its high end.
    {
        World world(defs(), makeMap(Json::array({ramp({0, 0, 10}, {8, 3, 12})})));
        CHECK(world.walkable(world.solids()[0].shape));
        const std::uint32_t id = place(world, {-15, 0, 15}, 90);
        for (int i = 0; i < 90; ++i)
            drive(world, id, 1.0f, 90.0f);
        const Tank& t = *world.findTank(id);
        CHECK(t.position.y == 0.0f);
        CHECK(t.position.x < -4.0f - t.chassis->collisionRadius + 0.01f);
    }
}

TEST_CASE("Tanks slide round a cylinder")
{
    World world(defs(), makeMap(Json::array({cylinder({0, 0, 10}, 2.0f, 4.0f)})));
    const std::uint32_t id = place(world, {0.8f, 0, -5}, 0);
    const Tank& t = *world.findTank(id);
    const float reach = 2.0f + t.chassis->collisionRadius;
    for (int i = 0; i < 180; ++i) {
        drive(world, id, 1.0f, 0.0f);
        CHECK(glm::distance(glm::vec2(t.position.x, t.position.z), glm::vec2(0, 10)) >= reach - 0.02f);
    }
    CHECK(t.position.z > 14.0f); // got past it
}

TEST_CASE("Shots and sight through the grid match testing every shape")
{
    // Random boxes, ramps and cylinders; random rays, some long, some starting
    // outside the map. The grid must find exactly what a full scan finds.
    std::mt19937 rng(1234);
    std::uniform_real_distribution<float> pos(-150.0f, 150.0f), size(0.5f, 12.0f), yaw(-180.0f, 180.0f),
        height(0.0f, 10.0f);
    Json entities = Json::array();
    for (int i = 0; i < 300; ++i) {
        const glm::vec3 p{pos(rng), i % 7 == 0 ? height(rng) : 0.0f, pos(rng)};
        switch (i % 3) {
        case 0: entities.push_back(box(p, {size(rng), size(rng), size(rng)}, yaw(rng))); break;
        case 1: entities.push_back(ramp(p, {size(rng), size(rng), size(rng)}, yaw(rng))); break;
        default: entities.push_back(cylinder(p, size(rng) * 0.5f, size(rng))); break;
        }
    }
    World world(defs(), makeMap(entities, {300, 300}));

    auto bruteForce = [&](const glm::vec3& origin, const glm::vec3& end) {
        float best = 1.0f;
        if (end.y < 0.0f && origin.y >= 0.0f)
            best = origin.y / (origin.y - end.y);
        for (const Solid& s : world.solids())
            if (const auto h = sweepSphereShape(origin, end, 0.0f, s.shape); h && h->t < best)
                best = h->t;
        return best;
    };
    std::uniform_real_distribution<float> far(-400.0f, 400.0f), y(0.2f, 15.0f), len(1.0f, 600.0f);
    int hits = 0;
    for (int i = 0; i < 4000; ++i) {
        const glm::vec3 origin{i % 5 == 0 ? far(rng) : pos(rng), y(rng), i % 5 == 0 ? far(rng) : pos(rng)};
        glm::vec3 dir{pos(rng), y(rng) - 7.0f, pos(rng)};
        if (i % 4 == 0)
            dir.y = 0.0f; // flat rays, the commonest kind
        if (glm::length(dir) < 1e-3f)
            continue;
        dir = glm::normalize(dir);
        const float distance = len(rng);
        const glm::vec3 end = origin + dir * distance;
        const float expected = bruteForce(origin, end) * distance;
        CAPTURE(i);
        CHECK(world.raycastStatic(origin, dir, distance) == expected);
        bool clear = true; // line of sight ignores the ground
        for (const Solid& s : world.solids())
            if (const auto h = sweepSphereShape(origin, end, 0.0f, s.shape); h && h->t < 0.98f)
                clear = false;
        CHECK(world.lineOfSight(origin, end) == clear);
        hits += expected < distance;
    }
    MESSAGE(hits, " of 4000 random rays hit something");
    CHECK(hits > 1000);
}

TEST_CASE("Bots drive up a ramp to take a flag on a platform")
{
    Json entities = Json::array({
        ramp({0, 0, 22}, {8, 3, 12}),       // z 16..28, up to...
        box({0, 0, 40}, {16, 3, 24}),       // ...a platform, z 28..52
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 3, 40}}}}, {"flag", {{"team", 1}}}},
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, -60}}}}, {"flag", {{"team", 0}}}},
        {{"id", Guid::generate()},
         {"transform", {{"position", {0, 0, -40}}, {"yaw", 0}}},
         {"spawn", {{"team", 0}, {"radius", 0}}}},
        {{"id", Guid::generate()},
         {"transform", {{"position", {80, 0, 80}}, {"yaw", 180}}},
         {"spawn", {{"team", 1}, {"radius", 0}}}},
    });
    std::string error;
    const auto map = parseMap({{"format", 2}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    game::RoomConfig config;
    config.mode = GameMode::CaptureTheFlag;
    game::ServerRoom room(defs(), *map, config);
    const std::uint32_t bot = room.addBot("medium");
    REQUIRE(bot != 0);
    REQUIRE(room.world().findTank(bot)->team == 0);
    bool taken = false;
    float highest = 0.0f;
    for (int tick = 0; tick < 60 * 20 && !taken; ++tick) {
        room.tick();
        highest = std::max(highest, room.world().findTank(bot)->position.y);
        taken = room.world().carriedFlag(bot) != nullptr;
    }
    INFO("highest the bot got: ", highest, " m");
    CHECK(taken);
}
