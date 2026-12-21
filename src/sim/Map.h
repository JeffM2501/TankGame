#pragma once

// Map format v1: a list of entities, each with a GUID and optional components.
// Phase 6 extends this with mesh references, prefabs and the binary wire format.
//
// {
//   "format": 1, "name": "...", "author": "...", "license": "...", "url": "...",
//   "size": [width, depth],            // playable area centred on the origin
//   "entities": [
//     { "id": "<guid>", "name": "optional",
//       "transform": { "position": [x, y, z], "yaw": degrees },
//       "box": { "size": [w, h, d], "material": "wall" },  // solid; position = bottom centre
//       "spawn": { "team": 0, "radius": 10 },              // radius: spawn zone for loadout changes
//       "target": { "hp": 100, "respawn": 3 },             // destructible practice target (needs box)
//       "pickup": { "type": "armor"|"ammo", "respawn": 20 },  // pickup spawner
//       "flag": { "team": 0 } }                              // capture-the-flag base (flag + capture zone)
//   ]
// }

#include "core/Guid.h"
#include "core/Json.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace tg::sim {

struct TransformComponent {
    glm::vec3 position{0.0f};
    float yawDegrees = 0.0f;
};

struct BoxComponent {
    glm::vec3 size{1.0f};
    std::string material = "box";
};

struct SpawnComponent {
    int team = 0;
    float radius = 10.0f; // spawn zone: loadouts can be changed inside it
};

enum class PickupType : std::uint8_t { Armor = 0, Ammo = 1 };

struct PickupComponent {
    PickupType type = PickupType::Armor;
    float respawnTime = 20.0f;
};

struct TargetComponent {
    float hitPoints = 100.0f;
    float respawnTime = 3.0f;
};

struct FlagComponent {
    int team = 0;
};

struct MapEntity {
    Guid id;
    std::string name;
    TransformComponent transform;
    std::optional<BoxComponent> box;
    std::optional<SpawnComponent> spawn;
    std::optional<TargetComponent> target;
    std::optional<PickupComponent> pickup;
    std::optional<FlagComponent> flag;
};

struct Map {
    inline static constexpr int kFormatVersion = 1;

    std::string name;
    std::string author;
    std::string license;
    std::string url;
    glm::vec2 size{200.0f, 200.0f};
    std::vector<MapEntity> entities;
};

std::optional<Map> parseMap(const Json& json, std::string* error = nullptr);
std::optional<Map> loadMapFile(const std::filesystem::path& file, std::string* error = nullptr);

} // namespace tg::sim
