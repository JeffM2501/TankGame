#pragma once

// The authoritative game simulation: tanks, projectiles, drones, pickups and map
// targets, stepped at a fixed rate. No rendering or platform code lives here, so
// the same code runs on the server and (for prediction) on the client.

#include "core/Guid.h"
#include "sim/Collision.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/SolidGrid.h"

#include <glm/vec3.hpp>

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tg::script
{
struct Program;
class Runtime;
} // namespace tg::script

namespace tg::sim
{

// One tick of player intent. Aim angles are absolute (world space), which keeps
// them idempotent when resent over the network.
struct TankInput
{
    float forward = 0.0f; // -1 (reverse) .. 1 (forward)
    float turn = 0.0f;    // -1 (right) .. 1 (left)
    float aimYaw = 0.0f;  // radians, world space
    float aimPitch = 0.0f;
    bool fire = false;    // main weapon
    bool fireAlt = false; // alternate weapon
    bool active = false;  // active accessory (held)

    // Server-only lag compensation: how many ticks behind the server the
    // shooter was viewing the world. Shots fired with this input test tank
    // hits against tank positions from that many ticks ago. Not networked.
    std::uint32_t rewindTicks = 0;
};

// Longest lag compensation the server will apply (about 333 ms at 60 Hz).
inline constexpr std::uint32_t MAX_REWIND_TICKS = 20;
// Seconds before a build may change in the spawn zone: after firing or being
// hurt, and after the last change. Without them, changing back and forth
// would be endless armor and ammo.
inline constexpr float REFIT_COMBAT_SECONDS = 3.0f;
inline constexpr float REFIT_SECONDS = 5.0f;
// Leaving this soon after an enemy's hit counts as being destroyed by it.
inline constexpr float ESCAPE_SECONDS = 5.0f;
inline constexpr int WEAPON_SLOTS = 2; // main, alternate

// Room rules that change how the simulation treats tanks. The World makes
// them consistent: free-for-all always has 1 team, and 1 team means free-for-all.
struct WorldRules
{
    int teams = 2;             // 1 = free-for-all (everyone is an enemy)
    bool friendlyFire = false; // teammates can damage each other
    GameMode mode = GameMode::TEAM_DEATHMATCH;
    int scoreLimit = 0;     // see ModeLimits; 0 = none
    float timeLimit = 0.0f; // seconds; 0 = none
    // Run the mode's rules (Defs::modeScripts) as the scripts' bottom layer.
    // Off for worlds that never step on their own (client prediction).
    bool modeScript = true;
};

enum class MatchPhase : std::uint8_t
{
    PLAYING = 0,
    INTERMISSION = 1
};

struct MatchState
{
    MatchPhase phase = MatchPhase::PLAYING;
    float elapsed = 0.0f;          // seconds played in this match
    float intermissionLeft = 0.0f; // seconds until the next match starts
    std::array<int, MAX_TEAMS> teamScores{};
    int winnerTeam = -1;          // last match's winning team, -1 = none or draw
    std::uint32_t winnerTank = 0; // last free-for-all match's winner, 0 = draw
    std::uint32_t number = 1;     // counts matches played in this room

    bool operator==(const MatchState&) const = default;
};

struct Flag
{
    enum class State : std::uint8_t
    {
        HOME = 0,
        CARRIED = 1,
        DROPPED = 2
    };
    int team = 0;
    glm::vec3 home{0.0f};     // base: where it returns to and where its team captures
    glm::vec3 position{0.0f}; // bottom of the pole
    State state = State::HOME;
    std::uint32_t carrier = 0;
    float returnTimer = 0.0f; // while dropped

    bool operator==(const Flag&) const = default;
};

// Stats derived from the loadout (chassis + passive accessories).
struct TankStats
{
    float maxHitPoints = 100.0f;
    float capacitor = 100.0f;
    float recharge = 15.0f;
    float speedMultiplier = 1.0f;
    float pickupRadius = 2.5f;
    std::array<int, WEAPON_SLOTS> maxAmmo{0, 0};
};

struct Tank
{
    std::uint32_t id = 0;
    int team = 0;
    std::string name;          // player or bot name (set by the server)
    std::uint8_t rankTier = 0; // the player's season rank tier (0 = none; 1 Bronze ... 5 Diamond)

    // Match statistics.
    int score = 0;
    int kills = 0;
    int deaths = 0;
    int captures = 0;

