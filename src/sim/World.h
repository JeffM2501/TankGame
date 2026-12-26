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

namespace tg::script {
struct Program;
class Runtime;
} // namespace tg::script

namespace tg::sim {

// One tick of player intent. Aim angles are absolute (world space), which keeps
// them idempotent when resent over the network.
struct TankInput {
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
inline constexpr std::uint32_t kMaxRewindTicks = 20;
// Seconds before a build may change in the spawn zone: after firing or being
// hurt, and after the last change. Without them, changing back and forth
// would be endless armor and ammo.
inline constexpr float kRefitCombatSeconds = 3.0f;
inline constexpr float kRefitSeconds = 5.0f;
// Leaving this soon after an enemy's hit counts as being destroyed by it.
inline constexpr float kEscapeSeconds = 5.0f;
inline constexpr int kWeaponSlots = 2; // main, alternate

// Room rules that change how the simulation treats tanks. The World makes
// them consistent: free-for-all always has 1 team, and 1 team means free-for-all.
struct WorldRules {
    int teams = 2;             // 1 = free-for-all (everyone is an enemy)
    bool friendlyFire = false; // teammates can damage each other
    GameMode mode = GameMode::TeamDeathmatch;
    int scoreLimit = 0;        // see ModeLimits; 0 = none
    float timeLimit = 0.0f;    // seconds; 0 = none
    // Run the mode's rules (Defs::modeScripts) as the scripts' bottom layer.
    // Off for worlds that never step on their own (client prediction).
    bool modeScript = true;
};

enum class MatchPhase : std::uint8_t { Playing = 0, Intermission = 1 };

struct MatchState {
    MatchPhase phase = MatchPhase::Playing;
    float elapsed = 0.0f;          // seconds played in this match
    float intermissionLeft = 0.0f; // seconds until the next match starts
    std::array<int, kMaxTeams> teamScores{};
    int winnerTeam = -1;           // last match's winning team, -1 = none or draw
    std::uint32_t winnerTank = 0;  // last free-for-all match's winner, 0 = draw
    std::uint32_t number = 1;      // counts matches played in this room

    bool operator==(const MatchState&) const = default;
};

struct Flag {
    enum class State : std::uint8_t { Home = 0, Carried = 1, Dropped = 2 };
    int team = 0;
    glm::vec3 home{0.0f};     // base: where it returns to and where its team captures
    glm::vec3 position{0.0f}; // bottom of the pole
    State state = State::Home;
    std::uint32_t carrier = 0;
    float returnTimer = 0.0f; // while dropped

    bool operator==(const Flag&) const = default;
};

// Stats derived from the loadout (chassis + passive accessories).
struct TankStats {
    float maxHitPoints = 100.0f;
    float capacitor = 100.0f;
    float recharge = 15.0f;
    float speedMultiplier = 1.0f;
    float pickupRadius = 2.5f;
    std::array<int, kWeaponSlots> maxAmmo{0, 0};
};

struct Tank {
    std::uint32_t id = 0;
    int team = 0;
    std::string name; // player or bot name (set by the server)
    std::uint8_t rankTier = 0; // the player's season rank tier (0 = none; 1 Bronze ... 5 Diamond)

    // Match statistics.
    int score = 0;
    int kills = 0;
    int deaths = 0;
    int captures = 0;

    // Build. The pointers and stats are derived from `loadout` (see applyLoadout).
    Loadout loadout;
    const ChassisDef* chassis = nullptr;
    std::array<const WeaponDef*, kWeaponSlots> weapons{nullptr, nullptr};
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
    std::array<float, kWeaponSlots> cooldown{0.0f, 0.0f};
    std::array<int, kWeaponSlots> ammo{0, 0};
    bool activeOn = false;        // active accessory running this tick
    bool activeHeld = false;      // the key was held last tick (edge detection)
    float activeCooldown = 0.0f;  // Drone Turret
    bool shieldUp = false;        // Directional Shield raised this tick
    bool jammed = false;          // inside an enemy jammer: no sensors or lock-ons
    float markedTimer = 0.0f;     // Target Designator mark
    int markedByTeam = -1;
    std::uint32_t markedBy = 0;
    bool alive = false;
    float respawnTimer = 0.0f;
    // Client side: an enemy this client can't see. Only its roster entry (name,
    // team, build, score, alive) is known; position and motion are not.
    bool hidden = false;

