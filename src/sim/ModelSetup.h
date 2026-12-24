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
//     "turret": [x, y, z], "muzzle": [x, y, z], "exhaust": [x, y, z] } }
//
// Shapes are as a map's: positions are the bottom centre, in the model's
// space, yaw in degrees about the vertical. When "colliders" is there (even
// empty) it replaces the collider nodes in the .glb (sim/ModelCollision.h).
// Points are named attachment points: "turret" is a chassis's turret pivot and
// "muzzle" its barrel tip at rest (sim/Defs.h); other names are free.

#include "core/Json.h"
#include "sim/Map.h"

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

struct ModelSetup {
    std::optional<std::vector<PlacedShape>> colliders; // unset: the .glb's collider nodes
    std::vector<ModelPoint> points;                    // by name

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