    // Build. The pointers and stats are derived from `loadout` (see ApplyLoadout).
    Loadout loadout;
    const ChassisDef* chassis = nullptr;
    std::array<const WeaponDef*, WEAPON_SLOTS> weapons{nullptr, nullptr};
    std::vector<const AccessoryDef*> passives;
    const AccessoryDef* active = nullptr;
    TankStats stats;

    glm::vec3 position{0.0f}; // bottom centre of the hull
    glm::vec3 velocity{0.0f};
    float hullYaw = 0.0f;
    float aimYaw = 0.0f;
    float aimPitch = 0.0f;
    bool grounded = false;

    float hitPoints = 0.0f;
    float charge = 0.0f;
    std::array<float, WEAPON_SLOTS> cooldown{0.0f, 0.0f};
    std::array<int, WEAPON_SLOTS> ammo{0, 0};
    bool activeOn = false;       // active accessory running this tick
    bool activeHeld = false;     // the key was held last tick (edge detection)
    float activeCooldown = 0.0f; // Drone Turret
    bool shieldUp = false;       // Directional Shield raised this tick
    bool jammed = false;         // inside an enemy jammer: no sensors or lock-ons
    float markedTimer = 0.0f;    // Target Designator mark
    int markedByTeam = -1;
    std::uint32_t markedBy = 0;
    bool alive = false;
    float respawnTimer = 0.0f;
    // Its player has just joined: not in the world until they fire (AddTank).
    bool waiting = false;
    // Client side: an enemy this client can't see. Only its roster entry (name,
    // team, build, score, alive) is known; position and motion are not.
    bool hidden = false;

    std::optional<Loadout> pendingLoadout; // server only: applied at the next spawn
    bool bot = false;                      // server only: a bot drives it
    bool holdFire = false;                 // server only: the press that spawned it isn't a shot, until let go
    // Server only: seconds before its build may change in the spawn zone
    // (recently fought or refitted), and who hurt it last, how long ago.
    float refitLock = 0.0f;
    std::uint32_t lastHitBy = 0;
    float lastHitTimer = 0.0f;

    [[nodiscard]] glm::vec3 TurretPivot() const;
    [[nodiscard]] glm::vec3 Muzzle() const;
    [[nodiscard]] glm::vec3 AimDirection() const;
    [[nodiscard]] CollisionBox Hitbox() const;
    [[nodiscard]] bool EffectOn(AccessoryEffect effect) const
    {
        return activeOn && active && active->effect == effect;
    }
};

// Sets the tank's loadout and everything derived from it. Returns false if an
// id is unknown (slot rules are not checked: see ValidateLoadout).
bool ApplyLoadout(const Defs& defs, const Loadout& loadout, Tank& tank);

struct Projectile
{
    std::uint32_t id = 0;
    std::uint32_t owner = 0; // tank credited with hits
    int team = 0;
    const WeaponDef* weapon = nullptr;
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    float timeLeft = 0.0f;
    float damage = 0.0f; // direct hit
    float splashDamage = 0.0f;
    float radius = 0.1f;
    std::uint32_t rewindTicks = 0;  // lag compensation, see TankInput
    std::uint32_t homingTarget = 0; // tank id, 0 = none
};

// Drone Turret: a stationary gun that shoots at enemies until it expires.
struct Drone
{
    std::uint32_t id = 0;
    std::uint32_t owner = 0;
    int team = 0;
    const AccessoryDef* def = nullptr;
    const WeaponDef* weapon = nullptr;
    glm::vec3 position{0.0f}; // bottom centre
    float aimYaw = 0.0f;
    float hitPoints = 0.0f;
    float timeLeft = 0.0f;
    float cooldown = 0.0f;

