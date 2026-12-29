#pragma once

// Data-driven gameplay definitions loaded from data/defs/*.json.
// Numbers are first drafts, meant to be tuned in playtests.

#include "sim/MapMaterials.h"
#include "sim/Visuals.h"

#include <glm/vec3.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tg::script
{
struct Program;
}

namespace tg::sim
{

struct ChassisDef
{
    std::string id;
    float topSpeed = 15.0f;     // m/s forward
    float reverseFactor = 0.6f; // fraction of topSpeed when reversing
    float turnRate = 90.0f;     // degrees per second
    float capacitor = 100.0f;   // joules
    float recharge = 15.0f;     // joules per second
    float hitPoints = 100.0f;
    float respawnTime = 5.0f; // seconds
    int passiveSlots = 0;
    int activeSlots = 0;
    int flexSlots = 0;                  // slots that take either passive or active
    glm::vec3 hitbox{3.0f, 1.6f, 4.2f}; // full width, height, length (m)
    float collisionRadius = 1.8f;       // movement collider (cylinder)
    // Relative to the hull origin (bottom centre), and from the pivot to the
    // barrel tip: the model's sidecar "turret" and "muzzle" points when it has
    // them (sim/ModelSetup.h, turned into the tank's space by its visual), else
    // chassis.json's turretPivot and muzzleLength.
    glm::vec3 turretPivot{0.0f, 1.4f, 0.0f};
    float muzzleLength = 2.6f;
    std::string model; // path relative to data/: its visual's hull
};

enum class WeaponType : std::uint8_t
{
    PROJECTILE,
    HITSCAN,
    SHIELD,
    AREA
};
enum class LockMode : std::uint8_t
{
    NONE,
    DESIGNATED,
    ANY
};
enum class WeaponSlot : std::uint8_t
{
    MAIN = 0,
    ALT = 1
};

struct WeaponDef
{
    std::string id;
    std::string name;
    std::uint16_t index = 0; // position in Defs::weaponList (network id)
    WeaponType type = WeaponType::PROJECTILE;
    std::map<std::string, WeaponSlot> slots; // chassis id -> mountable slot

    float chargeCost = 10.0f; // joules per shot (per second for shields)
    int specialAmmo = 0;      // rounds carried, 0 = unlimited
    float cooldown = 0.25f;   // seconds between shots
    float damage = 0.0f;      // direct hit

    // Projectiles.
    float speed = 80.0f;
    float lifetime = 1.5f;
    float radius = 0.15f;
    float gravity = 0.0f; // multiple of world gravity
    int pellets = 1;
    float spread = 0.0f; // degrees, cone half-angle
    float splashRadius = 0.0f;
    float splashDamage = 0.0f;
    bool explodeOnExpire = false;
    float homing = 0.0f; // turn rate, degrees per second
    LockMode lock = LockMode::NONE;
    float lockRange = 200.0f;
    float lockCone = 30.0f; // degrees, half-angle around the aim direction

    // Hitscan.
    float range = 200.0f;
    float designate = 0.0f; // seconds a hit tank stays marked
    float heal = 0.0f;      // Repair Beam / Repair Field

    // Shield / area.
    float arc = 120.0f; // degrees
    float areaRadius = 0.0f;

    glm::vec3 color{1.0f};
    // Looks only: a spent shell casing flies out as it fires, this long
    // (metres; 0 = none) and this colour.
    float casingSize = 0.0f;
    glm::vec3 casingColor{0.95f, 0.68f, 0.26f}; // brass
    bool casingMetal = true; // shiny; false for a plastic shotgun shell (its head is brass either way)

    [[nodiscard]] bool UsesAmmo() const
    {
        return specialAmmo > 0;
    }
};

enum class AccessorySlot : std::uint8_t
{
    PASSIVE,
    ACTIVE
};
enum class AccessoryEffect : std::uint8_t
{
    NONE,
    SHIELD,
    TURBO,
    JUMP_JETS,
    SENSORS,
    ZOOM,
    JAMMING,
    DRONE
};

struct AccessoryDef
{
    std::string id;
    std::string name;
    std::uint16_t index = 0;
    AccessorySlot slot = AccessorySlot::PASSIVE;
    AccessoryEffect effect = AccessoryEffect::NONE;

    // Passive stat multipliers (also used by some actives, e.g. Turbo's speed).
    float speedMultiplier = 1.0f;
    float capacitorMultiplier = 1.0f;
    float rechargeMultiplier = 1.0f;
    float hitPointsMultiplier = 1.0f;
    float ammoMultiplier = 1.0f;
    float pickupRadiusMultiplier = 1.0f;

