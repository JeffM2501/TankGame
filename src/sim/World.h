#pragma once

// The authoritative game simulation: tanks, projectiles and map targets,
// stepped at a fixed rate. No rendering or platform code lives here, so the
// same code runs on the server and (for prediction) on the client.

#include "core/Guid.h"
#include "sim/Collision.h"
#include "sim/Defs.h"
#include "sim/Map.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tg::sim {

// One tick of player intent. Aim angles are absolute (world space), which keeps
// them idempotent when resent over the network.
struct TankInput {
    float forward = 0.0f; // -1 (reverse) .. 1 (forward)
    float turn = 0.0f;    // -1 (right) .. 1 (left)
    float aimYaw = 0.0f;  // radians, world space
    float aimPitch = 0.0f;
    bool fire = false;
    bool jump = false;

    // Server-only lag compensation: how many ticks behind the server the
    // shooter was viewing the world. Shots fired with this input test tank
    // hits against tank positions from that many ticks ago. Not networked.
    std::uint32_t rewindTicks = 0;
};

// Longest lag compensation the server will apply (about 333 ms at 60 Hz).
inline constexpr std::uint32_t kMaxRewindTicks = 20;

struct Tank {
    std::uint32_t id = 0;
    const ChassisDef* chassis = nullptr;
    const WeaponDef* mainWeapon = nullptr;
    int team = 0;

    glm::vec3 position{0.0f}; // bottom centre of the hull
    glm::vec3 velocity{0.0f};
    float hullYaw = 0.0f;
    float aimYaw = 0.0f;
    float aimPitch = 0.0f;
    bool grounded = false;

    float hitPoints = 0.0f;
    float charge = 0.0f;
    float fireCooldown = 0.0f;
    bool alive = false;
    float respawnTimer = 0.0f;

    [[nodiscard]] glm::vec3 turretPivot() const;
    [[nodiscard]] glm::vec3 muzzle() const;
    [[nodiscard]] glm::vec3 aimDirection() const;
    [[nodiscard]] CollisionBox hitbox() const;
};

struct Projectile {
    std::uint32_t id = 0;
    std::uint32_t owner = 0;
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    float timeLeft = 0.0f;
    float damage = 0.0f;
    float radius = 0.1f;
    std::uint32_t rewindTicks = 0; // lag compensation, see TankInput
};

struct Target {
    Guid entity;
    CollisionBox box;
    float maxHitPoints = 100.0f;
    float hitPoints = 100.0f;
    float respawnTime = 3.0f;
    float respawnTimer = 0.0f;
    bool alive = true;
};

struct SpawnPoint {
    glm::vec3 position{0.0f};
    float yaw = 0.0f;
    int team = 0;
};

struct SolidBox {
    Guid entity;
    CollisionBox box;
    std::string material;
};

struct SimEvent {
    enum class Type {
        ShotFired,      // a = tank
        ProjectileHit,  // a = projectile owner, position = impact
        TankDamaged,    // a = victim, b = attacker, amount
        TankDestroyed,  // a = victim, b = attacker
        TankSpawned,    // a = tank
        TargetDamaged,  // index = target, b = attacker, amount
        TargetDestroyed,
        TargetRespawned,
    };
    Type type{};
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    std::size_t index = 0;
    float amount = 0.0f;
    glm::vec3 position{0.0f};
};

class World {
public:
    World(const Defs& defs, const Map& map);

    // Adds a tank and spawns it immediately. Returns its id, or 0 if the
    // chassis/weapon ids are unknown.
    std::uint32_t addTank(const std::string& chassisId, const std::string& weaponId, int team = 0);
    void removeTank(std::uint32_t id);
    void setInput(std::uint32_t tankId, const TankInput& input);

    // Advances the simulation by `dt` seconds (call at a fixed rate).
    void step(float dt);

    // Applies one tick of input to a live tank: aim, movement and collisions,
    // capacitor and cooldown. Returns true if the tank fires this tick (charge
    // is spent; the caller spawns the projectile). Reads only map geometry and
    // targets, so clients use it to predict their own tank.
    bool advanceTank(Tank& tank, const TankInput& input, float dt) const;

    // Client side: mirror server-authoritative target state (blocks movement).
    void setTargetState(std::size_t index, bool alive, float hitPoints);

    // Distance along the ray to the first solid hit (map boxes, live targets,
    // tanks other than `ignoreTank`, the ground), capped at maxDistance.
    [[nodiscard]] float raycast(const glm::vec3& origin, const glm::vec3& dir, float maxDistance,
                                std::uint32_t ignoreTank = 0) const;

    [[nodiscard]] const std::vector<Tank>& tanks() const { return m_tanks; }
    [[nodiscard]] const Tank* findTank(std::uint32_t id) const;
    [[nodiscard]] const std::vector<Projectile>& projectiles() const { return m_projectiles; }
    [[nodiscard]] const std::vector<Target>& targets() const { return m_targets; }
    [[nodiscard]] const std::vector<SolidBox>& solids() const { return m_solids; }
    [[nodiscard]] const std::vector<SpawnPoint>& spawnPoints() const { return m_spawns; }
    [[nodiscard]] const Map& map() const { return m_map; }
    [[nodiscard]] std::uint64_t tickCount() const { return m_tick; }

    // Events produced by the most recent step().
    [[nodiscard]] const std::vector<SimEvent>& events() const { return m_events; }

private:
    Tank* findTankMutable(std::uint32_t id);
    void spawnTank(Tank& tank);
    void stepTank(Tank& tank, const TankInput& input, float dt);
    void moveTank(Tank& tank, float dt) const;
    void recordHitboxHistory();
    void stepProjectiles(float dt);
    void stepTargets(float dt);
    void damageTank(Tank& victim, float amount, std::uint32_t attacker);

    // Calls fn(const CollisionBox&) for every box that blocks movement and shots.
    template <class Fn>
    void forEachBlocker(Fn&& fn) const;

    const Defs& m_defs;
    Map m_map;
    std::vector<SolidBox> m_solids;
    std::vector<Target> m_targets;
    std::vector<SpawnPoint> m_spawns;
    std::vector<Tank> m_tanks;
    std::vector<TankInput> m_inputs; // parallel to m_tanks
    std::vector<Projectile> m_projectiles;
    std::vector<SimEvent> m_events;

    struct HitboxRecord {
        std::uint32_t id;
        CollisionBox box;
        bool alive;
    };
    // Tank hitboxes after each recent tick, newest last (key = tick count).
    std::vector<std::pair<std::uint64_t, std::vector<HitboxRecord>>> m_hitboxHistory;
    std::uint32_t m_nextTankId = 1;
    std::uint32_t m_nextProjectileId = 1;
    std::size_t m_nextSpawn = 0;
    std::uint64_t m_tick = 0;
};

} // namespace tg::sim