    [[nodiscard]] CollisionBox Hitbox() const;
    [[nodiscard]] glm::vec3 Muzzle() const;
};

struct Pickup
{
    std::uint32_t id = 0;
    PickupType type = PickupType::ARMOR;
    glm::vec3 position{0.0f};
    float timeLeft = 0.0f; // drops expire; < 0 = never (spawners)
    int spawner = -1;      // index into the world's spawners, -1 for drops
};

struct Target
{
    Guid entity;
    CollisionBox box;
    float maxHitPoints = 100.0f;
    float hitPoints = 100.0f;
    float respawnTime = 3.0f;
    float respawnTimer = 0.0f;
    bool alive = true;
};

struct SpawnPoint
{
    glm::vec3 position{0.0f};
    float yaw = 0.0f;
    int team = 0;
    float radius = 10.0f;
};

struct PickupSpawner
{
    glm::vec3 position{0.0f};
    PickupType type = PickupType::ARMOR;
    float respawnTime = 20.0f;
    float timer = 0.0f; // counts down while the pickup is gone
    bool present = true;
};

struct Solid
{
    Guid entity;
    CollisionShape shape; // where it is now (a mover's: at the world's current tick)
    std::string material;
    bool visible = true; // false for a model's colliders: the model is drawn instead
    int mover = -1;      // index into World::Movers(), -1 = static
};

// What changes a mover's motion: everything else is fixed by the map, so this
// is all a snapshot carries for it.
struct MoverState
{
    std::uint32_t startTick = 0; // tick its run began; moved on a tick whenever it is blocked
    bool running = false;        // loops and ping-pongs always; triggered movers while cycling
    bool operator==(const MoverState&) const = default;
};

// A mover's displacement from its rest pose: a turn about its pivot (the
// entity's rest position), then an offset.
struct MoverPose
{
    glm::vec3 offset{0.0f}; // world space
    float yaw = 0.0f;       // radians
    bool operator==(const MoverPose&) const = default;
};

// An entity moving along a path of keyframes (see MoverComponent). Its pose is
// a function of the tick and its state, so server and client place it alike.
struct Mover
{
    struct Part
    {
        std::uint32_t solid = 0; // index into World::Solids()
        CollisionShape rest;     // the solid at the rest pose
    };
    Guid entity;
    std::size_t entityIndex = 0; // into the map's entities
    MoverMode mode = MoverMode::LOOP;
    std::vector<MoverKey> path;
    std::uint32_t pathTicks = 1; // duration of the path
    std::uint32_t holdTicks = 0; // triggered: time at the end
    glm::vec3 pivot{0.0f};
    float restYaw = 0.0f; // radians
    std::vector<Part> parts;
    MoverState state;
    bool blocked = false; // the last step stopped it (it would have crushed a tank)

    // Pose at a (fractional) tick, for this state.
    [[nodiscard]] MoverPose PoseAt(double tick) const;
    // Where a point fixed to the mover's rest pose is at `pose`, and back.
    [[nodiscard]] glm::vec3 Apply(const MoverPose& pose, const glm::vec3& restPoint) const;
    [[nodiscard]] glm::vec3 Unapply(const MoverPose& pose, const glm::vec3& point) const;
    [[nodiscard]] CollisionShape PartAt(const Part& part, const MoverPose& pose) const;
    // Triggered: ticks from a start until it is back at rest.
    [[nodiscard]] std::uint32_t CycleTicks() const
    {
        return 2 * pathTicks + holdTicks;
    }
};

// A zone that starts triggered movers while a tank it accepts is inside.
struct TriggerZone
{
    Guid entity;
    std::size_t entityIndex = 0;
    CollisionShape zone;
    int team = -1;                     // -1 = any
    std::vector<std::uint32_t> movers; // indices into World::Movers()
    std::vector<std::uint32_t> inside; // tank ids, sorted
};

struct SimEvent
{
    enum class Type : std::uint8_t
    {
        SHOT_FIRED,       // a = tank, weapon, position = muzzle
        PROJECTILE_HIT,   // a = projectile owner, weapon, position = impact
        TANK_DAMAGED,     // a = victim, b = attacker, amount
        TANK_DESTROYED,   // a = victim, b = attacker; index = UNSEEN if the client wasn't told where
        TANK_SPAWNED,     // a = tank
        TARGET_DAMAGED,   // index = target, b = attacker, amount
        TARGET_DESTROYED, // index = target, b = attacker
        TARGET_RESPAWNED, // index = target
        EXPLOSION,        // a = owner, weapon, position, amount = radius
        BEAM,             // a = shooter, weapon, position -> end
        SHIELD_BLOCKED,   // a = protected tank, position
        HEALED,           // a = healed tank, b = healer, amount
        TANK_MARKED,      // a = marked tank, b = designator's tank
        PICKUP_COLLECTED, // a = tank, index = PickupType, position
        DRONE_DEPLOYED,   // a = owner, position
        DRONE_DESTROYED,  // a = owner, position
        AREA_EFFECT,      // a = tank, weapon, position, amount = radius (Repair Field)
        LOADOUT_CHANGED,  // a = tank
        FLAG_TAKEN,       // a = tank, index = flag's team, position
        FLAG_DROPPED,     // a = tank that dropped it, index = flag's team, position
        FLAG_RETURNED,    // a = tank that returned it (0 = timed out), index = flag's team
        FLAG_CAPTURED,    // a = tank, index = captured flag's team, b = capturing team
        MATCH_ENDED,      // a = winning tank (free-for-all), index = winning team + 1 (0 = none/draw)
        MATCH_STARTED,    // index = match number
        TRIGGER_ENTERED,  // a = tank, index = trigger (server only: not sent to clients)
        TRIGGER_LEFT,     // a = tank, index = trigger (server only)
        LAST = TRIGGER_LEFT,
    };
    static constexpr std::uint16_t NO_WEAPON = 0xFFFF;
    static constexpr std::size_t UNSEEN = 1;

