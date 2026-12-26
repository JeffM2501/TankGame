// Modular combat: loadout rules, the weapon/effect framework, accessories,
// pickups and drops.

#include "core/Json.h"
#include "core/Paths.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/World.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <cmath>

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

// 200x200 open arena: team 0 spawns at z = -60, team 1 at z = +60.
Map arena(const Json& extras = Json::array())
{
    Json entities = Json::array({
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, -60}}, {"yaw", 0}}}, {"spawn", {{"team", 0}}}},
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, 60}}, {"yaw", 180}}}, {"spawn", {{"team", 1}}}},
    });
    for (const auto& e : extras)
        entities.push_back(e);
    std::string error;
    auto map = parseMap({{"format", 1}, {"name", "arena"}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

Json wall(glm::vec3 pos, glm::vec3 size)
{
    return {{"id", Guid::generate()},
            {"transform", {{"position", {pos.x, pos.y, pos.z}}, {"yaw", 0}}},
            {"box", {{"size", {size.x, size.y, size.z}}}}};
}

Loadout build(std::string chassis, std::string main, std::string alt = "", std::vector<std::string> passives = {},
              std::string active = "")
{
    return {std::move(chassis), std::move(main), std::move(alt), std::move(passives), std::move(active)};
}

// Adds a tank and puts it at `pos` facing `yawDeg`, settled on the ground.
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

// Input aiming the turret at a world point (the muzzle lies on the pivot ray).
TankInput aimAt(const World& world, std::uint32_t id, const glm::vec3& point)
{
    const Tank& t = *world.findTank(id);
    const glm::vec3 to = point - t.turretPivot();
    TankInput in;
    in.aimYaw = std::atan2(to.x, to.z);
    in.aimPitch = std::atan2(to.y, std::sqrt(to.x * to.x + to.z * to.z));
    return in;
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

int count(const std::vector<SimEvent>& events, SimEvent::Type type, std::uint32_t a = 0)
{
    int n = 0;
    for (const SimEvent& e : events)
        n += e.type == type && (a == 0 || e.a == a);
    return n;
}

const Tank& tank(const World& world, std::uint32_t id)
{
    return *world.findTank(id);
}

// Fires one shot of `slot` at a point, then lets things play out.
std::vector<SimEvent> shoot(World& world, std::uint32_t id, const glm::vec3& at, int slot = 0, int settle = 60)
{
    TankInput in = aimAt(world, id, at);
    (slot == 0 ? in.fire : in.fireAlt) = true;
    world.setInput(id, in);
    auto events = run(world, 1);
    in.fire = in.fireAlt = false;
    world.setInput(id, in);
    auto later = run(world, settle);
    events.insert(events.end(), later.begin(), later.end());
    return events;
}

} // namespace

TEST_CASE("Arsenal and accessories match the design doc")
{
    const Defs& d = defs();
    CHECK(d.weapons.size() == 15);
    CHECK(d.accessories.size() == 13);
    CHECK(d.weaponList.size() == 15);
    for (std::size_t i = 0; i < d.weaponList.size(); ++i)
        CHECK(d.weaponList[i]->index == i);

    // Spot checks of the compatibility table and costs.
    CHECK_FALSE(d.findWeapon("laser")->slots.contains("light"));
    CHECK(d.findWeapon("mortar")->slots.size() == 1);
    CHECK(d.findWeapon("mortar")->slots.at("heavy") == WeaponSlot::Main);
    CHECK(d.findWeapon("blaster")->slots.at("heavy") == WeaponSlot::Alt);
    CHECK(d.findWeapon("rockets")->specialAmmo == 25);
    CHECK(d.findWeapon("chaingun")->chargeCost == 5.0f);
    // The guns throw out shell casings: the cannon a big one, the shotgun a
    // red one. A laser or a rocket launcher throws none.
    CHECK(d.findWeapon("machinegun")->casingSize > 0.0f);
    CHECK(d.findWeapon("chaingun")->casingSize > 0.0f);
    CHECK(d.findWeapon("cannon")->casingSize > d.findWeapon("chaingun")->casingSize * 2.0f);
    const WeaponDef& shotgun = *d.findWeapon("shotgun");
    CHECK(shotgun.casingSize > 0.0f);
    CHECK(shotgun.casingColor.r > shotgun.casingColor.g * 3.0f);
    CHECK_FALSE(shotgun.casingMetal); // red plastic
    CHECK(d.findWeapon("cannon")->casingMetal); // shiny brass
    CHECK(d.findWeapon("laser")->casingSize == 0.0f);
    CHECK(d.findWeapon("rockets")->casingSize == 0.0f);
    CHECK(d.findAccessory("shieldprojector")->drain == 25.0f);
    CHECK(d.findAccessory("droneturret")->activationCost == 50.0f);

    // Every shipped build is legal.
    CHECK(d.presets.size() == 4);
    CHECK(d.presets.at("sniper").loadout.alt == "grenade");
    for (const auto& [id, preset] : d.presets)
        CHECK_MESSAGE(validateLoadout(d, preset.loadout).empty(), id);
    for (const auto& [id, chassis] : d.chassis)
        CHECK_MESSAGE(validateLoadout(d, d.defaultLoadout(id)).empty(), id);
}

TEST_CASE("Loadout validation enforces slot rules")
{
    const Defs& d = defs();
    CHECK(validateLoadout(d, build("medium", "laser", "grenade", {"generator"}, "zoom")).empty());
    CHECK_FALSE(validateLoadout(d, build("light", "laser")).empty());              // not on light
    CHECK_FALSE(validateLoadout(d, build("medium", "grenade")).empty());           // alternate-only
    CHECK_FALSE(validateLoadout(d, build("medium", "blaster", "laser")).empty());  // main-only
    CHECK_FALSE(validateLoadout(d, build("hover", "blaster")).empty());
    CHECK_FALSE(validateLoadout(d, build("medium", "")).empty());
    CHECK_FALSE(validateLoadout(d, build("medium", "blaster", "", {"turbo"})).empty()); // active as passive
    CHECK_FALSE(validateLoadout(d, build("medium", "blaster", "", {}, "armor")).empty()); // passive as active
    CHECK_FALSE(validateLoadout(d, build("heavy", "cannon", "", {"armor", "armor"})).empty());

    // Light: one flex slot, passive or active, not both.
    CHECK(validateLoadout(d, build("light", "blaster", "", {"motors"})).empty());
    CHECK(validateLoadout(d, build("light", "blaster", "", {}, "turbo")).empty());
    CHECK_FALSE(validateLoadout(d, build("light", "blaster", "", {"motors"}, "turbo")).empty());
    // Medium: 1 + 1. Heavy: 2 + 1.
    CHECK_FALSE(validateLoadout(d, build("medium", "blaster", "", {"armor", "motors"})).empty());
    CHECK(validateLoadout(d, build("heavy", "cannon", "", {"armor", "motors"}, "turbo")).empty());
    CHECK_FALSE(validateLoadout(d, build("heavy", "cannon", "", {"armor", "motors", "generator"})).empty());
}

TEST_CASE("Passive accessories change derived stats")
{
    Tank t;
    REQUIRE(applyLoadout(defs(), build("heavy", "mortar", "rockets", {"armor", "ammorack"}), t));
    CHECK(t.stats.maxHitPoints == doctest::Approx(150.0f * 1.3f));
    CHECK(t.stats.maxAmmo[0] == 20);
    CHECK(t.stats.maxAmmo[1] == 50);
    REQUIRE(applyLoadout(defs(), build("medium", "blaster", "", {"capacitor"}), t));
    CHECK(t.stats.capacitor == doctest::Approx(150.0f));
    CHECK(t.stats.maxAmmo[0] == 0);
    REQUIRE(applyLoadout(defs(), build("medium", "blaster", "", {"scavenger"}), t));
    CHECK(t.stats.pickupRadius == doctest::Approx(defs().pickups.radius * 2.5f));
    CHECK_FALSE(applyLoadout(defs(), build("medium", "nope"), t));
}

TEST_CASE("Laser hits instantly; Directional Shield blocks its frontal arc")
{
    World world(defs(), arena());
    const auto shooter = place(world, build("medium", "laser"), 0, {0, 0, -15});
    // The victim faces the shooter.
    const auto victim = place(world, build("medium", "blaster", "dirshield"), 1, {0, 0, 0}, 180.0f);
    run(world, 5);

    auto events = shoot(world, shooter, tank(world, victim).hitbox().center(), 0, 1);
    CHECK(count(events, SimEvent::Type::Beam, shooter) == 1);
    CHECK(tank(world, victim).hitPoints == doctest::Approx(100.0f - 45.0f));

    // Shield raised towards the shooter: blocked.
    TankInput shield;
    shield.aimYaw = glm::pi<float>();
    shield.fireAlt = true;
    world.setInput(victim, shield);
    run(world, 70); // laser cooldown
    CHECK(tank(world, victim).shieldUp);
    events = shoot(world, shooter, tank(world, victim).hitbox().center(), 0, 1);
    CHECK(count(events, SimEvent::Type::ShieldBlocked, victim) == 1);
    CHECK(tank(world, victim).hitPoints == doctest::Approx(55.0f));

    // Shield turned away: the hit lands.
    shield.aimYaw = 0.0f;
    world.setInput(victim, shield);
    run(world, 70);
    events = shoot(world, shooter, tank(world, victim).hitbox().center(), 0, 1);
    CHECK(count(events, SimEvent::Type::ShieldBlocked) == 0);
    CHECK(tank(world, victim).hitPoints == doctest::Approx(10.0f));
}

TEST_CASE("Shield Projector blocks everything while it drains charge")
{
    World world(defs(), arena());
    const auto shooter = place(world, build("medium", "laser"), 0, {0, 0, -15});
    const auto victim = place(world, build("medium", "blaster", "", {}, "shieldprojector"), 1, {0, 0, 0});
    TankInput hold;
    hold.active = true;
    world.setInput(victim, hold);
    run(world, 30);
    CHECK(tank(world, victim).activeOn);
    // 25 J/s drain against 15 J/s recharge.
    CHECK(tank(world, victim).charge == doctest::Approx(100.0f - 10.0f * 0.5f).epsilon(0.02));

    const auto events = shoot(world, shooter, tank(world, victim).hitbox().center(), 0, 1);
    CHECK(count(events, SimEvent::Type::ShieldBlocked, victim) == 1);
    CHECK(tank(world, victim).hitPoints == 100.0f);
}

TEST_CASE("Splash damage falls off with distance and walls block it")
{
    {
        World world(defs(), arena());
        const auto shooter = place(world, build("medium", "cannon"), 0, {0, 0, -15});
        const auto victim = place(world, build("medium", "blaster"), 1, {0, 0, 0});
        run(world, 5);
        // Shell into the ground 0.9 m in front of the victim's hull.
        const auto events = shoot(world, shooter, {0, 0, -3.0f});
        CHECK(count(events, SimEvent::Type::Explosion) == 1);
        const float hp = tank(world, victim).hitPoints;
        CHECK(hp < 100.0f);
        CHECK(hp > 100.0f - 15.0f); // partial splash only
    }
    {
        World world(defs(), arena(Json::array({wall({0, 0, -2.6f}, {6, 3, 0.2f})})));
        const auto shooter = place(world, build("medium", "cannon"), 0, {0, 0, -15});
        const auto victim = place(world, build("medium", "blaster"), 1, {0, 0, 0});
        run(world, 5);
        const auto events = shoot(world, shooter, {0, 1.0f, -2.6f});
        CHECK(count(events, SimEvent::Type::Explosion) == 1);
        CHECK(tank(world, victim).hitPoints == 100.0f);
    }
}

TEST_CASE("Grenades arc under gravity and burst on their fuse")
{
    World world(defs(), arena());
    const auto shooter = place(world, build("light", "blaster", "grenade"), 0, {0, 0, 0});
    run(world, 5);
    TankInput in;
    in.aimPitch = glm::radians(20.0f);
    in.fireAlt = true;
    world.setInput(shooter, in);
    run(world, 1);
    REQUIRE(world.projectiles().size() == 1);
    const float vy0 = world.projectiles()[0].velocity.y;
    in.fireAlt = false;
    world.setInput(shooter, in);
    run(world, 10);
    REQUIRE(world.projectiles().size() == 1);
    CHECK(world.projectiles()[0].velocity.y < vy0 - 2.0f);
    const auto events = run(world, 180);
    CHECK(world.projectiles().empty());
    CHECK(count(events, SimEvent::Type::Explosion) == 1);
}

TEST_CASE("The grenade's drop crosshair shows where it really comes down")
{
    float lastRange = 0.0f;
    for (const float pitch : {4.0f, 30.0f}) { // 30: as high as the turret goes
        CAPTURE(pitch);
        World world(defs(), arena());
        const auto shooter = place(world, build("light", "blaster", "grenade"), 0, {0, 0, 0});
        TankInput in;
        in.aimPitch = glm::radians(pitch);
        world.setInput(shooter, in);
        run(world, 60); // the turret settles on the aim

        const WeaponDef& grenade = *defs().findWeapon("grenade");
        const World::LobPrediction lob = world.predictLob(*world.findTank(shooter), grenade);
        REQUIRE(lob.path.size() > 10);
        CHECK(lob.path.front() == world.findTank(shooter)->muzzle());
        // Even at full elevation it comes down before its fuse runs out,
        // and further than a flat shot.
        CHECK_FALSE(lob.burst);
        CHECK(lob.end.y < 0.05f);
        const float range = glm::length(glm::vec2(lob.end.x, lob.end.z));
        CHECK(range > lastRange + 10.0f);
        lastRange = range;

        in.fireAlt = true;
        world.setInput(shooter, in);
        auto events = run(world, 1);
        in.fireAlt = false;
        world.setInput(shooter, in);
        const auto later = run(world, 180);
        events.insert(events.end(), later.begin(), later.end());
        const auto blast = std::find_if(events.begin(), events.end(),
                                        [](const SimEvent& e) { return e.type == SimEvent::Type::Explosion; });
        REQUIRE(blast != events.end());
        CHECK(glm::distance(blast->position, lob.end) < 0.5f);
    }
}

TEST_CASE("Designated targets draw homing missiles; jamming breaks the lock")
{
    // Victim 15 degrees off the shooter's bore: outside the missiles' 12 degree cone.
    auto setup = [](World& world, std::uint32_t& shooter, std::uint32_t& victim, bool jam) {
        shooter = place(world, build("medium", "missiles", "designator"), 0, {0, 0, -30});
        victim = place(world, build("medium", "blaster", "", {}, jam ? "jamming" : ""), 1, {8, 0, 0});
        if (jam) {
            TankInput hold;
            hold.active = true;
            world.setInput(victim, hold);
        }
        run(world, 5);
    };
    const glm::vec3 ahead{0, 1.0f, 0};

    {
        World world(defs(), arena());
        std::uint32_t shooter = 0, victim = 0;
        setup(world, shooter, victim, false);
        shoot(world, shooter, ahead, 0, 120);
        CHECK(tank(world, victim).hitPoints == 100.0f); // no lock: flies straight past

        const auto marked = shoot(world, shooter, tank(world, victim).hitbox().center(), 1, 1);
        CHECK(count(marked, SimEvent::Type::TankMarked, victim) == 1);
        CHECK(tank(world, victim).markedTimer > 0.0f);
        shoot(world, shooter, ahead, 0, 120);
        CHECK(tank(world, victim).hitPoints < 100.0f); // locked on and steered in
    }
    {
        World world(defs(), arena());
        std::uint32_t shooter = 0, victim = 0;
        setup(world, shooter, victim, true);
        CHECK(tank(world, shooter).jammed);
        shoot(world, shooter, tank(world, victim).hitbox().center(), 1, 1);
        TankInput in = aimAt(world, shooter, ahead);
        in.fire = true;
        world.setInput(shooter, in);
        run(world, 1);
        REQUIRE_FALSE(world.projectiles().empty());
        CHECK(world.projectiles().back().homingTarget == 0);
    }
}

TEST_CASE("Repair Beam heals allies; Repair Field heals self and allies")
{
    World world(defs(), arena());
    const auto enemy = place(world, build("medium", "laser"), 1, {0, 0, 20}, 180.0f);
    const auto medic = place(world, build("heavy", "cannon", "repairfield"), 0, {-6, 0, 0});
    const auto healer = place(world, build("medium", "blaster", "repairbeam"), 0, {6, 0, 0});
    const auto ally = place(world, build("medium", "blaster"), 0, {0, 0, 0});
    run(world, 5);

    shoot(world, enemy, tank(world, ally).hitbox().center(), 0, 70);
    shoot(world, enemy, tank(world, medic).hitbox().center(), 0, 1);
    REQUIRE(tank(world, ally).hitPoints == doctest::Approx(55.0f));
    REQUIRE(tank(world, medic).hitPoints == doctest::Approx(105.0f));

    auto events = shoot(world, healer, tank(world, ally).hitbox().center(), 1, 1);
    CHECK(count(events, SimEvent::Type::Healed, ally) == 1);
    CHECK(tank(world, ally).hitPoints == doctest::Approx(80.0f));

    events = shoot(world, medic, {0, 0, 10}, 1, 1); // area: aim doesn't matter
    CHECK(count(events, SimEvent::Type::AreaEffect, medic) == 1);
    CHECK(tank(world, medic).hitPoints == doctest::Approx(135.0f));
    CHECK(tank(world, ally).hitPoints == doctest::Approx(100.0f)); // capped
    CHECK(tank(world, enemy).hitPoints == 100.0f);
}

TEST_CASE("Special ammo runs out and ammo pickups refill it")
{
    World world(defs(), arena());
    const auto id = place(world, build("heavy", "mortar"), 0, {0, 0, 0});
    REQUIRE(tank(world, id).ammo[0] == 10);
    TankInput fire;
    fire.aimPitch = glm::radians(20.0f);
    fire.fire = true;
    world.setInput(id, fire);
    int shots = 0;
    for (int i = 0; i < 60 * 20; ++i) {
        world.step(kDt);
        shots += count(world.events(), SimEvent::Type::ShotFired, id);
    }
    CHECK(shots == 10);
    CHECK(tank(world, id).ammo[0] == 0);

    world.setInput(id, TankInput{});
    world.spawnPickup(PickupType::Ammo, tank(world, id).position);
    const auto events = run(world, 1);
    CHECK(count(events, SimEvent::Type::PickupCollected, id) == 1);
    CHECK(tank(world, id).ammo[0] == 5);
    CHECK(world.pickups().empty());
}

TEST_CASE("Scavenger widens the pickup radius; armor only helps when hurt")
{
    World world(defs(), arena());
    const auto plain = place(world, build("medium", "blaster"), 0, {-30, 0, 0});
    const auto scav = place(world, build("medium", "blaster", "", {"scavenger"}), 0, {30, 0, 0});
    const auto enemy = place(world, build("medium", "laser"), 1, {0, 0, 30}, 180.0f);
    run(world, 5);
    shoot(world, enemy, tank(world, plain).hitbox().center(), 0, 70);
    shoot(world, enemy, tank(world, scav).hitbox().center(), 0, 1);

    world.spawnPickup(PickupType::Armor, tank(world, plain).position + glm::vec3(4, 0, 0));
    world.spawnPickup(PickupType::Armor, tank(world, scav).position + glm::vec3(4, 0, 0));
    run(world, 2);
    CHECK(tank(world, plain).hitPoints == doctest::Approx(55.0f));
    CHECK(tank(world, scav).hitPoints == doctest::Approx(85.0f));
    CHECK(world.pickups().size() == 1);

    // Full health: an armor pickup underneath stays put.
    world.spawnPickup(PickupType::Armor, tank(world, enemy).position);
    run(world, 2);
    CHECK(world.pickups().size() == 2);
}

TEST_CASE("Destroyed tanks drop pickups")
{
    Defs generous = defs();
    generous.pickups.armorDropChance = 1.0f;
    generous.pickups.ammoDropChance = 1.0f;
    World world(generous, arena());
    const auto shooter = place(world, build("medium", "laser"), 0, {0, 0, -15});
    const auto victim = place(world, build("light", "blaster"), 1, {0, 0, 0}); // 50 HP
    run(world, 5);
    shoot(world, shooter, tank(world, victim).hitbox().center(), 0, 70);
    const auto events = shoot(world, shooter, tank(world, victim).hitbox().center(), 0, 1);
    CHECK(count(events, SimEvent::Type::TankDestroyed, victim) == 1);
    CHECK(world.pickups().size() == 2);
    // Drops expire.
    run(world, static_cast<int>(generous.pickups.dropLifetime * 60) + 5);
    CHECK(world.pickups().empty());
}

TEST_CASE("Turbo and Improved Motors raise speed")
{
    World world(defs(), arena());
    const auto plain = place(world, build("light", "blaster"), 0, {-20, 0, 0});
    const auto motors = place(world, build("light", "blaster", "", {"motors"}), 0, {0, 0, 0});
    const auto turbo = place(world, build("light", "blaster", "", {}, "turbo"), 0, {20, 0, 0});
    TankInput go{1.0f};
    world.setInput(plain, go);
    world.setInput(motors, go);
    go.active = true;
    world.setInput(turbo, go);
    run(world, 30);
    CHECK(tank(world, plain).position.z == doctest::Approx(12.5f).epsilon(0.02));
    CHECK(tank(world, motors).position.z == doctest::Approx(15.0f).epsilon(0.02));
    CHECK(tank(world, turbo).position.z == doctest::Approx(20.0f).epsilon(0.02));
}

TEST_CASE("Drone Turret deploys, fights, cools down and expires")
{
    World world(defs(), arena());
    const auto owner = place(world, build("heavy", "cannon", "", {}, "droneturret"), 0, {0, 0, 0});
    const auto enemy = place(world, build("medium", "blaster"), 1, {0, 0, -30});
    run(world, 5);

    TankInput press;
    press.active = true;
    world.setInput(owner, press);
    auto events = run(world, 1);
    CHECK(count(events, SimEvent::Type::DroneDeployed, owner) == 1);
    REQUIRE(world.drones().size() == 1);
    CHECK(tank(world, owner).charge == doctest::Approx(150.0f).epsilon(0.01));
    CHECK(tank(world, owner).activeCooldown > 19.0f);

    // Holding or pressing again during the cooldown does nothing.
    world.setInput(owner, TankInput{});
    run(world, 1);
    world.setInput(owner, press);
    run(world, 1);
    CHECK(world.drones().size() == 1);

    events = run(world, 120);
    CHECK(tank(world, enemy).hitPoints < 100.0f);
    run(world, 60 * 15);
    CHECK(world.drones().empty());
}

TEST_CASE("Loadouts change in the spawn zone or at the next respawn")
{
    World world(defs(), arena());
    const auto enemy = place(world, build("medium", "laser"), 1, {0, 0, 30}, 180.0f);
    const std::uint32_t id = world.addTank(build("light", "blaster"), 0); // spawns in its zone
    run(world, 2);

    CHECK(world.requestLoadout(id, build("medium", "machinegun", "shotgun")) == LoadoutChange::Applied);
    CHECK(tank(world, id).chassis->id == "medium");
    CHECK(tank(world, id).hitPoints == 100.0f);

    world.setTankState(id, {0, 0, 0}, 0.0f);
    run(world, 1);
    CHECK(world.requestLoadout(id, build("light", "blaster")) == LoadoutChange::Pending);
    CHECK(tank(world, id).chassis->id == "medium");
    CHECK(world.requestLoadout(id, build("light", "nope")) == LoadoutChange::Invalid);

    // Two laser hits and a 5 s respawn later, the new build is in place.
    shoot(world, enemy, tank(world, id).hitbox().center(), 0, 70);
    shoot(world, enemy, tank(world, id).hitbox().center(), 0, 70);
    shoot(world, enemy, tank(world, id).hitbox().center(), 0, 1);
    CHECK_FALSE(tank(world, id).alive);
    run(world, 60 * 5 + 5);
    CHECK(tank(world, id).alive);
    CHECK(tank(world, id).chassis->id == "light");
}

TEST_CASE("Friendly fire and free-for-all rules")
{
    auto damageToTeammate = [](WorldRules rules) {
        World world(defs(), arena(), rules);
        const auto a = place(world, build("medium", "laser"), 0, {0, 0, -15});
        const auto b = place(world, build("medium", "blaster"), 0, {0, 0, 0});
        run(world, 5);
        shoot(world, a, tank(world, b).hitbox().center(), 0, 1);
        return 100.0f - tank(world, b).hitPoints;
    };
    CHECK(damageToTeammate({2, false}) == 0.0f);
    CHECK(damageToTeammate({2, true}) == doctest::Approx(45.0f));
    CHECK(damageToTeammate({1, false}) == doctest::Approx(45.0f)); // free-for-all: everyone is an enemy
}

#include "game/LoadoutEditor.h"

TEST_CASE("Loadout editor keeps every build legal")
{
    const Defs& d = defs();
    game::LoadoutEditor ed(d, d.defaultLoadout("medium"));
    REQUIRE(ed.problem().empty());

    // Weapons only appear where the chassis can mount them.
    for (const auto& o : ed.mainOptions())
        CHECK(d.findWeapon(o.id)->slots.at("medium") == WeaponSlot::Main);
    CHECK(ed.altOptions().front().id.empty()); // "None"

    ed.setMain("laser");
    ed.setAlt("grenade");
    CHECK(ed.loadout().main == "laser");
    ed.setMain("grenade"); // alternate-only: ignored
    CHECK(ed.loadout().main == "laser");

    // Light can't carry the laser: switching swaps in its starter main.
    ed.setChassis("light");
    CHECK(ed.problem().empty());
    CHECK(ed.loadout().main == d.defaultLoadout("light").main);
    CHECK(ed.loadout().alt == "grenade");

    // Light has one flex slot: the newest pick takes it.
    ed.setActive("turbo");
    ed.togglePassive("motors");
    CHECK(ed.loadout().passives == std::vector<std::string>{"motors"});
    CHECK(ed.loadout().active.empty());
    ed.setActive("jumpjets");
    CHECK(ed.loadout().passives.empty());
    CHECK(ed.loadout().active == "jumpjets");
    ed.setActive("jumpjets"); // picking it again clears it
    CHECK(ed.loadout().active.empty());

    // Medium: a new passive replaces the old one and leaves the active alone.
    ed.setChassis("medium");
    ed.setActive("zoom");
    ed.togglePassive("generator");
    ed.togglePassive("armor");
    CHECK(ed.loadout().passives == std::vector<std::string>{"armor"});
    CHECK(ed.loadout().active == "zoom");
    CHECK(ed.problem().empty());

    // Heavy: two passives plus an active.
    ed.setChassis("heavy");
    ed.togglePassive("motors");
    CHECK(ed.loadout().passives.size() == 2);
    CHECK(ed.loadout().active == "zoom");
    ed.togglePassive("motors"); // toggles off
    CHECK(ed.loadout().passives == std::vector<std::string>{"armor"});

    // Back down to light keeps only what fits.
    ed.togglePassive("motors");
    ed.setChassis("light");
    CHECK(ed.problem().empty());
    CHECK(ed.loadout().passives.empty());
    CHECK(ed.loadout().active == "zoom");

    REQUIRE(ed.applyPreset("sniper"));
    CHECK(ed.loadout() == d.presets.at("sniper").loadout);
    bool presetSelected = false;
    for (const auto& o : ed.presetOptions())
        presetSelected |= o.id == "sniper" && o.selected;
    CHECK(presetSelected);
    CHECK_FALSE(ed.slotSummary().empty());
    CHECK(game::LoadoutEditor::weaponDetail(*d.findWeapon("rockets")).find("25 rounds") != std::string::npos);
}

TEST_CASE("Changing the loadout is no way to refill in a fight")
{
    World world(defs(), arena());
    const Loadout first = build("medium", "machinegun", "shotgun");
    const Loadout second = build("medium", "blaster", "shotgun");
    const std::uint32_t id = world.addTank(first, 0); // in its spawn zone throughout
    run(world, 2);

    TankInput fire;
    fire.fire = fire.fireAlt = true;
    world.setInput(id, fire);
    run(world, 30);
    world.setInput(id, TankInput{});
    const float charge = tank(world, id).charge;
    const auto ammo = tank(world, id).ammo;
    REQUIRE((charge < tank(world, id).stats.capacitor || ammo != tank(world, id).stats.maxAmmo));

    // Asking for the build it has: granted, and nothing changes.
    CHECK(world.requestLoadout(id, first) == LoadoutChange::Applied);
    CHECK(tank(world, id).charge == charge);
    CHECK(tank(world, id).ammo == ammo);

    // Another one, straight after firing, waits until the tank has been out
    // of combat a while; it needn't respawn or ask again.
    CHECK(world.requestLoadout(id, second) == LoadoutChange::Pending);
    auto events = run(world, static_cast<int>(kRefitCombatSeconds * 60.0f) - 5);
    CHECK(tank(world, id).loadout == first);
    events = run(world, 10);
    CHECK(count(events, SimEvent::Type::LoadoutChanged, id) == 1);
    CHECK(tank(world, id).loadout == second);
    CHECK(tank(world, id).ammo == tank(world, id).stats.maxAmmo);

    // And back again at once: not until some time after that change.
    CHECK(world.requestLoadout(id, first) == LoadoutChange::Pending);
    run(world, static_cast<int>(kRefitSeconds * 60.0f) - 15);
    CHECK(tank(world, id).loadout == second);
    run(world, 20);
    CHECK(tank(world, id).loadout == first);

    // Asking for the current build calls off a waiting change.
    CHECK(world.requestLoadout(id, second) == LoadoutChange::Pending);
    CHECK(world.requestLoadout(id, first) == LoadoutChange::Applied);
    run(world, 400);
    CHECK(tank(world, id).loadout == first);
}

TEST_CASE("Being hurt holds a loadout change back, and leaving then is a death")
{
    World world(defs(), arena());
    const auto enemy = place(world, build("medium", "laser"), 1, {0, 0, -30}, 180.0f);
    const std::uint32_t id = world.addTank(build("heavy", "cannon"), 0);
    run(world, 2);
    CHECK_FALSE(world.forfeitTank(id)); // unhurt: free to go

    world.setInput(enemy, aimAt(world, enemy, tank(world, id).hitbox().center()));
    run(world, 5);
    TankInput fire = aimAt(world, enemy, tank(world, id).hitbox().center());
    fire.fire = true;
    world.setInput(enemy, fire);
    run(world, 1);
    fire.fire = false;
    world.setInput(enemy, fire);
    const float hurt = tank(world, id).hitPoints;
    REQUIRE(hurt < tank(world, id).stats.maxHitPoints);
    CHECK(world.requestLoadout(id, build("heavy", "blaster")) == LoadoutChange::Pending);
    run(world, 60);
    CHECK(tank(world, id).hitPoints == hurt);

    // Leaving within kEscapeSeconds of the hit: the enemy gets the kill.
    CHECK(world.forfeitTank(id));
    CHECK_FALSE(tank(world, id).alive);
    CHECK(tank(world, id).deaths == 1);
    CHECK(tank(world, enemy).kills == 1);
    CHECK_FALSE(world.forfeitTank(id)); // once
    world.removeTank(id);

    // Long after a hit, it isn't one.
    const std::uint32_t other = world.addTank(build("heavy", "cannon"), 0);
    run(world, 2);
    fire = aimAt(world, enemy, tank(world, other).hitbox().center());
    fire.fire = true;
    world.setInput(enemy, fire);
    run(world, 1);
    fire.fire = false;
    world.setInput(enemy, fire);
    REQUIRE(tank(world, other).hitPoints < tank(world, other).stats.maxHitPoints);
    run(world, static_cast<int>(kEscapeSeconds * 60.0f) + 5);
    CHECK_FALSE(world.forfeitTank(other));
}