    std::optional<Loadout> pendingLoadout; // server only: applied at the next spawn
    bool bot = false;                      // server only: a bot drives it
    // Server only: seconds before its build may change in the spawn zone
    // (recently fought or refitted), and who hurt it last, how long ago.
    float refitLock = 0.0f;
    std::uint32_t lastHitBy = 0;
    float lastHitTimer = 0.0f;

    [[nodiscard]] glm::vec3 turretPivot() const;
    [[nodiscard]] glm::vec3 muzzle() const;
    [[nodiscard]] glm::vec3 aimDirection() const;
    [[nodiscard]] CollisionBox hitbox() const;
    [[nodiscard]] bool effectOn(AccessoryEffect effect) const { return activeOn && active && active->effect == effect; }
};

// Sets the tank's loadout and everything derived from it. Returns false if an
// id is unknown (slot rules are not checked: see validateLoadout).
bool applyLoadout(const Defs& defs, const Loadout& loadout, Tank& tank);

struct Projectile {
    std::uint32_t id = 0;
    std::uint32_t owner = 0; // tank credited with hits
    int team = 0;
    const WeaponDef* weapon = nullptr;
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    float timeLeft = 0.0f;
    float damage = 0.0f;       // direct hit
    float splashDamage = 0.0f;
    float radius = 0.1f;
    std::uint32_t rewindTicks = 0;  // lag compensation, see TankInput
    std::uint32_t homingTarget = 0; // tank id, 0 = none
};

// Drone Turret: a stationary gun that shoots at enemies until it expires.
struct Drone {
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

    [[nodiscard]] CollisionBox hitbox() const;
    [[nodiscard]] glm::vec3 muzzle() const;
};

struct Pickup {
    std::uint32_t id = 0;
    PickupType type = PickupType::Armor;
    glm::vec3 position{0.0f};
    float timeLeft = 0.0f; // drops expire; < 0 = never (spawners)
    int spawner = -1;      // index into the world's spawners, -1 for drops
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
    float radius = 10.0f;
};

struct PickupSpawner {
    glm::vec3 position{0.0f};
    PickupType type = PickupType::Armor;
    float respawnTime = 20.0f;
    float timer = 0.0f; // counts down while the pickup is gone
    bool present = true;
};

struct Solid {
    Guid entity;
    CollisionShape shape; // where it is now (a mover's: at the world's current tick)
    std::string material;
    bool visible = true; // false for a model's colliders: the model is drawn instead
    int mover = -1;      // index into World::movers(), -1 = static
};

// What changes a mover's motion: everything else is fixed by the map, so this
// is all a snapshot carries for it.
struct MoverState {
    std::uint32_t startTick = 0; // tick its run began; moved on a tick whenever it is blocked
    bool running = false;        // loops and ping-pongs always; triggered movers while cycling
    bool operator==(const MoverState&) const = default;
};

// A mover's displacement from its rest pose: a turn about its pivot (the
// entity's rest position), then an offset.
struct MoverPose {
    glm::vec3 offset{0.0f}; // world space
    float yaw = 0.0f;       // radians
    bool operator==(const MoverPose&) const = default;
};

// An entity moving along a path of keyframes (see MoverComponent). Its pose is
// a function of the tick and its state, so server and client place it alike.
struct Mover {
    struct Part {
        std::uint32_t solid = 0; // index into World::solids()
        CollisionShape rest;     // the solid at the rest pose
    };
    Guid entity;
    std::size_t entityIndex = 0; // into the map's entities
    MoverMode mode = MoverMode::Loop;
    std::vector<MoverKey> path;
    std::uint32_t pathTicks = 1; // duration of the path
    std::uint32_t holdTicks = 0; // triggered: time at the end
    glm::vec3 pivot{0.0f};
    float restYaw = 0.0f; // radians
    std::vector<Part> parts;
    MoverState state;
    bool blocked = false; // the last step stopped it (it would have crushed a tank)