    Type type{};
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    std::size_t index = 0;
    float amount = 0.0f;
    glm::vec3 position{0.0f};
    glm::vec3 end{0.0f};
    std::uint16_t weapon = NO_WEAPON;
};

enum class LoadoutChange
{
    APPLIED,
    PENDING,
    INVALID,
    REFUSED /* by a script's hook.allow_loadout */
};

// A message a script shows on players' screens.
struct ScriptMessage
{
    enum class To : std::uint8_t
    {
        TANK,
        TEAM,
        ALL
    };
    To to = To::ALL;
    std::uint32_t tank = 0; // To::Tank
    int team = -1;          // To::Team
    std::string text;
};
inline constexpr std::size_t MAX_SCRIPT_MESSAGE_LENGTH = 200;  // longer texts are cut
inline constexpr std::size_t MAX_SCRIPT_MESSAGES_PER_TICK = 8; // more are dropped (and logged)

class WorldScripts;

class World
{
public:
    World(const Defs& defs, const Map& map, WorldRules rules = {});
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    // Adds a tank and spawns it immediately. Returns its id, or 0 if the
    // loadout names unknown parts (slot rules are the caller's job). Scripts
    // hear of it (player_joined, tank_spawned) at the next step.
    // With a spawnDelay it is added destroyed and spawns that many seconds later.
    // `waiting`: it spawns once its player fires (and the delay is over), and
    // can change its loadout freely until then.
    std::uint32_t AddTank(const Loadout& loadout, int team = 0, float spawnDelay = 0.0f, bool waiting = false);
    // Convenience: the chassis with just a main weapon (tests, tools).
    std::uint32_t AddTank(const std::string& chassisId, const std::string& mainWeaponId, int team = 0);
    void RemoveTank(std::uint32_t id);
    // Call before RemoveTank() for a player who leaves: a tank an enemy hurt
    // in the last ESCAPE_SECONDS is destroyed by that enemy, so leaving isn't
    // a way out of a lost fight. True if it was.
    bool ForfeitTank(std::uint32_t id);
    void SetInput(std::uint32_t tankId, const TankInput& input);
    // Applied at once if the tank is waiting to spawn, or alive inside its spawn zone (a full refit)
    // and hasn't fired, been hurt (REFIT_COMBAT_SECONDS) or changed its build
    // (REFIT_SECONDS) just now; otherwise as soon as all that holds, or at its
    // next respawn. Asking for the build it has changes nothing: no refit.
    LoadoutChange RequestLoadout(std::uint32_t tankId, const Loadout& loadout);
    [[nodiscard]] bool InSpawnZone(const Tank& tank) const;

    // Advances the simulation by `dt` seconds (call at a fixed rate).
    void Step(float dt);

    enum FireFlags : unsigned
    {
        FIRED_MAIN = 1,
        FIRED_ALT = 2,
        DEPLOY_DRONE = 4
    };
    // Applies one tick of input to a live tank: aim, active accessory, movement
    // and collisions, capacitor, cooldowns and ammo. Returns FireFlags for the
    // shots and deployments it paid for (the caller creates them). Reads only
    // map geometry and targets, so clients use it to predict their own tank.
    unsigned AdvanceTank(Tank& tank, const TankInput& input, float dt) const;

