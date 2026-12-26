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

namespace
{

constexpr float DT = 1.0f / 60.0f;
constexpr float UPDATE = 0.1f; // seconds per visibility update in these tests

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

Json Wall(glm::vec3 pos, glm::vec3 size)
{
    return {{"id", Guid::Generate()},
            {"transform", {{"position", {pos.x, pos.y, pos.z}}, {"yaw", 0}}},
            {"box", {{"size", {size.x, size.y, size.z}}}}};
}

// 200x200 arena with spawns at z = -60 (team 0) and z = +60 (team 1), flags
// at z = -80 and z = +80, and the given walls.
Map Arena(const Json& walls = Json::array())
{
    Json entities = Json::array({
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, -60}}, {"yaw", 0}}}, {"spawn", {{"team", 0}}}},
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, 60}}, {"yaw", 180}}}, {"spawn", {{"team", 1}}}},
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, -80}}}}, {"flag", {{"team", 0}}}},
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, 80}}}}, {"flag", {{"team", 1}}}},
    });
    for (const auto& w : walls)
    {
        entities.push_back(w);
    }
    std::string error;
    auto map = ParseMap({{"format", 1}, {"name", "arena"}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

Loadout Build(std::string main = "blaster", std::string alt = "", std::string active = "")
{
    return {"medium", std::move(main), std::move(alt), {}, std::move(active)};
}

std::uint32_t Place(World& world, const Loadout& loadout, int team, glm::vec3 pos, float yawDeg = 0.0f)
{
    const std::uint32_t id = world.AddTank(loadout, team);
    REQUIRE(id != 0);
    world.SetTankState(id, pos, glm::radians(yawDeg));
    TankInput idle;
    idle.aimYaw = glm::radians(yawDeg);
    world.SetInput(id, idle);
    return id;
}

std::vector<SimEvent> Run(World& world, int ticks)
{
    std::vector<SimEvent> all;
    for (int i = 0; i < ticks; ++i)
    {
        world.Step(DT);
        all.insert(all.end(), world.Events().begin(), world.Events().end());
    }
    return all;
}

void Hold(World& world, std::uint32_t id, float yawDeg, bool active)
{
    TankInput in;
    in.aimYaw = glm::radians(yawDeg);
    in.active = active;
    world.SetInput(id, in);
}

WorldRules Teams(GameMode mode = GameMode::TEAM_DEATHMATCH)
{
    WorldRules r;
    r.teams = 2;
    r.mode = mode;
    return r;
}

// A tall wall across the middle of the arena (x -20..20, z -1..1).
const Json TALL_WALL = Json::array({Wall({0, 0, 0}, {40, 8, 2})});

} // namespace

TEST_CASE("Walls hide enemies; the grace period keeps them briefly")
{
    World world(GetDefs(), Arena(TALL_WALL), Teams());
    const std::uint32_t viewer = Place(world, Build(), 0, {0, 0, -20});
    const std::uint32_t enemy = Place(world, Build(), 1, {0, 0, 20}, 180);
    const std::uint32_t mate = Place(world, Build(), 0, {0, 0, -60});
    Run(world, 2);

    Visibility vis;
    vis.Update(world, {}, UPDATE);
    CHECK_FALSE(vis.Visible(viewer, enemy));
    CHECK(vis.Contact(viewer, enemy) == 0);
    CHECK(vis.Visible(viewer, viewer));
    CHECK(vis.Visible(viewer, mate)); // teammates are always known
    CHECK(vis.Contact(viewer, mate) == CONTACT_TEAMMATE);
    CHECK_FALSE(vis.Visible(viewer, 999));

    world.SetTankState(enemy, {60, 0, 20}, glm::pi<float>()); // out from behind the wall
    vis.Update(world, {}, UPDATE);
    CHECK(vis.Visible(viewer, enemy));
    CHECK(vis.Visible(enemy, viewer));
    CHECK((vis.Contact(viewer, enemy) & CONTACT_SEEN) != 0);

    world.SetTankState(enemy, {0, 0, 20}, glm::pi<float>()); // back into cover
    vis.Update(world, {}, UPDATE);
    CHECK(vis.Visible(viewer, enemy)); // still within the grace period
    for (int i = 0; i < 4; ++i)
    {
        vis.Update(world, {}, UPDATE);
    }
    CHECK_FALSE(vis.Visible(viewer, enemy));
    CHECK(vis.Radar(viewer).size() == 1); // just the teammate
}

TEST_CASE("The third-person camera sees over a low wall that hides the turret")
{
    // The wall sits just in front of the viewer, higher than its turret.
    for (const float height : {2.5f, 8.0f})
    {
        World world(GetDefs(), Arena(Json::array({Wall({0, 0, -15}, {40, height, 2})})), Teams());
        const std::uint32_t viewer = Place(world, Build(), 0, {0, 0, -19});
        const std::uint32_t enemy = Place(world, Build(), 1, {0, 0, 20}, 180);
        Run(world, 2);
        const Tank& v = *world.FindTank(viewer);
        REQUIRE(v.TurretPivot().y < height);
        Visibility vis;
        vis.Update(world, {}, UPDATE);
        CAPTURE(height);
        CHECK(vis.Visible(viewer, enemy) == (height < 5.0f));
    }
}

TEST_CASE("Teammates spot for each other; jamming hides the spotted")
{
    for (const bool jam : {false, true})
    {
        CAPTURE(jam);
        World world(GetDefs(), Arena(TALL_WALL), Teams());
        const std::uint32_t blind = Place(world, Build(), 0, {0, 0, -60});    // behind the wall
        const std::uint32_t spotter = Place(world, Build(), 0, {60, 0, -20}); // around the side
        const std::uint32_t enemy = Place(world, Build("blaster", "", jam ? "jamming" : ""), 1, {0, 0, 20}, 180);
        Hold(world, enemy, 180, jam);
        Run(world, 2);
        CHECK(world.FindTank(enemy)->EffectOn(AccessoryEffect::JAMMING) == jam);

        Visibility vis;
        vis.Update(world, {}, UPDATE);
        CHECK(vis.Visible(spotter, enemy)); // seen directly, jammer or not
        CHECK((vis.Contact(spotter, enemy) & CONTACT_SEEN) != 0);
        CHECK_FALSE(vis.Visible(blind, enemy)); // on radar at most, never drawn
        CHECK(vis.Contact(blind, enemy) == (jam ? 0 : CONTACT_SPOTTED));
    }
}

TEST_CASE("Enhanced Sensors see through walls unless the target jams")
{
    for (const bool jam : {false, true})
    {
        CAPTURE(jam);
        World world(GetDefs(), Arena(TALL_WALL), Teams());
        const std::uint32_t viewer = Place(world, Build("blaster", "", "sensors"), 0, {0, 0, -60});
        const std::uint32_t enemy = Place(world, Build("blaster", "", jam ? "jamming" : ""), 1, {0, 0, 20}, 180);
        const std::uint32_t far = Place(world, Build(), 1, {0, 0, 95}, 180); // beyond the sensor radius
        Hold(world, viewer, 0, true);
        Hold(world, enemy, 180, jam);
        Run(world, 2);
        REQUIRE(world.FindTank(viewer)->EffectOn(AccessoryEffect::SENSORS));

        Visibility vis;
        vis.Update(world, {}, UPDATE);
        CHECK_FALSE(vis.Visible(viewer, enemy));
        CHECK(vis.Contact(viewer, enemy) == (jam ? 0 : CONTACT_SENSED));
        CHECK(vis.Contact(viewer, far) == 0);
    }
}

TEST_CASE("Marks, flag carriers and shots put hidden enemies on radar")
{
    World world(GetDefs(), Arena(TALL_WALL), Teams(GameMode::CAPTURE_THE_FLAG));
    const std::uint32_t viewer = Place(world, Build(), 0, {-5, 0, -40});
    const std::uint32_t designator = Place(world, Build("blaster", "designator"), 0, {60, 0, -20});
    const std::uint32_t enemy = Place(world, Build(), 1, {0, 0, 20}, 180);
    const std::uint32_t raider = Place(world, Build(), 1, {0, 0, -80}, 180); // on team 0's flag
    Run(world, 2);
    REQUIRE(world.CarriedFlag(raider));

    Visibility vis;
    vis.Update(world, {}, UPDATE);
    CHECK(vis.Contact(viewer, enemy) == CONTACT_SPOTTED);
    CHECK((vis.Contact(viewer, raider) & CONTACT_CARRIER) != 0);
    CHECK((vis.Contact(enemy, raider) & CONTACT_CARRIER) == 0); // a teammate, not a carrier contact
    CHECK(vis.Contact(enemy, raider) == CONTACT_TEAMMATE);

    // Marked: the designator tags the enemy, then drives back behind the wall.
    const Tank& d = *world.FindTank(designator);
    const glm::vec3 to = world.FindTank(enemy)->Hitbox().Center() - d.TurretPivot();
    TankInput aim;
    aim.aimYaw = std::atan2(to.x, to.z);
    aim.aimPitch = std::atan2(to.y, std::sqrt(to.x * to.x + to.z * to.z));
    aim.fireAlt = true;
    world.SetInput(designator, aim);
    Run(world, 30);
    REQUIRE(world.FindTank(enemy)->markedTimer > 0.0f);
    world.SetTankState(designator, {0, 0, -60}, 0.0f);
    world.SetInput(designator, {});
    Run(world, 1);
    for (int i = 0; i < 5; ++i)
    {
        vis.Update(world, {}, UPDATE);
    }
    CHECK(vis.Contact(viewer, enemy) == CONTACT_MARKED);
    CHECK_FALSE(vis.Visible(viewer, enemy));

    // Fired: a shot reveals the shooter for a couple of seconds.
    TankInput fire;
    fire.aimYaw = glm::pi<float>();
    fire.fire = true;
    world.SetInput(raider, fire);
    const auto events = Run(world, 1);
    world.SetInput(raider, {});
    vis.Update(world, events, UPDATE);
    CHECK(vis.Revealed(raider));
    CHECK((vis.Contact(viewer, raider) & CONTACT_FIRED) != 0);
    for (int i = 0; i < 25; ++i)
    {
        vis.Update(world, {}, UPDATE);
    }
    CHECK_FALSE(vis.Revealed(raider));
    CHECK((vis.Contact(viewer, raider) & CONTACT_FIRED) == 0);
}

TEST_CASE("Free-for-all: everyone else is an enemy")
{
    WorldRules ffa;
    ffa.teams = 1;
    ffa.mode = GameMode::FREE_FOR_ALL;
    World world(GetDefs(), Arena(TALL_WALL), ffa);
    const std::uint32_t a = Place(world, Build(), 0, {0, 0, -20});
    const std::uint32_t b = Place(world, Build(), 0, {60, 0, 20}, 180);
    const std::uint32_t c = Place(world, Build(), 0, {0, 0, 20}, 180);
    Run(world, 2);
    Visibility vis;
    vis.Update(world, {}, UPDATE);
    CHECK(vis.Contact(a, b) == CONTACT_SEEN);
    CHECK_FALSE(vis.Visible(a, c));
    CHECK(vis.Contact(a, c) == 0); // b sees c, but b is not a's teammate
}

TEST_CASE("Shots are heard within range")
{
    CHECK(HearsShot({0, 0, 0}, {0, 0, SHOT_HEARING_RANGE - 1.0f}));
    CHECK_FALSE(HearsShot({0, 0, 0}, {0, 0, SHOT_HEARING_RANGE + 1.0f}));
}

TEST_CASE("A tank whose corner shows past cover is seen")
{
    // A tall wall from x = -20 to x = 0 across z = 0; the viewer looks past its end at x = 0.
    World world(GetDefs(), Arena(Json::array({Wall({-10, 0, 0}, {20, 8, 2})})), Teams());
    const std::uint32_t viewer = Place(world, Build(), 0, {0, 0, -20});
    // The enemy turned 35 degrees, its gun aimed away from the gap (towards -x).
    const float hullYaw = glm::radians(35.0f);
    const float away = ForwardFromYaw(glm::half_pi<float>()).x < 0.0f ? glm::half_pi<float>() : -glm::half_pi<float>();
    const std::uint32_t enemy = Place(world, Build(), 1, {0, 0, 10});
    TankInput aim;
    aim.aimYaw = away;
    world.SetInput(enemy, aim);
    world.SetTankState(enemy, {0, 0, 10}, hullYaw);
    Run(world, 120); // the turret turns

    // Where it stands: only the corner that reaches furthest towards +x pokes past the wall's end.
    const Tank* t = world.FindTank(enemy);
    REQUIRE(t);
    const std::vector<glm::vec3> at = SightPoints(*t);
    float corner = -1e9f, rest = -1e9f;
    for (std::size_t i = 0; i < at.size(); ++i)
    {
        (i >= 6 && i < 14 ? corner : rest) = std::max(i >= 6 && i < 14 ? corner : rest, at[i].x);
    }
    REQUIRE(corner - rest > 0.6f); // the corner sticks out further than anything else
    const glm::vec3 start = t->position;
    const float shift = 0.3f - corner; // that corner 0.3 m past the end, everything else behind it
    world.SetTankState(enemy, start + glm::vec3(shift, 0, 0), hullYaw);
    Run(world, 1);

    Visibility vis;
    vis.Update(world, {}, UPDATE);
    CHECK(vis.Visible(viewer, enemy));

    // Fully behind the wall: hidden (once the grace period runs out).
    world.SetTankState(enemy, start + glm::vec3(shift - 3.0f, 0, 0), hullYaw);
    Run(world, 1);
    for (int i = 0; i < 5; ++i)
    {
        vis.Update(world, {}, UPDATE);
    }
    CHECK_FALSE(vis.Visible(viewer, enemy));
}