    // Pose at a (fractional) tick, for this state.
    [[nodiscard]] MoverPose poseAt(double tick) const;
    // Where a point fixed to the mover's rest pose is at `pose`, and back.
    [[nodiscard]] glm::vec3 apply(const MoverPose& pose, const glm::vec3& restPoint) const;
    [[nodiscard]] glm::vec3 unapply(const MoverPose& pose, const glm::vec3& point) const;
    [[nodiscard]] CollisionShape partAt(const Part& part, const MoverPose& pose) const;
    // Triggered: ticks from a start until it is back at rest.
    [[nodiscard]] std::uint32_t cycleTicks() const { return 2 * pathTicks + holdTicks; }
};

// A zone that starts triggered movers while a tank it accepts is inside.
struct TriggerZone {
    Guid entity;
    std::size_t entityIndex = 0;
    CollisionShape zone;
    int team = -1; // -1 = any
    std::vector<std::uint32_t> movers; // indices into World::movers()
    std::vector<std::uint32_t> inside; // tank ids, sorted
};

struct SimEvent {
    enum class Type : std::uint8_t {
        ShotFired,       // a = tank, weapon, position = muzzle
        ProjectileHit,   // a = projectile owner, weapon, position = impact
        TankDamaged,     // a = victim, b = attacker, amount
        TankDestroyed,   // a = victim, b = attacker; index = kUnseen if the client wasn't told where
        TankSpawned,     // a = tank
        TargetDamaged,   // index = target, b = attacker, amount
        TargetDestroyed, // index = target, b = attacker
        TargetRespawned, // index = target
        Explosion,       // a = owner, weapon, position, amount = radius
        Beam,            // a = shooter, weapon, position -> end
        ShieldBlocked,   // a = protected tank, position
        Healed,          // a = healed tank, b = healer, amount
        TankMarked,      // a = marked tank, b = designator's tank
        PickupCollected, // a = tank, index = PickupType, position
        DroneDeployed,   // a = owner, position
        DroneDestroyed,  // a = owner, position
        AreaEffect,      // a = tank, weapon, position, amount = radius (Repair Field)
        LoadoutChanged,  // a = tank
        FlagTaken,       // a = tank, index = flag's team, position
        FlagDropped,     // a = tank that dropped it, index = flag's team, position
        FlagReturned,    // a = tank that returned it (0 = timed out), index = flag's team
        FlagCaptured,    // a = tank, index = captured flag's team, b = capturing team
        MatchEnded,      // a = winning tank (free-for-all), index = winning team + 1 (0 = none/draw)
        MatchStarted,    // index = match number
        TriggerEntered,  // a = tank, index = trigger (server only: not sent to clients)
        TriggerLeft,     // a = tank, index = trigger (server only)
        Last = TriggerLeft,
    };
    static constexpr std::uint16_t kNoWeapon = 0xFFFF;
    static constexpr std::size_t kUnseen = 1;

    Type type{};
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    std::size_t index = 0;
    float amount = 0.0f;
    glm::vec3 position{0.0f};
    glm::vec3 end{0.0f};
    std::uint16_t weapon = kNoWeapon;
};

enum class LoadoutChange { Applied, Pending, Invalid, Refused /* by a script's hook.allow_loadout */ };

// A message a script shows on players' screens.
struct ScriptMessage {
    enum class To : std::uint8_t { Tank, Team, All };
    To to = To::All;
    std::uint32_t tank = 0; // To::Tank
    int team = -1;          // To::Team
    std::string text;
};
inline constexpr std::size_t kMaxScriptMessageLength = 200; // longer texts are cut
inline constexpr std::size_t kMaxScriptMessagesPerTick = 8; // more are dropped (and logged)

class WorldScripts;

class World {
public:
    World(const Defs& defs, const Map& map, WorldRules rules = {});
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    // Adds a tank and spawns it immediately. Returns its id, or 0 if the
    // loadout names unknown parts (slot rules are the caller's job). Scripts
    // hear of it (player_joined, tank_spawned) at the next step.
    // With a spawnDelay it is added destroyed and spawns that many seconds later.
    std::uint32_t addTank(const Loadout& loadout, int team = 0, float spawnDelay = 0.0f);
    // Convenience: the chassis with just a main weapon (tests, tools).
    std::uint32_t addTank(const std::string& chassisId, const std::string& mainWeaponId, int team = 0);
    void removeTank(std::uint32_t id);
    // Call before removeTank() for a player who leaves: a tank an enemy hurt
    // in the last kEscapeSeconds is destroyed by that enemy, so leaving isn't
    // a way out of a lost fight. True if it was.
    bool forfeitTank(std::uint32_t id);
    void setInput(std::uint32_t tankId, const TankInput& input);
    // Applied at once if the tank is alive inside its spawn zone (a full refit)
    // and hasn't fired, been hurt (kRefitCombatSeconds) or changed its build
    // (kRefitSeconds) just now; otherwise as soon as all that holds, or at its
    // next respawn. Asking for the build it has changes nothing: no refit.
    LoadoutChange requestLoadout(std::uint32_t tankId, const Loadout& loadout);
    [[nodiscard]] bool inSpawnZone(const Tank& tank) const;

