// Visibility: who sees whom (line of sight with a grace period) and who is on
// whose radar (team spotting, jamming, sensors, marks, flag carriers, firing).

#include "core/Json.h"
#include "core/Paths.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/Visibility.h"
#include "sim/World.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace tg;
using namespace tg::sim;

namespace {

constexpr float kDt = 1.0f / 60.0f;
constexpr float kUpdate = 0.1f; // seconds per visibility update in these tests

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

Json wall(glm::vec3 pos, glm::vec3 size)
{
    return {{"id", Guid::generate()},
            {"transform", {{"position", {pos.x, pos.y, pos.z}}, {"yaw", 0}}},
            {"box", {{"size", {size.x, size.y, size.z}}}}};
}

// 200x200 arena with spawns at z = -60 (team 0) and z = +60 (team 1), flags
// at z = -80 and z = +80, and the given walls.
Map arena(const Json& walls = Json::array())
{
    Json entities = Json::array({
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, -60}}, {"yaw", 0}}}, {"spawn", {{"team", 0}}}},
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, 60}}, {"yaw", 180}}}, {"spawn", {{"team", 1}}}},
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, -80}}}}, {"flag", {{"team", 0}}}},
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, 80}}}}, {"flag", {{"team", 1}}}},
    });
    for (const auto& w : walls)
        entities.push_back(w);
    std::string error;
    auto map = parseMap({{"format", 1}, {"name", "arena"}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

Loadout build(std::string main = "blaster", std::string alt = "", std::string active = "")
{
    return {"medium", std::move(main), std::move(alt), {}, std::move(active)};
}

std::uint32_t place(World& world, const Loadout& loadout, int team, glm::vec3 pos, float yawDeg = 0.0f)
{
    const std::uint32_t id = world.addTank(loadout, team);
    REQUIRE(id != 0);
    world.setTankState(id, pos, glm::radians(yawDeg));
    TankInput idle;
    idle.aimYaw = glm::radians(yawDeg);
    world.setInput(id, idle);
    return id;
}

std::vector<SimEvent> run(World& world, int ticks)
{
    std::vector<SimEvent> all;
    for (int i = 0; i < ticks; ++i) {
        world.step(kDt);
        all.insert(all.end(), world.events().begin(), world.events().end());
    }
    return all;
}

void hold(World& world, std::uint32_t id, float yawDeg, bool active)
{
    TankInput in;
    in.aimYaw = glm::radians(yawDeg);
    in.active = active;
    world.setInput(id, in);
}

WorldRules teams(GameMode mode = GameMode::TeamDeathmatch)
{
    WorldRules r;
    r.teams = 2;
    r.mode = mode;
    return r;
}

// A tall wall across the middle of the arena (x -20..20, z -1..1).
const Json kTallWall = Json::array({wall({0, 0, 0}, {40, 8, 2})});

} // namespace

TEST_CASE("Walls hide enemies; the grace period keeps them briefly")
{
    World world(defs(), arena(kTallWall), teams());
    const std::uint32_t viewer = place(world, build(), 0, {0, 0, -20});
    const std::uint32_t enemy = place(world, build(), 1, {0, 0, 20}, 180);
    const std::uint32_t mate = place(world, build(), 0, {0, 0, -60});
    run(world, 2);

    Visibility vis;
    vis.update(world, {}, kUpdate);
    CHECK_FALSE(vis.visible(viewer, enemy));
    CHECK(vis.contact(viewer, enemy) == 0);
    CHECK(vis.visible(viewer, viewer));
    CHECK(vis.visible(viewer, mate)); // teammates are always known
    CHECK(vis.contact(viewer, mate) == kContactTeammate);
    CHECK_FALSE(vis.visible(viewer, 999));

    world.setTankState(enemy, {60, 0, 20}, glm::pi<float>()); // out from behind the wall
    vis.update(world, {}, kUpdate);
    CHECK(vis.visible(viewer, enemy));
    CHECK(vis.visible(enemy, viewer));
    CHECK((vis.contact(viewer, enemy) & kContactSeen) != 0);

    world.setTankState(enemy, {0, 0, 20}, glm::pi<float>()); // back into cover
    vis.update(world, {}, kUpdate);
    CHECK(vis.visible(viewer, enemy)); // still within the grace period
    for (int i = 0; i < 4; ++i)
        vis.update(world, {}, kUpdate);
    CHECK_FALSE(vis.visible(viewer, enemy));
    CHECK(vis.radar(viewer).size() == 1); // just the teammate
}

TEST_CASE("The third-person camera sees over a low wall that hides the turret")
{
    // The wall sits just in front of the viewer, higher than its turret.
    for (const float height : {2.5f, 8.0f}) {
        World world(defs(), arena(Json::array({wall({0, 0, -15}, {40, height, 2})})), teams());
        const std::uint32_t viewer = place(world, build(), 0, {0, 0, -19});
        const std::uint32_t enemy = place(world, build(), 1, {0, 0, 20}, 180);
        run(world, 2);
        const Tank& v = *world.findTank(viewer);
        REQUIRE(v.turretPivot().y < height);
        Visibility vis;
        vis.update(world, {}, kUpdate);
        CAPTURE(height);
        CHECK(vis.visible(viewer, enemy) == (height < 5.0f));
    }
}

TEST_CASE("Teammates spot for each other; jamming hides the spotted")
{
    for (const bool jam : {false, true}) {
        CAPTURE(jam);
        World world(defs(), arena(kTallWall), teams());
        const std::uint32_t blind = place(world, build(), 0, {0, 0, -60});   // behind the wall
        const std::uint32_t spotter = place(world, build(), 0, {60, 0, -20}); // around the side
        const std::uint32_t enemy = place(world, build("blaster", "", jam ? "jamming" : ""), 1, {0, 0, 20}, 180);
        hold(world, enemy, 180, jam);
        run(world, 2);
        CHECK(world.findTank(enemy)->effectOn(AccessoryEffect::Jamming) == jam);

        Visibility vis;
        vis.update(world, {}, kUpdate);
        CHECK(vis.visible(spotter, enemy)); // seen directly, jammer or not
        CHECK((vis.contact(spotter, enemy) & kContactSeen) != 0);
        CHECK_FALSE(vis.visible(blind, enemy)); // on radar at most, never drawn
        CHECK(vis.contact(blind, enemy) == (jam ? 0 : kContactSpotted));
    }
}

TEST_CASE("Enhanced Sensors see through walls unless the target jams")
{
    for (const bool jam : {false, true}) {
        CAPTURE(jam);
        World world(defs(), arena(kTallWall), teams());
        const std::uint32_t viewer = place(world, build("blaster", "", "sensors"), 0, {0, 0, -60});
        const std::uint32_t enemy = place(world, build("blaster", "", jam ? "jamming" : ""), 1, {0, 0, 20}, 180);
        const std::uint32_t far = place(world, build(), 1, {0, 0, 95}, 180); // beyond the sensor radius
        hold(world, viewer, 0, true);
        hold(world, enemy, 180, jam);
        run(world, 2);
        REQUIRE(world.findTank(viewer)->effectOn(AccessoryEffect::Sensors));

        Visibility vis;
        vis.update(world, {}, kUpdate);
        CHECK_FALSE(vis.visible(viewer, enemy));
        CHECK(vis.contact(viewer, enemy) == (jam ? 0 : kContactSensed));
        CHECK(vis.contact(viewer, far) == 0);
    }
}

TEST_CASE("Marks, flag carriers and shots put hidden enemies on radar")
{
    World world(defs(), arena(kTallWall), teams(GameMode::CaptureTheFlag));
    const std::uint32_t viewer = place(world, build(), 0, {-5, 0, -40});
    const std::uint32_t designator = place(world, build("blaster", "designator"), 0, {60, 0, -20});
    const std::uint32_t enemy = place(world, build(), 1, {0, 0, 20}, 180);
    const std::uint32_t raider = place(world, build(), 1, {0, 0, -80}, 180); // on team 0's flag
    run(world, 2);
    REQUIRE(world.carriedFlag(raider));

    Visibility vis;
    vis.update(world, {}, kUpdate);
    CHECK(vis.contact(viewer, enemy) == kContactSpotted);
    CHECK((vis.contact(viewer, raider) & kContactCarrier) != 0);
    CHECK((vis.contact(enemy, raider) & kContactCarrier) == 0); // a teammate, not a carrier contact
    CHECK(vis.contact(enemy, raider) == kContactTeammate);

    // Marked: the designator tags the enemy, then drives back behind the wall.
    const Tank& d = *world.findTank(designator);
    const glm::vec3 to = world.findTank(enemy)->hitbox().center() - d.turretPivot();
    TankInput aim;
    aim.aimYaw = std::atan2(to.x, to.z);
    aim.aimPitch = std::atan2(to.y, std::sqrt(to.x * to.x + to.z * to.z));
    aim.fireAlt = true;
    world.setInput(designator, aim);
    run(world, 30);
    REQUIRE(world.findTank(enemy)->markedTimer > 0.0f);
    world.setTankState(designator, {0, 0, -60}, 0.0f);
    world.setInput(designator, {});
    run(world, 1);
    for (int i = 0; i < 5; ++i)
        vis.update(world, {}, kUpdate);
    CHECK(vis.contact(viewer, enemy) == kContactMarked);
    CHECK_FALSE(vis.visible(viewer, enemy));

    // Fired: a shot reveals the shooter for a couple of seconds.
    TankInput fire;
    fire.aimYaw = glm::pi<float>();
    fire.fire = true;
    world.setInput(raider, fire);
    const auto events = run(world, 1);
    world.setInput(raider, {});
    vis.update(world, events, kUpdate);
    CHECK(vis.revealed(raider));
    CHECK((vis.contact(viewer, raider) & kContactFired) != 0);
    for (int i = 0; i < 25; ++i)
        vis.update(world, {}, kUpdate);
    CHECK_FALSE(vis.revealed(raider));
    CHECK((vis.contact(viewer, raider) & kContactFired) == 0);
}

TEST_CASE("Free-for-all: everyone else is an enemy")
{
    WorldRules ffa;
    ffa.teams = 1;
    ffa.mode = GameMode::FreeForAll;
    World world(defs(), arena(kTallWall), ffa);
    const std::uint32_t a = place(world, build(), 0, {0, 0, -20});
    const std::uint32_t b = place(world, build(), 0, {60, 0, 20}, 180);
    const std::uint32_t c = place(world, build(), 0, {0, 0, 20}, 180);
    run(world, 2);
    Visibility vis;
    vis.update(world, {}, kUpdate);
    CHECK(vis.contact(a, b) == kContactSeen);
    CHECK_FALSE(vis.visible(a, c));
    CHECK(vis.contact(a, c) == 0); // b sees c, but b is not a's teammate
}

TEST_CASE("Shots are heard within range")
{
    CHECK(hearsShot({0, 0, 0}, {0, 0, kShotHearingRange - 1.0f}));
    CHECK_FALSE(hearsShot({0, 0, 0}, {0, 0, kShotHearingRange + 1.0f}));
}

TEST_CASE("A tank whose corner shows past cover is seen")
{
    // A tall wall from x = -20 to x = 0 across z = 0; the viewer looks past its end at x = 0.
    World world(defs(), arena(Json::array({wall({-10, 0, 0}, {20, 8, 2})})), teams());
    const std::uint32_t viewer = place(world, build(), 0, {0, 0, -20});
    // The enemy turned 35 degrees, its gun aimed away from the gap (towards -x).
    const float hullYaw = glm::radians(35.0f);
    const float away = forwardFromYaw(glm::half_pi<float>()).x < 0.0f ? glm::half_pi<float>() : -glm::half_pi<float>();
    const std::uint32_t enemy = place(world, build(), 1, {0, 0, 10});
    TankInput aim;
    aim.aimYaw = away;
    world.setInput(enemy, aim);
    world.setTankState(enemy, {0, 0, 10}, hullYaw);
    run(world, 120); // the turret turns

    // Where it stands: only the corner that reaches furthest towards +x pokes past the wall's end.
    const Tank* t = world.findTank(enemy);
    REQUIRE(t);
    const std::vector<glm::vec3> at = sightPoints(*t);
    float corner = -1e9f, rest = -1e9f;
    for (std::size_t i = 0; i < at.size(); ++i)
        (i >= 6 && i < 14 ? corner : rest) = std::max(i >= 6 && i < 14 ? corner : rest, at[i].x);
    REQUIRE(corner - rest > 0.6f); // the corner sticks out further than anything else
    const glm::vec3 start = t->position;
    const float shift = 0.3f - corner; // that corner 0.3 m past the end, everything else behind it
    world.setTankState(enemy, start + glm::vec3(shift, 0, 0), hullYaw);
    run(world, 1);

    Visibility vis;
    vis.update(world, {}, kUpdate);
    CHECK(vis.visible(viewer, enemy));

    // Fully behind the wall: hidden (once the grace period runs out).
    world.setTankState(enemy, start + glm::vec3(shift - 3.0f, 0, 0), hullYaw);
    run(world, 1);
    for (int i = 0; i < 5; ++i)
        vis.update(world, {}, kUpdate);
    CHECK_FALSE(vis.visible(viewer, enemy));
}
