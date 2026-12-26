#pragma once

// How tanks look (defs/visuals.json): each chassis's hull model, each weapon's
// and accessory's kit part, and the mount points the parts attach to. A tank
// is assembled from its loadout (AssembleTank); the client draws the result.
//
// Kit models face -Z with +Y up, in metres; a chassis's "yaw" and "scale"
// turn and size its hull (and everything on it) into the tank's space, which
// faces +Z (sim/Collision.h ForwardFromYaw). Mount points are named points in
// the hull's setup sidecar (sim/ModelSetup.h), in the kit model's space with
// the turret turned straight ahead; "mounts" says which node each rides on.

#include "sim/ModelSetup.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace tg::sim
{

struct Loadout;
struct ModelSetup;

enum class MountNode : std::uint8_t
{
    HULL,
    TURRET,
    BARREL
};

struct MountDef
{
    MountNode node = MountNode::HULL;
    float scale = 1.0f; // parts on this mount are drawn this much smaller or larger
};

struct ChassisVisual
{
    std::string hull;                        // model name under data/models, without .glb
    float scale = 1.0f;                      // kit metres -> tank metres
    float yaw = 180.0f;                      // degrees about +Y, kit space -> tank space
    glm::vec3 turretPivot{0.0f};             // the hull setup's "turret" point (kit space)
    glm::vec3 barrelPivot{0.0f};             // its "main" point: where the main weapon pitches
    std::map<std::string, glm::vec3> points; // every mount's point (kit space)
    std::vector<ModelTread> treads;          // the hull's, from its sidecar
    std::vector<ModelWheel> wheels;

    // A point in the kit model's space, in the tank's (relative to its hull origin), and back.
    [[nodiscard]] glm::vec3 ToTank(const glm::vec3& kitPoint) const;
    [[nodiscard]] glm::vec3 ToKit(const glm::vec3& tankPoint) const;
};

// Where a part's jets come out (Turbo Boost, Jump Jets): a nozzle's mouth and
// the way its flame points, in the part model's own space; or, with `mount`,
// from that hull mount point (kit space), wherever the part itself sits.
struct PartExhaust
{
    glm::vec3 at{0.0f};
    glm::vec3 dir{0.0f, 0.0f, 1.0f};
    std::string mount; // empty: on the part
};

// A projectile's exhaust trail (rockets, missiles): fire at its nozzle and
// smoke left hanging along its path.
struct ProjectileTrail
{
    bool on = false;
    float at = 0.0f;                    // the nozzle, along the model's Z (negative: behind its centre)
    glm::vec3 color{1.0f, 0.5f, 0.15f}; // the flame's colour
    float scale = 1.0f;                 // flame and smoke size
};

struct PartVisual
{
    std::string model;               // model name under data/models
    std::vector<std::string> mounts; // accessories: the mounts it may take, best first
    float scale = 1.0f;
    std::vector<PartExhaust> exhausts; // accessories with jets: where the flames come out
    ProjectileTrail trail;             // projectiles: an exhaust trail
};

struct TankVisuals
{
    std::map<std::string, ChassisVisual> chassis;
    std::map<std::string, MountDef> mounts; // by point name; "main" and "alt" are the weapons'
    std::map<std::string, PartVisual> weapons;
    std::map<std::string, PartVisual> accessories;
    // How each pickup looks, by type ("armor", "ammo"): a model drawn spinning
    // above the pickup, origin at its bottom centre. A type without one is a cube.
    std::map<std::string, PartVisual> pickups;
    // How each projectile weapon's shots look, by weapon id: a model with its
    // origin at its centre and its nose along +Z, turned to face where it flies.
    // A weapon without one shoots coloured cubes.
    std::map<std::string, PartVisual> projectiles;
    // The Drone Turret (origin at its bottom centre, front +Z; its "turret" node
    // turns to aim) and the capture-the-flag flag (a pole, origin at its foot;
    // its "cloth" node sways). Both take team colours. No model: boxes.
    PartVisual drone;
    PartVisual flag;
    // The marker over every tank in team modes, in its team's colour: origin at
    // its bottom, spinning slowly above the tank. No model: a diamond.
    PartVisual marker;

    // Every model the visuals use (hulls, parts, pickups, projectiles, the drone,
    // the flag and the marker), sorted, each once.
    [[nodiscard]] std::vector<std::string> ModelNames() const;
};

// One kit part placed on a tank. `offset` is from its node's pivot (hull
// origin, turret pivot or barrel pivot) in kit space, turret straight.
struct TankPart
{
    std::string model;
    std::string mount;
    MountNode node = MountNode::HULL;
    glm::vec3 offset{0.0f};
    float scale = 1.0f;
    std::string item;                   // the weapon or accessory id it shows
    const PartVisual* visual = nullptr; // its entry in the visuals
};

struct TankLook
{
    const ChassisVisual* chassis = nullptr; // null: no visual for this chassis
    std::vector<TankPart> parts;
    bool hideBarrel = false; // the main weapon's part replaces the hull's own barrel
};

// How far a tank's treads and wheels have rolled (sim/ModelSetup.h), from
// where it is drawn frame to frame: the distance its hull has moved forward,
// and how far it has turned. A part off to one side rolls further on the
// outside of a turn: TravelAt gives the distance at that sideways offset (in
// the tank's space, +X). A jump of over 4 m at once (a respawn) isn't rolled.
struct TrackMotion
{
    glm::vec3 position{0.0f};
    float yaw = 0.0f;
    double travel = 0.0; // metres forward
    double turned = 0.0; // radians, unwrapped
    bool started = false;

    void Update(const glm::vec3& position, float yaw);
    [[nodiscard]] double TravelAt(float sideways) const
    {
        return travel - turned * sideways;
    }
};

// The parts a loadout puts on its chassis's hull: the main weapon on "main",
// the alt weapon on "alt", each accessory on the first of its mounts still
// free (none free: it isn't drawn). Unknown ids are skipped.
TankLook AssembleTank(const TankVisuals& visuals, const Loadout& loadout);

} // namespace tg::sim