    // Advances the simulation by `dt` seconds (call at a fixed rate).
    void step(float dt);

    enum FireFlags : unsigned { kFiredMain = 1, kFiredAlt = 2, kDeployDrone = 4 };
    // Applies one tick of input to a live tank: aim, active accessory, movement
    // and collisions, capacitor, cooldowns and ammo. Returns FireFlags for the
    // shots and deployments it paid for (the caller creates them). Reads only
    // map geometry and targets, so clients use it to predict their own tank.
    unsigned advanceTank(Tank& tank, const TankInput& input, float dt) const;

    // Client side: mirror server-authoritative target state (blocks movement).
    void setTargetState(std::size_t index, bool alive, float hitPoints);
    // Client side: mirror a mover's state from a snapshot.
    void setMoverState(std::size_t index, const MoverState& state);
    // Client side, predicting its own tank: moves it as the movers going from
    // `tick` to tick + 1 carry or push it (as the server's step does, without
    // the blocking: that arrives in snapshots), and puts the movers' solids
    // at tick + 1 for advanceTank to collide with.
    void predictMovers(Tank& tank, std::uint64_t tick);
    // Puts every mover's solids at their pose at `tick`.
    void poseMovers(std::uint64_t tick);
    // A solid's shape at a fractional tick (drawing movers smoothly).
    [[nodiscard]] CollisionShape solidShapeAt(std::size_t solid, double tick) const;
    // The mover moving a map entity, or -1.
    [[nodiscard]] int moverOfEntity(std::size_t entityIndex) const;

    void setTankName(std::uint32_t id, std::string name);
    void setTankRankTier(std::uint32_t id, std::uint8_t tier);
    void setTankBot(std::uint32_t id, bool bot);

    // Scripts (server side): the room's rules as node-graph programs, run in
    // layers (see script/Runtime.h): the mode's script (Defs::modeScripts,
    // unless WorldRules::modeScript is off), then `layers` (map, overrides).
    // Events they handle run at safe points in each step; hooks are asked on
    // the spot. Replaces any scripts set before; the next step raises
    // event.match_started. A World runs its mode's script from the start.
    void setScripts(std::vector<std::shared_ptr<const script::Program>> layers);
    [[nodiscard]] bool scripted() const { return m_scripts != nullptr; }
    // Messages scripts showed to players since the last call.
    std::vector<ScriptMessage> takeScriptMessages();
    // Where script errors and debug.log lines go (default: the log). Repeats
    // of the same error are held back for a while.
    void setScriptLog(std::function<void(bool error, const std::string& line)> sink);
    [[nodiscard]] std::size_t scriptErrorCount() const;
    [[nodiscard]] const script::Runtime* scriptRuntime() const;
    [[nodiscard]] script::Runtime* scriptRuntime();
    // A debugger has the scripts paused: step() does nothing until they resume.
    [[nodiscard]] bool scriptsPaused() const;