    // Client side: mirror server-authoritative target state (blocks movement).
    void SetTargetState(std::size_t index, bool alive, float hitPoints);
    // Client side: mirror a mover's state from a snapshot.
    void SetMoverState(std::size_t index, const MoverState& state);
    // Client side, predicting its own tank: moves it as the movers going from
    // `tick` to tick + 1 carry or push it (as the server's step does, without
    // the blocking: that arrives in snapshots), and puts the movers' solids
    // at tick + 1 for AdvanceTank to collide with.
    void PredictMovers(Tank& tank, std::uint64_t tick);
    // Puts every mover's solids at their pose at `tick`.
    void PoseMovers(std::uint64_t tick);
    // A solid's shape at a fractional tick (drawing movers smoothly).
    [[nodiscard]] CollisionShape SolidShapeAt(std::size_t solid, double tick) const;
    // The mover moving a map entity, or -1.
    [[nodiscard]] int MoverOfEntity(std::size_t entityIndex) const;

    void SetTankName(std::uint32_t id, std::string name);
    void SetTankRankTier(std::uint32_t id, std::uint8_t tier);
    void SetTankBot(std::uint32_t id, bool bot);

    // Scripts (server side): the room's rules as node-graph programs, run in
    // layers (see script/Runtime.h): the mode's script (Defs::modeScripts,
    // unless WorldRules::modeScript is off), then `layers` (map, overrides).
    // Events they handle run at safe points in each step; hooks are asked on
    // the spot. Replaces any scripts set before; the next step raises
    // event.match_started. A World runs its mode's script from the start.
    void SetScripts(std::vector<std::shared_ptr<const script::Program>> layers);
    [[nodiscard]] bool Scripted() const
    {
        return m_scripts != nullptr;
    }
    // Messages scripts showed to players since the last call.
    std::vector<ScriptMessage> TakeScriptMessages();
    // Where script errors and debug.log lines go (default: the log). Repeats
    // of the same error are held back for a while.
    void SetScriptLog(std::function<void(bool error, const std::string& line)> sink);
    [[nodiscard]] std::size_t ScriptErrorCount() const;
    [[nodiscard]] const script::Runtime* ScriptRuntime() const;
    [[nodiscard]] script::Runtime* ScriptRuntime();
    // A debugger has the scripts paused: Step() does nothing until they resume.
    [[nodiscard]] bool ScriptsPaused() const;

    // Distance along the ray to the first solid hit (map boxes, live targets,
    // tanks other than `ignoreTank`, the ground), capped at maxDistance.
    [[nodiscard]] float Raycast(const glm::vec3& origin, const glm::vec3& dir, float maxDistance,
                                std::uint32_t ignoreTank = 0) const;
    // Like raycast but against map geometry only.
    [[nodiscard]] float RaycastStatic(const glm::vec3& origin, const glm::vec3& dir, float maxDistance) const;
    // Like RaycastStatic, but a ramp a tank can drive up doesn't stop the ray
    // where it enters through the slope (bots' steering feelers).
    [[nodiscard]] float RaycastDrive(const glm::vec3& origin, const glm::vec3& dir, float maxDistance) const;
    // A ramp gentle enough to drive up (movement.maxSlope).
    [[nodiscard]] bool Walkable(const CollisionShape& shape) const;

    // Where a lobbed shot (a projectile with gravity) fired now by `tank` from
    // its muzzle along its aim would go, tick by tick as StepProjectiles flies
    // it: `path` (a point per tick, from the muzzle) and `end`, where it hits
    // the ground, the map or a target, or bursts when its fuse runs out
    // (`burst`). Tanks and drones are left out: they move.
    struct LobPrediction
    {
        std::vector<glm::vec3> path;
        glm::vec3 end{0.0f};
        bool burst = false;
    };
    [[nodiscard]] LobPrediction PredictLob(const Tank& tank, const WeaponDef& weapon) const;

    // True if nothing that blocks shots (map boxes, live targets) lies between a and b.
    [[nodiscard]] bool LineOfSight(const glm::vec3& a, const glm::vec3& b) const;
    // Like LineOfSight, but tells what blocked it (one of the shapes, if more than one).
    [[nodiscard]] bool LineOfSight(const glm::vec3& a, const glm::vec3& b, CollisionShape* blocker) const;

    [[nodiscard]] bool IsEnemy(int teamA, std::uint32_t idA, int teamB, std::uint32_t idB) const;

