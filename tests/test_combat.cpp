// Modular combat: loadout rules, the weapon/effect framework, accessories,
// pickups and drops.

#include "core/Json.h"
#include "core/Paths.h"
#include "game/LoadoutEditor.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/World.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <cmath>

using namespace tg;
using namespace tg::sim;

namespace
{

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

// 200x200 open arena: team 0 spawns at z = -60, team 1 at z = +60.
Map Arena(const Json& extras = Json::array())
{
    Json entities = Json::array({
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, -60}}, {"yaw", 0}}}, {"spawn", {{"team", 0}}}},
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, 60}}, {"yaw", 180}}}, {"spawn", {{"team", 1}}}},
    });
    for (const auto& e : extras)
    {
        entities.push_back(e);
    }
    std::string error;
    auto map = ParseMap({{"format", 1}, {"name", "arena"}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

Json Wall(glm::vec3 pos, glm::vec3 size)
{
    return {{"id", Guid::Generate()},
            {"transform", {{"position", {pos.x, pos.y, pos.z}}, {"yaw", 0}}},
            {"box", {{"size", {size.x, size.y, size.z}}}}};
}

Loadout Build(std::string chassis, std::string main, std::string alt = "", std::vector<std::string> passives = {},
              std::string active = "")
{
    return {std::move(chassis), std::move(main), std::move(alt), std::move(passives), std::move(active)};
}

// Adds a tank and puts it at `pos` facing `yawDeg`, settled on the ground.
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

// Input aiming the turret at a world point (the muzzle lies on the pivot ray).
TankInput AimAt(const World& world, std::uint32_t id, const glm::vec3& point)
{
    const Tank& t = *world.FindTank(id);
    const glm::vec3 to = point - t.TurretPivot();
    TankInput in;
    in.aimYaw = std::atan2(to.x, to.z);
    in.aimPitch = std::atan2(to.y, std::sqrt(to.x * to.x + to.z * to.z));
    return in;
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

int Count(const std::vector<SimEvent>& events, SimEvent::Type type, std::uint32_t a = 0)
{
    int n = 0;
    for (const SimEvent& e : events)
    {
        n += e.type == type && (a == 0 || e.a == a);
    }
    return n;
}

const Tank& GetTank(const World& world, std::uint32_t id)
{
    return *world.FindTank(id);
}

// Fires one shot of `slot` at a point, then lets things play out.
std::vector<SimEvent> Shoot(World& world, std::uint32_t id, const glm::vec3& at, int slot = 0, int settle = 60)
{
    TankInput in = AimAt(world, id, at);
    (slot == 0 ? in.fire : in.fireAlt) = true;
    world.SetInput(id, in);
    auto events = Run(world, 1);
    in.fire = in.fireAlt = false;
    world.SetInput(id, in);
    auto later = Run(world, settle);
    events.insert(events.end(), later.begin(), later.end());
    return events;
}

// The laser is the tests' usual gun; its numbers come from the defs, so tuning
// it doesn't break them.
float LaserDamage()
{
    return GetDefs().FindWeapon("laser")->damage;
}

// Ticks from one laser shot until the next is surely ready.
int LaserReload()
{
    return static_cast<int>(std::ceil(GetDefs().FindWeapon("laser")->cooldown * 60.0f)) + 10;
}

} // namespace

TEST_CASE("Arsenal and accessories match the design doc")
{
    const Defs& d = GetDefs();
    CHECK(d.weapons.size() == 15);
    CHECK(d.accessories.size() == 13);
    CHECK(d.weaponList.size() == 15);
    for (std::size_t i = 0; i < d.weaponList.size(); ++i)
    {
        CHECK(d.weaponList[i]->index == i);
    }

    // Spot checks of the compatibility table and costs.
    CHECK_FALSE(d.FindWeapon("laser")->slots.contains("light"));
    CHECK(d.FindWeapon("mortar")->slots.size() == 1);
    CHECK(d.FindWeapon("mortar")->slots.at("heavy") == WeaponSlot::MAIN);
    CHECK(d.FindWeapon("blaster")->slots.at("heavy") == WeaponSlot::ALT);
    CHECK(d.FindWeapon("rockets")->specialAmmo == 25);
    CHECK(d.FindWeapon("chaingun")->chargeCost == 5.0f);
    // The guns throw out shell casings: the cannon a big one, the shotgun a
    // red one. A laser or a rocket launcher throws none.
    CHECK(d.FindWeapon("machinegun")->casingSize > 0.0f);
    CHECK(d.FindWeapon("chaingun")->casingSize > 0.0f);
    CHECK(d.FindWeapon("cannon")->casingSize > d.FindWeapon("chaingun")->casingSize * 2.0f);
    const WeaponDef& shotgun = *d.FindWeapon("shotgun");
    CHECK(shotgun.casingSize > 0.0f);
    CHECK(shotgun.casingColor.r > shotgun.casingColor.g * 3.0f);
    CHECK_FALSE(shotgun.casingMetal);           // red plastic
    CHECK(d.FindWeapon("cannon")->casingMetal); // shiny brass
    CHECK(d.FindWeapon("laser")->casingSize == 0.0f);
    CHECK(d.FindWeapon("rockets")->casingSize == 0.0f);
    CHECK(d.FindAccessory("shieldprojector")->drain == 25.0f);
    CHECK(d.FindAccessory("droneturret")->activationCost == 50.0f);

    // Every shipped build is legal.
    CHECK(d.presets.size() == 4);
    CHECK(d.presets.at("sniper").loadout.alt == "grenade");
    for (const auto& [id, preset] : d.presets)
    {
        CHECK_MESSAGE(ValidateLoadout(d, preset.loadout).empty(), id);
    }
    for (const auto& [id, chassis] : d.chassis)
    {
        CHECK_MESSAGE(ValidateLoadout(d, d.DefaultLoadout(id)).empty(), id);
    }
}

TEST_CASE("Loadout validation enforces slot rules")
{
    const Defs& d = GetDefs();
    CHECK(ValidateLoadout(d, Build("medium", "laser", "grenade", {"generator"}, "zoom")).empty());
    CHECK_FALSE(ValidateLoadout(d, Build("light", "laser")).empty());             // not on light
    CHECK_FALSE(ValidateLoadout(d, Build("medium", "grenade")).empty());          // alternate-only
    CHECK_FALSE(ValidateLoadout(d, Build("medium", "blaster", "laser")).empty()); // main-only
    CHECK_FALSE(ValidateLoadout(d, Build("hover", "blaster")).empty());
    CHECK_FALSE(ValidateLoadout(d, Build("medium", "")).empty());
    CHECK_FALSE(ValidateLoadout(d, Build("medium", "blaster", "", {"turbo"})).empty());   // active as passive
    CHECK_FALSE(ValidateLoadout(d, Build("medium", "blaster", "", {}, "armor")).empty()); // passive as active
    CHECK_FALSE(ValidateLoadout(d, Build("heavy", "cannon", "", {"armor", "armor"})).empty());

    // Light: one flex slot, passive or active, not both.
    CHECK(ValidateLoadout(d, Build("light", "blaster", "", {"motors"})).empty());
    CHECK(ValidateLoadout(d, Build("light", "blaster", "", {}, "turbo")).empty());
    CHECK_FALSE(ValidateLoadout(d, Build("light", "blaster", "", {"motors"}, "turbo")).empty());
    // Medium: 1 + 1. Heavy: 2 + 1.
    CHECK_FALSE(ValidateLoadout(d, Build("medium", "blaster", "", {"armor", "motors"})).empty());
    CHECK(ValidateLoadout(d, Build("heavy", "cannon", "", {"armor", "motors"}, "turbo")).empty());
    CHECK_FALSE(ValidateLoadout(d, Build("heavy", "cannon", "", {"armor", "motors", "generator"})).empty());
}

TEST_CASE("Passive accessories change derived stats")
{
    Tank t;
    REQUIRE(ApplyLoadout(GetDefs(), Build("heavy", "mortar", "rockets", {"armor", "ammorack"}), t));
    CHECK(t.stats.maxHitPoints == doctest::Approx(150.0f * 1.3f));
    CHECK(t.stats.maxAmmo[0] == 20);
    CHECK(t.stats.maxAmmo[1] == 50);
    REQUIRE(ApplyLoadout(GetDefs(), Build("medium", "blaster", "", {"capacitor"}), t));
    CHECK(t.stats.capacitor == doctest::Approx(150.0f));
    CHECK(t.stats.maxAmmo[0] == 0);
    REQUIRE(ApplyLoadout(GetDefs(), Build("medium", "blaster", "", {"scavenger"}), t));
    CHECK(t.stats.pickupRadius == doctest::Approx(GetDefs().pickups.radius * 2.5f));
    CHECK_FALSE(ApplyLoadout(GetDefs(), Build("medium", "nope"), t));
}

TEST_CASE("Laser hits instantly; Directional Shield blocks its frontal arc")
{
    World world(GetDefs(), Arena());
    const auto shooter = Place(world, Build("medium", "laser"), 0, {0, 0, -15});
    // The victim faces the shooter.
    const auto victim = Place(world, Build("medium", "blaster", "dirshield"), 1, {0, 0, 0}, 180.0f);
    Run(world, 5);

    auto events = Shoot(world, shooter, GetTank(world, victim).Hitbox().Center(), 0, 1);
    CHECK(Count(events, SimEvent::Type::BEAM, shooter) == 1);
    CHECK(GetTank(world, victim).hitPoints == doctest::Approx(100.0f - LaserDamage()));

    // Shield raised towards the shooter: blocked. (It stays down while the
    // laser reloads, or it would run out of charge.)
    TankInput shield;
    shield.aimYaw = glm::pi<float>();
    world.SetInput(victim, shield);
    Run(world, LaserReload());
    shield.fireAlt = true;
    world.SetInput(victim, shield);
    Run(world, 5);
    CHECK(GetTank(world, victim).shieldUp);
    events = Shoot(world, shooter, GetTank(world, victim).Hitbox().Center(), 0, 1);
    CHECK(Count(events, SimEvent::Type::SHIELD_BLOCKED, victim) == 1);
    CHECK(GetTank(world, victim).hitPoints == doctest::Approx(100.0f - LaserDamage()));

    // Shield turned away: the hit lands.
    shield.aimYaw = 0.0f;
    shield.fireAlt = false;
    world.SetInput(victim, shield);
    Run(world, LaserReload());
    shield.fireAlt = true;
    world.SetInput(victim, shield);
    Run(world, 5);
    CHECK(GetTank(world, victim).shieldUp);
    events = Shoot(world, shooter, GetTank(world, victim).Hitbox().Center(), 0, 1);
    CHECK(Count(events, SimEvent::Type::SHIELD_BLOCKED) == 0);
    CHECK(GetTank(world, victim).hitPoints == doctest::Approx(100.0f - 2.0f * LaserDamage()));
}

TEST_CASE("Shield Projector blocks everything while it drains charge")
{
    World world(GetDefs(), Arena());
    const auto shooter = Place(world, Build("medium", "laser"), 0, {0, 0, -15});
    const auto victim = Place(world, Build("medium", "blaster", "", {}, "shieldprojector"), 1, {0, 0, 0});
    TankInput hold;
    hold.active = true;
    world.SetInput(victim, hold);
    Run(world, 30);
    CHECK(GetTank(world, victim).activeOn);
    // 25 J/s drain against 15 J/s recharge.
    CHECK(GetTank(world, victim).charge == doctest::Approx(100.0f - 10.0f * 0.5f).epsilon(0.02));

    const auto events = Shoot(world, shooter, GetTank(world, victim).Hitbox().Center(), 0, 1);
    CHECK(Count(events, SimEvent::Type::SHIELD_BLOCKED, victim) == 1);
    CHECK(GetTank(world, victim).hitPoints == 100.0f);
}

TEST_CASE("Splash damage falls off with distance and walls block it")
{
    {
        World world(GetDefs(), Arena());
        const auto shooter = Place(world, Build("medium", "cannon"), 0, {0, 0, -15});
        const auto victim = Place(world, Build("medium", "blaster"), 1, {0, 0, 0});
        Run(world, 5);
        // Shell into the ground 0.9 m in front of the victim's hull.
        const auto events = Shoot(world, shooter, {0, 0, -3.0f});
        CHECK(Count(events, SimEvent::Type::EXPLOSION) == 1);
        const float hp = GetTank(world, victim).hitPoints;
        CHECK(hp < 100.0f);
        CHECK(hp > 100.0f - 15.0f); // partial splash only
    }
    {
        World world(GetDefs(), Arena(Json::array({Wall({0, 0, -2.6f}, {6, 3, 0.2f})})));
        const auto shooter = Place(world, Build("medium", "cannon"), 0, {0, 0, -15});
        const auto victim = Place(world, Build("medium", "blaster"), 1, {0, 0, 0});
        Run(world, 5);
        const auto events = Shoot(world, shooter, {0, 1.0f, -2.6f});
        CHECK(Count(events, SimEvent::Type::EXPLOSION) == 1);
        CHECK(GetTank(world, victim).hitPoints == 100.0f);
    }
}

TEST_CASE("Grenades arc under gravity and burst on their fuse")
{
    World world(GetDefs(), Arena());
    const auto shooter = Place(world, Build("light", "blaster", "grenade"), 0, {0, 0, 0});
    Run(world, 5);
    TankInput in;
    in.aimPitch = glm::radians(20.0f);
    in.fireAlt = true;
    world.SetInput(shooter, in);
    Run(world, 1);
    REQUIRE(world.Projectiles().size() == 1);
    const float vy0 = world.Projectiles()[0].velocity.y;
    in.fireAlt = false;
    world.SetInput(shooter, in);
    Run(world, 10);
    REQUIRE(world.Projectiles().size() == 1);
    CHECK(world.Projectiles()[0].velocity.y < vy0 - 2.0f);
    const auto events = Run(world, 180);
    CHECK(world.Projectiles().empty());
    CHECK(Count(events, SimEvent::Type::EXPLOSION) == 1);
}

TEST_CASE("The grenade's drop crosshair shows where it really comes down")
{
    float lastRange = 0.0f;
    for (const float pitch : {4.0f, 30.0f})
    { // 30: as high as the turret goes
        CAPTURE(pitch);
        World world(GetDefs(), Arena());
        const auto shooter = Place(world, Build("light", "blaster", "grenade"), 0, {0, 0, 0});
        TankInput in;
        in.aimPitch = glm::radians(pitch);
        world.SetInput(shooter, in);
        Run(world, 60); // the turret settles on the aim

        const WeaponDef& grenade = *GetDefs().FindWeapon("grenade");
        const World::LobPrediction lob = world.PredictLob(*world.FindTank(shooter), grenade);
        REQUIRE(lob.path.size() > 10);
        CHECK(lob.path.front() == world.FindTank(shooter)->Muzzle());
        // Even at full elevation it comes down before its fuse runs out,
        // and further than a flat shot.
        CHECK_FALSE(lob.burst);
        CHECK(lob.end.y < 0.05f);
        const float range = glm::length(glm::vec2(lob.end.x, lob.end.z));
        CHECK(range > lastRange + 10.0f);
        lastRange = range;

        in.fireAlt = true;
        world.SetInput(shooter, in);
        auto events = Run(world, 1);
        in.fireAlt = false;
        world.SetInput(shooter, in);
        const auto later = Run(world, 180);
        events.insert(events.end(), later.begin(), later.end());
        const auto blast = std::find_if(events.begin(), events.end(),
                                        [](const SimEvent& e)
                                        {
                                            return e.type == SimEvent::Type::EXPLOSION;
                                        });
        REQUIRE(blast != events.end());
        CHECK(glm::distance(blast->position, lob.end) < 0.5f);
    }
}

TEST_CASE("Designated targets draw homing missiles; jamming breaks the lock")
{
    // Victim 15 degrees off the shooter's bore: outside the missiles' 12 degree cone.
    auto setup = [](World& world, std::uint32_t& shooter, std::uint32_t& victim, bool jam)
    {
        shooter = Place(world, Build("medium", "missiles", "designator"), 0, {0, 0, -30});
        victim = Place(world, Build("medium", "blaster", "", {}, jam ? "jamming" : ""), 1, {8, 0, 0});
        if (jam)
        {
            TankInput hold;
            hold.active = true;
            world.SetInput(victim, hold);
        }
        Run(world, 5);
    };
    const glm::vec3 ahead{0, 1.0f, 0};

    {
        World world(GetDefs(), Arena());
        std::uint32_t shooter = 0, victim = 0;
        setup(world, shooter, victim, false);
        Shoot(world, shooter, ahead, 0, 120);
        CHECK(GetTank(world, victim).hitPoints == 100.0f); // no lock: flies straight past

        const auto marked = Shoot(world, shooter, GetTank(world, victim).Hitbox().Center(), 1, 1);
        CHECK(Count(marked, SimEvent::Type::TANK_MARKED, victim) == 1);
        CHECK(GetTank(world, victim).markedTimer > 0.0f);
        Shoot(world, shooter, ahead, 0, 120);
        CHECK(GetTank(world, victim).hitPoints < 100.0f); // locked on and steered in
    }
    {
        World world(GetDefs(), Arena());
        std::uint32_t shooter = 0, victim = 0;
        setup(world, shooter, victim, true);
        CHECK(GetTank(world, shooter).jammed);
        Shoot(world, shooter, GetTank(world, victim).Hitbox().Center(), 1, 1);
        TankInput in = AimAt(world, shooter, ahead);
        in.fire = true;
        world.SetInput(shooter, in);
        Run(world, 1);
        REQUIRE_FALSE(world.Projectiles().empty());
        CHECK(world.Projectiles().back().homingTarget == 0);
    }
}

TEST_CASE("Repair Beam heals allies; Repair Field heals self and allies")
{
    World world(GetDefs(), Arena());
    const auto enemy = Place(world, Build("medium", "laser"), 1, {0, 0, 20}, 180.0f);
    const auto medic = Place(world, Build("heavy", "cannon", "repairfield"), 0, {-6, 0, 0});
    const auto healer = Place(world, Build("medium", "blaster", "repairbeam"), 0, {6, 0, 0});
    const auto ally = Place(world, Build("medium", "blaster"), 0, {0, 0, 0});
    Run(world, 5);

    Shoot(world, enemy, GetTank(world, ally).Hitbox().Center(), 0, LaserReload());
    Shoot(world, enemy, GetTank(world, medic).Hitbox().Center(), 0, 1);
    REQUIRE(GetTank(world, ally).hitPoints == doctest::Approx(100.0f - LaserDamage()));
    REQUIRE(GetTank(world, medic).hitPoints == doctest::Approx(150.0f - LaserDamage()));

    auto events = Shoot(world, healer, GetTank(world, ally).Hitbox().Center(), 1, 1);
    CHECK(Count(events, SimEvent::Type::HEALED, ally) == 1);
    CHECK(GetTank(world, ally).hitPoints == doctest::Approx(125.0f - LaserDamage()));

    events = Shoot(world, medic, {0, 0, 10}, 1, 1); // area: aim doesn't matter
    CHECK(Count(events, SimEvent::Type::AREA_EFFECT, medic) == 1);
    CHECK(GetTank(world, medic).hitPoints == doctest::Approx(180.0f - LaserDamage()));
    CHECK(GetTank(world, ally).hitPoints == doctest::Approx(100.0f)); // capped
    CHECK(GetTank(world, enemy).hitPoints == 100.0f);
}

TEST_CASE("Special ammo runs out and ammo pickups refill it")
{
    World world(GetDefs(), Arena());
    const auto id = Place(world, Build("heavy", "mortar"), 0, {0, 0, 0});
    REQUIRE(GetTank(world, id).ammo[0] == 10);
    TankInput fire;
    fire.aimPitch = glm::radians(20.0f);
    fire.fire = true;
    world.SetInput(id, fire);
    int shots = 0;
    for (int i = 0; i < 60 * 20; ++i)
    {
        world.Step(DT);
        shots += Count(world.Events(), SimEvent::Type::SHOT_FIRED, id);
    }
    CHECK(shots == 10);
    CHECK(GetTank(world, id).ammo[0] == 0);

    world.SetInput(id, TankInput{});
    world.SpawnPickup(PickupType::AMMO, GetTank(world, id).position);
    const auto events = Run(world, 1);
    CHECK(Count(events, SimEvent::Type::PICKUP_COLLECTED, id) == 1);
    CHECK(GetTank(world, id).ammo[0] == 5);
    CHECK(world.Pickups().empty());
}

TEST_CASE("Scavenger widens the pickup radius; armor only helps when hurt")
{
    World world(GetDefs(), Arena());
    const auto plain = Place(world, Build("medium", "blaster"), 0, {-30, 0, 0});
    const auto scav = Place(world, Build("medium", "blaster", "", {"scavenger"}), 0, {30, 0, 0});
    const auto enemy = Place(world, Build("medium", "laser"), 1, {0, 0, 30}, 180.0f);
    Run(world, 5);
    Shoot(world, enemy, GetTank(world, plain).Hitbox().Center(), 0, LaserReload());
    Shoot(world, enemy, GetTank(world, scav).Hitbox().Center(), 0, 1);

    world.SpawnPickup(PickupType::ARMOR, GetTank(world, plain).position + glm::vec3(4, 0, 0));
    world.SpawnPickup(PickupType::ARMOR, GetTank(world, scav).position + glm::vec3(4, 0, 0));
    Run(world, 2);
    CHECK(GetTank(world, plain).hitPoints == doctest::Approx(100.0f - LaserDamage()));
    CHECK(GetTank(world, scav).hitPoints == doctest::Approx(100.0f - LaserDamage() + GetDefs().pickups.armorAmount));
    CHECK(world.Pickups().size() == 1);

    // Full health: an armor pickup underneath stays put.
    world.SpawnPickup(PickupType::ARMOR, GetTank(world, enemy).position);
    Run(world, 2);
    CHECK(world.Pickups().size() == 2);
}

TEST_CASE("Destroyed tanks drop pickups")
{
    Defs generous = GetDefs();
    generous.pickups.armorDropChance = 1.0f;
    generous.pickups.ammoDropChance = 1.0f;
    World world(generous, Arena());
    const auto shooter = Place(world, Build("medium", "laser"), 0, {0, 0, -15});
    const auto victim = Place(world, Build("light", "blaster"), 1, {0, 0, 0}); // 50 HP
    Run(world, 5);
    Shoot(world, shooter, GetTank(world, victim).Hitbox().Center(), 0, LaserReload());
    const auto events = Shoot(world, shooter, GetTank(world, victim).Hitbox().Center(), 0, 1);
    CHECK(Count(events, SimEvent::Type::TANK_DESTROYED, victim) == 1);
    CHECK(world.Pickups().size() == 2);
    // Drops expire.
    Run(world, static_cast<int>(generous.pickups.dropLifetime * 60) + 5);
    CHECK(world.Pickups().empty());
}

TEST_CASE("Turbo and Improved Motors raise speed")
{
    World world(GetDefs(), Arena());
    const auto plain = Place(world, Build("light", "blaster"), 0, {-20, 0, 0});
    const auto motors = Place(world, Build("light", "blaster", "", {"motors"}), 0, {0, 0, 0});
    const auto turbo = Place(world, Build("light", "blaster", "", {}, "turbo"), 0, {20, 0, 0});
    TankInput go{1.0f};
    world.SetInput(plain, go);
    world.SetInput(motors, go);
    go.active = true;
    world.SetInput(turbo, go);
    Run(world, 30);
    CHECK(GetTank(world, plain).position.z == doctest::Approx(12.5f).epsilon(0.02));
    CHECK(GetTank(world, motors).position.z == doctest::Approx(15.0f).epsilon(0.02));
    CHECK(GetTank(world, turbo).position.z == doctest::Approx(20.0f).epsilon(0.02));
}

TEST_CASE("Drone Turret deploys, fights, cools down and expires")
{
    World world(GetDefs(), Arena());
    const auto owner = Place(world, Build("heavy", "cannon", "", {}, "droneturret"), 0, {0, 0, 0});
    const auto enemy = Place(world, Build("medium", "blaster"), 1, {0, 0, -30});
    Run(world, 5);

    TankInput press;
    press.active = true;
    world.SetInput(owner, press);
    auto events = Run(world, 1);
    CHECK(Count(events, SimEvent::Type::DRONE_DEPLOYED, owner) == 1);
    REQUIRE(world.Drones().size() == 1);
    CHECK(GetTank(world, owner).charge == doctest::Approx(150.0f).epsilon(0.01));
    CHECK(GetTank(world, owner).activeCooldown > 19.0f);

    // Holding or pressing again during the cooldown does nothing.
    world.SetInput(owner, TankInput{});
    Run(world, 1);
    world.SetInput(owner, press);
    Run(world, 1);
    CHECK(world.Drones().size() == 1);

    events = Run(world, 120);
    CHECK(GetTank(world, enemy).hitPoints < 100.0f);
    Run(world, 60 * 15);
    CHECK(world.Drones().empty());
}

TEST_CASE("Loadouts change in the spawn zone or at the next respawn")
{
    World world(GetDefs(), Arena());
    const auto enemy = Place(world, Build("medium", "laser"), 1, {0, 0, 30}, 180.0f);
    const std::uint32_t id = world.AddTank(Build("light", "blaster"), 0); // spawns in its zone
    Run(world, 2);

    CHECK(world.RequestLoadout(id, Build("medium", "machinegun", "shotgun")) == LoadoutChange::APPLIED);
    CHECK(GetTank(world, id).chassis->id == "medium");
    CHECK(GetTank(world, id).hitPoints == 100.0f);

    world.SetTankState(id, {0, 0, 0}, 0.0f);
    Run(world, 1);
    CHECK(world.RequestLoadout(id, Build("light", "blaster")) == LoadoutChange::PENDING);
    CHECK(GetTank(world, id).chassis->id == "medium");
    CHECK(world.RequestLoadout(id, Build("light", "nope")) == LoadoutChange::INVALID);

    // Enough laser hits and a 5 s respawn later, the new build is in place.
    const int hits = static_cast<int>(std::ceil(100.0f / LaserDamage()));
    for (int i = 0; i < hits; ++i)
    {
        CHECK(GetTank(world, id).alive);
        Shoot(world, enemy, GetTank(world, id).Hitbox().Center(), 0, i + 1 < hits ? LaserReload() : 1);
    }
    CHECK_FALSE(GetTank(world, id).alive);
    Run(world, 60 * 5 + 5);
    CHECK(GetTank(world, id).alive);
    CHECK(GetTank(world, id).chassis->id == "light");
}

TEST_CASE("Friendly fire and free-for-all rules")
{
    auto damageToTeammate = [](WorldRules rules)
    {
        World world(GetDefs(), Arena(), rules);
        const auto a = Place(world, Build("medium", "laser"), 0, {0, 0, -15});
        const auto b = Place(world, Build("medium", "blaster"), 0, {0, 0, 0});
        Run(world, 5);
        Shoot(world, a, GetTank(world, b).Hitbox().Center(), 0, 1);
        return 100.0f - GetTank(world, b).hitPoints;
    };
    CHECK(damageToTeammate({2, false}) == 0.0f);
    CHECK(damageToTeammate({2, true}) == doctest::Approx(LaserDamage()));
    CHECK(damageToTeammate({1, false}) == doctest::Approx(LaserDamage())); // free-for-all: everyone is an enemy
}

TEST_CASE("Loadout editor keeps every build legal")
{
    const Defs& d = GetDefs();
    game::LoadoutEditor ed(d, d.DefaultLoadout("medium"));
    REQUIRE(ed.GetProblem().empty());

    // Weapons only appear where the chassis can mount them.
    for (const auto& o : ed.MainOptions())
    {
        CHECK(d.FindWeapon(o.id)->slots.at("medium") == WeaponSlot::MAIN);
    }
    CHECK(ed.AltOptions().front().id.empty()); // "None"

    ed.SetMain("laser");
    ed.SetAlt("grenade");
    CHECK(ed.GetLoadout().main == "laser");
    ed.SetMain("grenade"); // alternate-only: ignored
    CHECK(ed.GetLoadout().main == "laser");

    // Light can't carry the laser: switching swaps in its starter main.
    ed.SetChassis("light");
    CHECK(ed.GetProblem().empty());
    CHECK(ed.GetLoadout().main == d.DefaultLoadout("light").main);
    CHECK(ed.GetLoadout().alt == "grenade");

    // Light has one flex slot: the newest pick takes it.
    ed.SetActive("turbo");
    ed.TogglePassive("motors");
    CHECK(ed.GetLoadout().passives == std::vector<std::string>{"motors"});
    CHECK(ed.GetLoadout().active.empty());
    ed.SetActive("jumpjets");
    CHECK(ed.GetLoadout().passives.empty());
    CHECK(ed.GetLoadout().active == "jumpjets");
    ed.SetActive("jumpjets"); // picking it again clears it
    CHECK(ed.GetLoadout().active.empty());

    // Medium: a new passive replaces the old one and leaves the active alone.
    ed.SetChassis("medium");
    ed.SetActive("zoom");
    ed.TogglePassive("generator");
    ed.TogglePassive("armor");
    CHECK(ed.GetLoadout().passives == std::vector<std::string>{"armor"});
    CHECK(ed.GetLoadout().active == "zoom");
    CHECK(ed.GetProblem().empty());

    // Heavy: two passives plus an active.
    ed.SetChassis("heavy");
    ed.TogglePassive("motors");
    CHECK(ed.GetLoadout().passives.size() == 2);
    CHECK(ed.GetLoadout().active == "zoom");
    ed.TogglePassive("motors"); // toggles off
    CHECK(ed.GetLoadout().passives == std::vector<std::string>{"armor"});

    // Back down to light keeps only what fits.
    ed.TogglePassive("motors");
    ed.SetChassis("light");
    CHECK(ed.GetProblem().empty());
    CHECK(ed.GetLoadout().passives.empty());
    CHECK(ed.GetLoadout().active == "zoom");

    REQUIRE(ed.ApplyPreset("sniper"));
    CHECK(ed.GetLoadout() == d.presets.at("sniper").loadout);
    bool presetSelected = false;
    for (const auto& o : ed.PresetOptions())
    {
        presetSelected |= o.id == "sniper" && o.selected;
    }
    CHECK(presetSelected);
    CHECK_FALSE(ed.SlotSummary().empty());
    CHECK(game::LoadoutEditor::WeaponDetail(*d.FindWeapon("rockets")).find("25 rounds") != std::string::npos);
}

TEST_CASE("Changing the loadout is no way to refill in a fight")
{
    World world(GetDefs(), Arena());
    const Loadout first = Build("medium", "machinegun", "shotgun");
    const Loadout second = Build("medium", "blaster", "shotgun");
    const std::uint32_t id = world.AddTank(first, 0); // in its spawn zone throughout
    Run(world, 2);

    TankInput fire;
    fire.fire = fire.fireAlt = true;
    world.SetInput(id, fire);
    Run(world, 30);
    world.SetInput(id, TankInput{});
    const float charge = GetTank(world, id).charge;
    const auto ammo = GetTank(world, id).ammo;
    REQUIRE((charge < GetTank(world, id).stats.capacitor || ammo != GetTank(world, id).stats.maxAmmo));

    // Asking for the build it has: granted, and nothing changes.
    CHECK(world.RequestLoadout(id, first) == LoadoutChange::APPLIED);
    CHECK(GetTank(world, id).charge == charge);
    CHECK(GetTank(world, id).ammo == ammo);

    // Another one, straight after firing, waits until the tank has been out
    // of combat a while; it needn't respawn or ask again.
    CHECK(world.RequestLoadout(id, second) == LoadoutChange::PENDING);
    auto events = Run(world, static_cast<int>(REFIT_COMBAT_SECONDS * 60.0f) - 5);
    CHECK(GetTank(world, id).loadout == first);
    events = Run(world, 10);
    CHECK(Count(events, SimEvent::Type::LOADOUT_CHANGED, id) == 1);
    CHECK(GetTank(world, id).loadout == second);
    CHECK(GetTank(world, id).ammo == GetTank(world, id).stats.maxAmmo);

    // And back again at once: not until some time after that change.
    CHECK(world.RequestLoadout(id, first) == LoadoutChange::PENDING);
    Run(world, static_cast<int>(REFIT_SECONDS * 60.0f) - 15);
    CHECK(GetTank(world, id).loadout == second);
    Run(world, 20);
    CHECK(GetTank(world, id).loadout == first);

    // Asking for the current build calls off a waiting change.
    CHECK(world.RequestLoadout(id, second) == LoadoutChange::PENDING);
    CHECK(world.RequestLoadout(id, first) == LoadoutChange::APPLIED);
    Run(world, 400);
    CHECK(GetTank(world, id).loadout == first);
}

TEST_CASE("Being hurt holds a loadout change back, and leaving then is a death")
{
    World world(GetDefs(), Arena());
    const auto enemy = Place(world, Build("medium", "laser"), 1, {0, 0, -30}, 180.0f);
    const std::uint32_t id = world.AddTank(Build("heavy", "cannon"), 0);
    Run(world, 2);
    CHECK_FALSE(world.ForfeitTank(id)); // unhurt: free to go

    world.SetInput(enemy, AimAt(world, enemy, GetTank(world, id).Hitbox().Center()));
    Run(world, 5);
    TankInput fire = AimAt(world, enemy, GetTank(world, id).Hitbox().Center());
    fire.fire = true;
    world.SetInput(enemy, fire);
    Run(world, 1);
    fire.fire = false;
    world.SetInput(enemy, fire);
    const float hurt = GetTank(world, id).hitPoints;
    REQUIRE(hurt < GetTank(world, id).stats.maxHitPoints);
    CHECK(world.RequestLoadout(id, Build("heavy", "blaster")) == LoadoutChange::PENDING);
    Run(world, 60);
    CHECK(GetTank(world, id).hitPoints == hurt);

    // Leaving within ESCAPE_SECONDS of the hit: the enemy gets the kill.
    CHECK(world.ForfeitTank(id));
    CHECK_FALSE(GetTank(world, id).alive);
    CHECK(GetTank(world, id).deaths == 1);
    CHECK(GetTank(world, enemy).kills == 1);
    CHECK_FALSE(world.ForfeitTank(id)); // once
    world.RemoveTank(id);

    // Long after a hit, it isn't one.
    Run(world, LaserReload());
    const std::uint32_t other = world.AddTank(Build("heavy", "cannon"), 0);
    Run(world, 2);
    fire = AimAt(world, enemy, GetTank(world, other).Hitbox().Center());
    fire.fire = true;
    world.SetInput(enemy, fire);
    Run(world, 1);
    fire.fire = false;
    world.SetInput(enemy, fire);
    REQUIRE(GetTank(world, other).hitPoints < GetTank(world, other).stats.maxHitPoints);
    Run(world, static_cast<int>(ESCAPE_SECONDS * 60.0f) + 5);
    CHECK_FALSE(world.ForfeitTank(other));
}