    // Distance along the ray to the first solid hit (map boxes, live targets,
    // tanks other than `ignoreTank`, the ground), capped at maxDistance.
    [[nodiscard]] float raycast(const glm::vec3& origin, const glm::vec3& dir, float maxDistance,
                                std::uint32_t ignoreTank = 0) const;
    // Like raycast but against map geometry only.
    [[nodiscard]] float raycastStatic(const glm::vec3& origin, const glm::vec3& dir, float maxDistance) const;
    // Like raycastStatic, but a ramp a tank can drive up doesn't stop the ray
    // where it enters through the slope (bots' steering feelers).
    [[nodiscard]] float raycastDrive(const glm::vec3& origin, const glm::vec3& dir, float maxDistance) const;
    // A ramp gentle enough to drive up (movement.maxSlope).
    [[nodiscard]] bool walkable(const CollisionShape& shape) const;

    // Where a lobbed shot (a projectile with gravity) fired now by `tank` from
    // its muzzle along its aim would go, tick by tick as stepProjectiles flies
    // it: `path` (a point per tick, from the muzzle) and `end`, where it hits
    // the ground, the map or a target, or bursts when its fuse runs out
    // (`burst`). Tanks and drones are left out: they move.
    struct LobPrediction {
        std::vector<glm::vec3> path;
        glm::vec3 end{0.0f};
        bool burst = false;
    };
    [[nodiscard]] LobPrediction predictLob(const Tank& tank, const WeaponDef& weapon) const;

    // True if nothing that blocks shots (map boxes, live targets) lies between a and b.
    [[nodiscard]] bool lineOfSight(const glm::vec3& a, const glm::vec3& b) const;
    // Like lineOfSight, but tells what blocked it (one of the shapes, if more than one).
    [[nodiscard]] bool lineOfSight(const glm::vec3& a, const glm::vec3& b, CollisionShape* blocker) const;

    [[nodiscard]] bool isEnemy(int teamA, std::uint32_t idA, int teamB, std::uint32_t idB) const;

    [[nodiscard]] const std::vector<Tank>& tanks() const { return m_tanks; }
    [[nodiscard]] const Tank* findTank(std::uint32_t id) const;
    [[nodiscard]] const std::vector<Projectile>& projectiles() const { return m_projectiles; }
    [[nodiscard]] const std::vector<Drone>& drones() const { return m_drones; }
    [[nodiscard]] const std::vector<Pickup>& pickups() const { return m_pickups; }
    [[nodiscard]] const std::vector<Target>& targets() const { return m_targets; }
    [[nodiscard]] const std::vector<Solid>& solids() const { return m_solids; }
    [[nodiscard]] const std::vector<Mover>& movers() const { return m_movers; }
    [[nodiscard]] const std::vector<TriggerZone>& triggers() const { return m_triggers; }
    [[nodiscard]] const std::vector<SpawnPoint>& spawnPoints() const { return m_spawns; }
    [[nodiscard]] const Map& map() const { return m_map; }
    [[nodiscard]] const Defs& defs() const { return m_defs; }
    [[nodiscard]] const WorldRules& rules() const { return m_rules; }
    [[nodiscard]] const MatchState& match() const { return m_match; }
    [[nodiscard]] const std::vector<Flag>& flags() const { return m_flags; }
    [[nodiscard]] bool playing() const { return m_match.phase == MatchPhase::Playing; }
    // Flag carried by this tank, or nullptr.
    [[nodiscard]] const Flag* carriedFlag(std::uint32_t tankId) const;
    [[nodiscard]] std::uint64_t tickCount() const { return m_tick; }

    // Events produced by the most recent step().
    [[nodiscard]] const std::vector<SimEvent>& events() const { return m_events; }

    // Test hooks.
    void setTankState(std::uint32_t id, const glm::vec3& position, float hullYaw);
    void setTeamScore(int team, int score);
    void endMatchNow(); // as if the time limit ran out (the scripts pick the winner)
    void spawnPickup(PickupType type, const glm::vec3& position);

private:
    friend class WorldScripts;
    struct HitboxRecord {
        std::uint32_t id;
        CollisionBox box;
        bool alive;
    };
    struct RayHit {
        enum class Kind { None, Ground, Solid, Target, Tank, Drone } kind = Kind::None;
        std::size_t index = 0;
        float distance = 0.0f;
    };

