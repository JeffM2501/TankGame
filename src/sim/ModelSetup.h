#pragma once

// A model's setup, kept in a sidecar beside it (tank_medium.glb ->
// tank_medium.model.json) so the .glb is never rewritten:
//
// { "format": 1,
//   "colliders": [                                       // optional
//     { "type": "box", "position": [x, y, z], "yaw": 0, "size": [w, h, d] },
//     { "type": "ramp", "position": [...], "yaw": 90, "size": [w, h, d] },
//     { "type": "cylinder", "position": [...], "radius": 1, "height": 2 } ],
//   "points": {                                          // optional
//     "turret": [x, y, z], "muzzle": [x, y, z], "exhaust": [x, y, z] },
//   "treads": [                                          // optional
//     { "node": "treads_L", "scroll": [-2.47, 0] } ],
//   "wheels": [                                          // optional
//     { "node": "wheel_L_0", "radius": 0.36, "axis": [1, 0, 0], "pivot": [x, y, z] } ] }
//
// Shapes are as a map's: positions are the bottom centre, in the model's
// space, yaw in degrees about the vertical. When "colliders" is there (even
// empty) it replaces the collider nodes in the .glb (sim/ModelCollision.h).
// Points are named attachment points: "turret" is a chassis's turret pivot and
// "muzzle" its barrel tip at rest (sim/Defs.h); other names are free.
//
// Treads and wheels move with the tank (drawn only: the simulation never
// sees them). A tread is a node whose texture slides: "scroll" is how far its
// UVs move per metre its side of the tank travels forward (the texture must
// repeat every 1 in each direction it scrolls). A wheel is a node that turns
// about "axis" (model space, default +X) through "pivot" (model space,
// default the node's own origin) as its side rolls along: a full turn every
// 2 pi "radius" metres. Each side's travel comes from where the part sits:
// the inside of a turn moves less (or backwards) and the outside more.

#include "core/Json.h"
#include "sim/Map.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tg::sim {

inline constexpr int kModelSetupFormat = 1;
inline constexpr std::size_t kMaxModelPoints = 64;
inline constexpr const char* kModelSetupExtension = ".model.json";

struct ModelPoint {
    std::string name;
    glm::vec3 position{0.0f};
    auto operator<=>(const ModelPoint&) const = default;
};

inline constexpr std::size_t kMaxModelMovers = 64; // treads, and wheels

struct ModelTread {
    std::string node;
    glm::vec2 scroll{0.0f}; // UV per metre travelled forward
    auto operator<=>(const ModelTread&) const = default;
};

struct ModelWheel {
    std::string node;
    float radius = 0.5f;                  // metres, in the model's space
    glm::vec3 axis{1.0f, 0.0f, 0.0f};     // unit, in the model's space
    std::optional<glm::vec3> pivot;       // unset: the node's origin
    auto operator<=>(const ModelWheel&) const = default;
};

struct ModelSetup {
    std::optional<std::vector<PlacedShape>> colliders; // unset: the .glb's collider nodes
    std::vector<ModelPoint> points;                    // by name
    std::vector<ModelTread> treads;
    std::vector<ModelWheel> wheels;

    [[nodiscard]] const ModelPoint* findPoint(std::string_view name) const;
};

// Letters, digits, '_' and '-', 1-32 of them.
bool isValidPointName(std::string_view name);

// tank_medium.glb -> tank_medium.model.json, beside it.
std::filesystem::path modelSetupFile(const std::filesystem::path& model);

std::optional<ModelSetup> parseModelSetup(const Json& json, std::string* error = nullptr);
// The file as parseModelSetup reads it (shapes in the map's syntax).
Json modelSetupJson(const ModelSetup& setup);
// A model's sidecar: an empty setup when there is none, nullopt (and *error)
// when it is there but doesn't load.
std::optional<ModelSetup> loadModelSetup(const std::filesystem::path& model, std::string* error = nullptr);

} // namespace tg::sim