    [[nodiscard]] const std::vector<Tank>& Tanks() const
    {
        return m_tanks;
    }
    [[nodiscard]] const Tank* FindTank(std::uint32_t id) const;
    [[nodiscard]] const std::vector<Projectile>& Projectiles() const
    {
        return m_projectiles;
    }
    [[nodiscard]] const std::vector<Drone>& Drones() const
    {
        return m_drones;
    }
    [[nodiscard]] const std::vector<Pickup>& Pickups() const
    {
        return m_pickups;
    }
    [[nodiscard]] const std::vector<Target>& Targets() const
    {
        return m_targets;
    }
    [[nodiscard]] const std::vector<Solid>& Solids() const
    {
        return m_solids;
    }
    [[nodiscard]] const std::vector<Mover>& Movers() const
    {
        return m_movers;
    }
    [[nodiscard]] const std::vector<TriggerZone>& Triggers() const
    {
        return m_triggers;
    }
    [[nodiscard]] const std::vector<SpawnPoint>& SpawnPoints() const
    {
        return m_spawns;
    }
    [[nodiscard]] const Map& GetMap() const
    {
        return m_map;
    }
    [[nodiscard]] const Defs& GetDefs() const
    {
        return m_defs;
    }
    [[nodiscard]] const WorldRules& Rules() const
    {
        return m_rules;
    }
    [[nodiscard]] const MatchState& Match() const
    {
        return m_match;
    }
    [[nodiscard]] const std::vector<Flag>& Flags() const
    {
        return m_flags;
    }
    [[nodiscard]] bool Playing() const
    {
        return m_match.phase == MatchPhase::PLAYING;
    }
    // Flag carried by this tank, or nullptr.
    [[nodiscard]] const Flag* CarriedFlag(std::uint32_t tankId) const;
    [[nodiscard]] std::uint64_t TickCount() const
    {
        return m_tick;
    }

    // Events produced by the most recent Step().
    [[nodiscard]] const std::vector<SimEvent>& Events() const
    {
        return m_events;
    }

    // Test hooks.
    void SetTankState(std::uint32_t id, const glm::vec3& position, float hullYaw);
    void SetTeamScore(int team, int score);
    void EndMatchNow(); // as if the time limit ran out (the scripts pick the winner)
    void SpawnPickup(PickupType type, const glm::vec3& position);

private:
    friend class WorldScripts;
    struct HitboxRecord
    {
        std::uint32_t id;
        CollisionBox box;
        bool alive;
    };
    struct RayHit
    {
        enum class Kind
        {
            NONE,
            GROUND,
            SOLID,
            TARGET,
            TANK,
            DRONE
        } kind = Kind::NONE;
        std::size_t index = 0;
        float distance = 0.0f;
    };

    Tank* FindTankMutable(std::uint32_t id);
    void SpawnTank(Tank& tank);
    void Refit(Tank& tank);
    void ChangeLoadout(Tank& tank, const Loadout& loadout);
    void StepTank(Tank& tank, const TankInput& input, float dt);
    void MoveTank(Tank& tank, float dt) const;
    void FireWeapon(Tank& tank, int slot, const TankInput& input);
    void DeployDrone(Tank& tank);
    std::uint32_t FindLockTarget(const Tank& shooter, const WeaponDef& weapon) const;
    void RecordHitboxHistory();
    const std::vector<HitboxRecord>* RewoundHitboxes(std::uint32_t rewindTicks) const;
    RayHit CastRay(const glm::vec3& origin, const glm::vec3& dir, float maxDistance, std::uint32_t ignoreTank,
                   std::uint32_t rewindTicks) const;
    void StepProjectiles(float dt);
    void StepDrones(float dt);
    void StepTriggers();
    void StepMovers();
    void StartMover(Mover& mover);
    void StopMover(Mover& mover);
    // Where movers going from `from` to `to` put a tank: carried if it stands
    // on the mover, pushed if the mover moves into it. nullopt: untouched.
    struct MoverPush
    {
        glm::vec3 position{0.0f};
        float yaw = 0.0f; // added to the hull
    };
    [[nodiscard]] std::optional<MoverPush> GetMoverPush(const Tank& tank, const Mover& mover, const MoverPose& from,
                                                        const MoverPose& to) const;
    // True if a tank fits at `position` (nothing but mover `ignore` in the way).
    [[nodiscard]] bool TankFits(const Tank& tank, const glm::vec3& position, std::size_t ignore) const;
    void StepPickups(float dt);
    void StepTargets(float dt);
    void UpdateJamming();
    void Explode(const glm::vec3& center, float radius, float damage, std::uint32_t owner, int team,
                 const WeaponDef* weapon, std::uint32_t excludeTank);
    // Damage from `owner` (team `team`) arriving from `source`. Handles friendly
    // fire, shields and death.
    void ApplyDamage(Tank& victim, float amount, std::uint32_t owner, int team, const glm::vec3& source);
    void DamageTarget(std::size_t index, float amount, std::uint32_t owner, const glm::vec3& at);
    void DamageDrone(std::size_t index, float amount, std::uint32_t owner, int team);
    void KillTank(Tank& victim, std::uint32_t attacker);
    void Heal(Tank& tank, float amount, std::uint32_t healer);
    bool CanDamage(std::uint32_t owner, int team, const Tank& victim) const;
    float Random01();
    std::uint32_t NextRandom();
    // Runs the script events queued so far.
    void FlushScripts();
    void AddPickup(PickupType type, const glm::vec3& position, float timeLeft, int spawner);
    bool Collect(Tank& tank, PickupType type);