    // Actives.
    float drain = 0.0f;          // joules per second while held
    float activationCost = 0.0f; // joules per activation (Drone Turret)
    float cooldown = 0.0f;
    float thrust = 0.0f; // Jump Jets, m/s^2 upward
    float maxRiseSpeed = 8.0f;
    float radius = 0.0f; // Sensors / Jamming range
    float damageMultiplier = 1.0f;
    float fovMultiplier = 1.0f;
    float lifetime = 0.0f; // Drone Turret
    float hitPoints = 0.0f;
    float range = 0.0f;
    std::string weapon; // Drone Turret's gun
};

struct PickupRules
{
    float radius = 2.5f;
    float dropLifetime = 20.0f;
    float armorDropChance = 0.5f;
    float armorAmount = 30.0f;
    float ammoDropChance = 0.4f;
    float ammoAmount = 0.5f; // fraction of capacity
};

struct MovementDef
{
    float gravity = 20.0f;    // m/s^2
    float stepHeight = 0.35f; // ledges this high are climbed without jumping
    float maxSlope = 35.0f;   // degrees: steeper ramps are walls
};

// Game modes. Free-for-all has one "team" (everyone is an enemy); the others
// have 2 to MAX_TEAMS teams.
// Lobby: a server's meeting room; tanks fight, but no scoring and no match end.
enum class GameMode : std::uint8_t
{
    FREE_FOR_ALL = 0,
    TEAM_DEATHMATCH = 1,
    CAPTURE_THE_FLAG = 2,
    LOBBY = 3
};
inline constexpr int GAME_MODE_COUNT = 4;
inline constexpr int MAX_TEAMS = 4;

// "ffa", "tdm", "ctf" and back.
[[nodiscard]] const char* ModeId(GameMode mode);
[[nodiscard]] const char* ModeName(GameMode mode); // "Free-for-all"...
[[nodiscard]] std::optional<GameMode> ParseMode(const std::string& id);
[[nodiscard]] const char* TeamName(int team); // "Red", "Blue", "Green", "Yellow"

struct ModeLimits
{
    int scoreLimit = 0;     // kills (FFA, TDM) or captures (CTF); 0 = none
    float timeLimit = 0.0f; // seconds; 0 = none
};

// Match flow and capture-the-flag tuning (defs/modes.json).
struct MatchRules
{
    float intermission = 10.0f; // seconds between matches
    float flagRadius = 3.0f;    // how close a tank must get to touch a flag or a flag base
    ModeLimits limits[GAME_MODE_COUNT] = {{20, 600.0f}, {50, 600.0f}, {3, 900.0f}, {0, 0.0f}};

    [[nodiscard]] const ModeLimits& DefaultsFor(GameMode mode) const
    {
        return limits[static_cast<int>(mode)];
    }
};

// A tank build: chassis, two weapons and accessories (by id).
struct Loadout
{
    std::string chassis;
    std::string main;
    std::string alt; // may be empty
    std::vector<std::string> passives;
    std::string active; // may be empty

    bool operator==(const Loadout&) const = default;
};

struct LoadoutPreset
{
    std::string id;
    std::string name;
    Loadout loadout;
};

struct Defs
{
    std::map<std::string, ChassisDef> chassis;
    std::vector<std::filesystem::path>
        setupFiles; // chassis models' sidecars read (relative to data/), for the content hash
    std::map<std::string, WeaponDef> weapons;
    std::map<std::string, AccessoryDef> accessories;
    std::vector<const WeaponDef*> weaponList;       // by WeaponDef::index
    std::vector<const AccessoryDef*> accessoryList; // by AccessoryDef::index
    std::map<std::string, Loadout> defaultLoadouts; // by chassis id
    std::map<std::string, LoadoutPreset> presets;
    TankVisuals visuals;    // defs/visuals.json
    MapMaterials materials; // defs/materials.json: how map shapes look
    MovementDef movement;
    PickupRules pickups;
    MatchRules match;
    // Each mode's rules: data/scripts/modes/<ffa|tdm|ctf>.json, compiled (see World::SetScripts).
    std::array<std::shared_ptr<const script::Program>, GAME_MODE_COUNT> modeScripts{};

    Defs() = default;
    Defs(const Defs& other)
    {
        *this = other;
    }
    Defs& operator=(const Defs& other);
    Defs(Defs&&) = default;
    Defs& operator=(Defs&&) = default;

    [[nodiscard]] const ChassisDef* FindChassis(const std::string& id) const;
    [[nodiscard]] const WeaponDef* FindWeapon(const std::string& id) const;
    [[nodiscard]] const AccessoryDef* FindAccessory(const std::string& id) const;
    [[nodiscard]] const WeaponDef* WeaponByIndex(std::size_t index) const;
    // The chassis' starter build, or a minimal one if none is defined.
    [[nodiscard]] Loadout DefaultLoadout(const std::string& chassis) const;
    // Rebuilds weaponList/accessoryList and indices (after editing the maps).
    void Reindex();
};

// Checks a loadout against the slot rules: weapons must be mountable on the
// chassis in that slot, accessories must fit the chassis' passive/active/flex
// slots, no duplicates. Returns an empty string if valid, else the reason.
std::string ValidateLoadout(const Defs& defs, const Loadout& loadout);

// Loads defs/{chassis,weapons,accessories,loadouts,movement,modes,visuals}.json from dataDir.
std::optional<Defs> LoadDefs(const std::filesystem::path& dataDir, std::string* error = nullptr);

// The files LoadDefs reads, relative to dataDir (for content hashing).
const std::vector<std::filesystem::path>& DefsFiles();

} // namespace tg::sim
