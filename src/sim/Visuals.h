#pragma once

// How tanks look (defs/visuals.json): each chassis's hull model, each weapon's
// and accessory's kit part, and the mount points the parts attach to. A tank
// is assembled from its loadout (assembleTank); the client draws the result.
//
// Kit models face -Z with +Y up, in metres; a chassis's "yaw" and "scale"
// turn and size its hull (and everything on it) into the tank's space, which
// faces +Z (sim/Collision.h forwardFromYaw). Mount points are named points in
// the hull's setup sidecar (sim/ModelSetup.h), in the kit model's space with
// the turret turned straight ahead; "mounts" says which node each rides on.

#include <glm/vec3.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace tg::sim {

struct Loadout;
struct ModelSetup;

enum class MountNode : std::uint8_t { Hull, Turret, Barrel };

struct MountDef {
    MountNode node = MountNode::Hull;
    float scale = 1.0f; // parts on this mount are drawn this much smaller or larger
};

struct ChassisVisual {
    std::string hull;     // model name under data/models, without .glb
    float scale = 1.0f;   // kit metres -> tank metres
    float yaw = 180.0f;   // degrees about +Y, kit space -> tank space
    glm::vec3 turretPivot{0.0f}; // the hull setup's "turret" point (kit space)
    glm::vec3 barrelPivot{0.0f}; // its "main" point: where the main weapon pitches
    std::map<std::string, glm::vec3> points; // every mount's point (kit space)

    // A point in the kit model's space, in the tank's (relative to its hull origin), and back.
    [[nodiscard]] glm::vec3 toTank(const glm::vec3& kitPoint) const;
    [[nodiscard]] glm::vec3 toKit(const glm::vec3& tankPoint) const;
};

struct PartVisual {
    std::string model;               // model name under data/models
    std::vector<std::string> mounts; // accessories: the mounts it may take, best first
    float scale = 1.0f;
};

struct TankVisuals {
    std::map<std::string, ChassisVisual> chassis;
    std::map<std::string, MountDef> mounts; // by point name; "main" and "alt" are the weapons'
    std::map<std::string, PartVisual> weapons;
    std::map<std::string, PartVisual> accessories;

    // Every model the visuals use (hulls and parts), sorted, each once.
    [[nodiscard]] std::vector<std::string> modelNames() const;
};

// One kit part placed on a tank. `offset` is from its node's pivot (hull
// origin, turret pivot or barrel pivot) in kit space, turret straight.
struct TankPart {
    std::string model;
    std::string mount;
    MountNode node = MountNode::Hull;
    glm::vec3 offset{0.0f};
    float scale = 1.0f;
};

struct TankLook {
    const ChassisVisual* chassis = nullptr; // null: no visual for this chassis
    std::vector<TankPart> parts;
    bool hideBarrel = false; // the main weapon's part replaces the hull's own barrel
};

// The parts a loadout puts on its chassis's hull: the main weapon on "main",
// the alt weapon on "alt", each accessory on the first of its mounts still
// free (none free: it isn't drawn). Unknown ids are skipped.
TankLook assembleTank(const TankVisuals& visuals, const Loadout& loadout);

} // namespace tg::sim