    // Match flow.
    void StepMatch(float dt);
    void StepFlags(float dt);
    void DropFlag(const Tank& tank);
    void ReturnFlag(Flag& flag, std::uint32_t by);
    // A flag can't stay with a carrier who died or left: dropped where it is.
    void DropOrphanedFlags();
    void EndMatch();
    void StartMatch();

    // Calls fn(const CollisionShape&) for every map solid whose footprint may
    // overlap the circle, then for every live target, in map order.
    template <class Fn>
    void ForEachBlockerNear(glm::vec2 center, float radius, Fn&& fn) const;
    // The same for everything a sphere of `radius` swept from a to b may touch.
    template <class Fn>
    void ForEachBlockerAlong(const glm::vec3& a, const glm::vec3& b, float radius, Fn&& fn) const;
    // Map solids only: fn(const Solid&).
    template <class Fn>
    void ForEachSolidAlong(const glm::vec3& a, const glm::vec3& b, float radius, Fn&& fn) const;
    // The height a tank's footprint centred at xz meets on this shape: a
    // walkable ramp's surface there, else the shape's top.
    [[nodiscard]] float TopFor(const CollisionShape& shape, glm::vec2 xz) const;
    [[nodiscard]] float RaycastStaticImpl(const glm::vec3& origin, const glm::vec3& dir, float maxDistance,
                                          bool climbRamps) const;
    // Grid query results; a stack, because queries can nest.
    std::vector<std::uint32_t>& GetScratch() const;

    const Defs& m_defs;
    Map m_map;
    WorldRules m_rules;
    std::vector<Solid> m_solids;
    SolidGrid m_grid;                         // static solids only
    std::vector<std::uint32_t> m_gridSolids;  // grid index -> solid index
    std::vector<std::uint32_t> m_moverSolids; // solids that move, ascending
    std::vector<Mover> m_movers;
    std::vector<TriggerZone> m_triggers;
    mutable std::deque<std::vector<std::uint32_t>> m_scratch; // deque: growing it keeps references valid
    mutable std::size_t m_scratchDepth = 0;
    std::vector<Target> m_targets;
    std::vector<SpawnPoint> m_spawns;
    std::vector<PickupSpawner> m_spawners;
    std::vector<Tank> m_tanks;
    std::vector<TankInput> m_inputs; // parallel to m_tanks
    std::vector<Projectile> m_projectiles;
    std::vector<Drone> m_drones;
    std::vector<Pickup> m_pickups;
    std::vector<SimEvent> m_events;
    MatchState m_match;
    std::vector<Flag> m_flags;
    std::vector<float> m_flagDroppedFor; // seconds each flag has lain dropped (scripts decide when it goes home)

    // Tank hitboxes after each recent tick, newest last (key = tick count).
    std::vector<std::pair<std::uint64_t, std::vector<HitboxRecord>>> m_hitboxHistory;
    std::uint32_t m_nextTankId = 1;
    std::uint32_t m_nextProjectileId = 1;
    std::uint32_t m_nextDroneId = 1;
    std::uint32_t m_nextPickupId = 1;
    std::size_t m_nextSpawn = 0;
    std::uint64_t m_tick = 0;
    std::uint32_t m_rng = 0x2545F491u;
    std::unique_ptr<WorldScripts> m_scripts;
    std::vector<ScriptMessage> m_scriptMessages;
    bool m_inStep = false;
};

} // namespace tg::sim