    Tank* findTankMutable(std::uint32_t id);
    void spawnTank(Tank& tank);
    void refit(Tank& tank);
    void changeLoadout(Tank& tank, const Loadout& loadout);
    void stepTank(Tank& tank, const TankInput& input, float dt);
    void moveTank(Tank& tank, float dt) const;
    void fireWeapon(Tank& tank, int slot, const TankInput& input);
    void deployDrone(Tank& tank);
    std::uint32_t findLockTarget(const Tank& shooter, const WeaponDef& weapon) const;
    void recordHitboxHistory();
    const std::vector<HitboxRecord>* rewoundHitboxes(std::uint32_t rewindTicks) const;
    RayHit castRay(const glm::vec3& origin, const glm::vec3& dir, float maxDistance, std::uint32_t ignoreTank,
                   std::uint32_t rewindTicks) const;
    void stepProjectiles(float dt);
    void stepDrones(float dt);
    void stepTriggers();
    void stepMovers();
    void startMover(Mover& mover);
    void stopMover(Mover& mover);
    // Where movers going from `from` to `to` put a tank: carried if it stands
    // on the mover, pushed if the mover moves into it. nullopt: untouched.
    struct MoverPush {
        glm::vec3 position{0.0f};
        float yaw = 0.0f; // added to the hull
    };
    [[nodiscard]] std::optional<MoverPush> moverPush(const Tank& tank, const Mover& mover, const MoverPose& from,
                                                     const MoverPose& to) const;
    // True if a tank fits at `position` (nothing but mover `ignore` in the way).
    [[nodiscard]] bool tankFits(const Tank& tank, const glm::vec3& position, std::size_t ignore) const;
    void stepPickups(float dt);
    void stepTargets(float dt);
    void updateJamming();
    void explode(const glm::vec3& center, float radius, float damage, std::uint32_t owner, int team,
                 const WeaponDef* weapon, std::uint32_t excludeTank);
    // Damage from `owner` (team `team`) arriving from `source`. Handles friendly
    // fire, shields and death.
    void applyDamage(Tank& victim, float amount, std::uint32_t owner, int team, const glm::vec3& source);
    void damageTarget(std::size_t index, float amount, std::uint32_t owner, const glm::vec3& at);
    void damageDrone(std::size_t index, float amount, std::uint32_t owner, int team);
    void killTank(Tank& victim, std::uint32_t attacker);
    void heal(Tank& tank, float amount, std::uint32_t healer);
    bool canDamage(std::uint32_t owner, int team, const Tank& victim) const;
    float random01();
    std::uint32_t nextRandom();
    // Runs the script events queued so far.
    void flushScripts();
    void addPickup(PickupType type, const glm::vec3& position, float timeLeft, int spawner);
    bool collect(Tank& tank, PickupType type);

    // Match flow.
    void stepMatch(float dt);
    void stepFlags(float dt);
    void dropFlag(const Tank& tank);
    void returnFlag(Flag& flag, std::uint32_t by);
    // A flag can't stay with a carrier who died or left: dropped where it is.
    void dropOrphanedFlags();
    void endMatch();
    void startMatch();

    // Calls fn(const CollisionShape&) for every map solid whose footprint may
    // overlap the circle, then for every live target, in map order.
    template <class Fn>
    void forEachBlockerNear(glm::vec2 center, float radius, Fn&& fn) const;
    // The same for everything a sphere of `radius` swept from a to b may touch.
    template <class Fn>
    void forEachBlockerAlong(const glm::vec3& a, const glm::vec3& b, float radius, Fn&& fn) const;
    // Map solids only: fn(const Solid&).
    template <class Fn>
    void forEachSolidAlong(const glm::vec3& a, const glm::vec3& b, float radius, Fn&& fn) const;
    // The height a tank's footprint centred at xz meets on this shape: a
    // walkable ramp's surface there, else the shape's top.
    [[nodiscard]] float topFor(const CollisionShape& shape, glm::vec2 xz) const;
    [[nodiscard]] float raycastStaticImpl(const glm::vec3& origin, const glm::vec3& dir, float maxDistance,
                                          bool climbRamps) const;
    // Grid query results; a stack, because queries can nest.
    std::vector<std::uint32_t>& scratch() const;

    const Defs& m_defs;
    Map m_map;
    WorldRules m_rules;
    std::vector<Solid> m_solids;
    SolidGrid m_grid;                       // static solids only
    std::vector<std::uint32_t> m_gridSolids; // grid index -> solid index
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
