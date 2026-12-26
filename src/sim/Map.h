#pragma once

// Map format v2: a header, the playable size and a list of entities, each with
// a GUID and optional components. An entity can instead place a prefab: a
// JSON file of entities under data/prefabs/, positioned by the instance's
// transform, with per-child overrides. Prefabs nest. Loading expands them, so
// the Map holds only plain entities.
//
// {
//   "format": 2,
//   "header": { "name": "...", "author": "...", "license": "...", "url": "..." },
//   "size": [width, depth],            // playable area centred on the origin
//   "entities": [
//     { "id": "<guid>", "name": "optional",
//       "transform": { "position": [x, y, z], "yaw": degrees },
//       "shape": { "type": "box", "size": [w, h, d], "material": "wall" }, // solid; position = bottom centre
//       (or "type": "ramp", "size": [w, h, d]: rises from 0 to h along the
//        entity's facing, so tanks drive up it facing its yaw;
//        or "type": "cylinder", "radius": r, "height": h)
//       "spawn": { "team": 0, "radius": 10 },              // radius: spawn zone for loadout changes
//       "target": { "hp": 100, "respawn": 3 },             // destructible practice target (needs a box)
//       "pickup": { "type": "armor"|"ammo", "respawn": 20 },  // pickup spawner
//       "flag": { "team": 0 },                               // capture-the-flag base (flag + capture zone)
//       "model": { "name": "props/crate",                    // data/models/props/crate.glb, drawn at the transform
//                  "tint": [r, g, b],                        // multiplies the model's colours
//                  "collision": true,                        // false: decoration, tanks drive through
//                  "material": "prop" },                     // the colliders' material (impact effects)
//       "mover": { "mode": "loop"|"pingpong"|"triggered",       // moves the entity's shape and model
//                  "path": [ { "time": 0 },                      // keyframes: seconds, and the offset from
//                            { "time": 2, "position": [0, 4, 0], "yaw": 0 } ], // the rest pose (entity space)
//                  "hold": 3 },                                  // triggered: seconds open before returning
//       "trigger": { "size": [w, h, d], "team": -1,             // a zone (box, bottom centre); -1 = any team
//                    "movers": [ "<guid>", ... ] } },             // started while a tank is inside (may be
//                                                                  // none: scripts hear tanks enter and leave)
//     { "id": "<guid>", "name": "optional", "transform": { ... },
//       "prefab": { "name": "crates/stack",                  // data/prefabs/crates/stack.json
//                   "overrides": { "<child guid>": { JSON merge patch of that child } } } }
//   ]
// }
//
// A prefab file: { "format": 2, "name": "...", "entities": [ ...as above... ] },
// with transforms relative to the instance. An expanded entity's GUID is
// derived from the instance's GUID and the child's, so it stays the same when
// the prefab changes elsewhere; its name is "<instance name>/<child name>".
//
// A model's collision comes from collider nodes in its glb (see
// sim/ModelCollision.h); loading places them in the world.
//
// Format v1 (the MVP maps) is still read: header fields at the top level and
// "box": { "size", "material" } in place of "shape"; it has no prefabs.

#include "core/Guid.h"
#include "core/Hash.h"
#include "core/Json.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tg::sim
{

struct TransformComponent
{
    glm::vec3 position{0.0f};
    float yawDegrees = 0.0f;
};

enum class ShapeType : std::uint8_t
{
    BOX = 0,
    RAMP = 1,
    CYLINDER = 2
};

// A solid collision shape. Its position is the bottom centre.
struct ShapeComponent
{
    ShapeType type = ShapeType::BOX;
    glm::vec3 size{1.0f}; // a cylinder: (diameter, height, diameter)
    std::string material = "box";
};

// A shape and where it is: world space in a loaded map, model space as read
// from a model.
struct PlacedShape
{
    ShapeComponent shape;
    TransformComponent transform;
};

struct ModelComponent
{
    std::string name; // under data/models/, without ".glb"
    glm::vec3 tint{1.0f};
    bool collision = true;
    std::vector<PlacedShape> colliders; // world space after loading; empty without collision
};

struct SpawnComponent
{
    int team = 0;
    float radius = 10.0f; // spawn zone: loadouts can be changed inside it
};

enum class PickupType : std::uint8_t
{
    ARMOR = 0,
    AMMO = 1
};

struct PickupComponent
{
    PickupType type = PickupType::ARMOR;
    float respawnTime = 20.0f;
};

struct TargetComponent
{
    float hitPoints = 100.0f;
    float respawnTime = 3.0f;
};

// A path of keyframes (offsets from the entity's rest pose, in entity space)
// the entity's shape and model follow. Loop: start to end, again. Ping-pong:
// start to end and back. Triggered: rests at the start until a trigger fires,
// then runs to the end, holds, and runs back.
enum class MoverMode : std::uint8_t
{
    LOOP = 0,
    PING_PONG = 1,
    TRIGGERED = 2
};

struct MoverKey
{
    float time = 0.0f; // seconds from the start of the path
    glm::vec3 position{0.0f};
    float yawDegrees = 0.0f;
    bool operator==(const MoverKey&) const = default;
};

struct MoverComponent
{
    inline static constexpr std::size_t MAX_KEYS = 64;
    inline static constexpr float MAX_DURATION = 600.0f;
    MoverMode mode = MoverMode::LOOP;
    std::vector<MoverKey> path; // first key at time 0 with no offset; times increase
    float hold = 2.0f;          // triggered: seconds at the end before returning
};

// A zone that starts movers while a tank (of `team`, or any) is inside.
struct TriggerComponent
{
    inline static constexpr std::size_t MAX_MOVERS = 64;
    glm::vec3 size{1.0f}; // box at the entity's transform, bottom centre
    int team = -1;        // -1 = any team
    std::vector<Guid> movers;
};

struct FlagComponent
{
    int team = 0;
};

struct MapEntity
{
    Guid id;
    std::string name;
    TransformComponent transform; // world space after loading
    std::optional<ShapeComponent> shape;
    std::optional<SpawnComponent> spawn;
    std::optional<TargetComponent> target;
    std::optional<PickupComponent> pickup;
    std::optional<FlagComponent> flag;
    std::optional<ModelComponent> model;
    std::optional<MoverComponent> mover;
    std::optional<TriggerComponent> trigger;
};

enum class AssetKind : std::uint8_t
{
    MODEL = 0,
    MODEL_SETUP = 1
}; // a model's .glb, its sidecar (sim/ModelSetup.h)

// One file a map uses, as the manifest of a compiled map lists it.
struct AssetRef
{
    AssetKind kind = AssetKind::MODEL;
    std::string name; // the model's name under data/models/ (both kinds)
    std::uint64_t size = 0;
    ContentHash hash;
    auto operator<=>(const AssetRef&) const = default;
};

struct Map
{
    inline static constexpr int FORMAT_VERSION = 2;
    inline static constexpr int MAX_PREFAB_DEPTH = 8;
    inline static constexpr std::size_t MAX_ENTITIES = 65536;
    inline static constexpr std::size_t MAX_ASSETS = 4096;
    inline static constexpr std::size_t MAX_NAME_LENGTH = 256;  // entity names, materials, header name
    inline static constexpr std::size_t MAX_TEXT_LENGTH = 4096; // author, license, url
    inline static constexpr float MAX_COORDINATE = 100000.0f;   // metres from the origin

    std::string name;
    std::string author;
    std::string license;
    std::string url;
    glm::vec2 size{200.0f, 200.0f};
    std::vector<MapEntity> entities;
    std::vector<std::string> prefabs; // names of the prefabs used, sorted
    std::vector<std::string> models;  // names of the models used, sorted
    std::vector<AssetRef> assets;     // the manifest, sorted by kind and name; filled by compiling (sim/MapBinary.h)
};

// Checks the values a map's loaders can't express or don't check on their own:
// finite, in-range numbers, unique non-null ids, valid names, teams 0-3, a
// target only on a box, a model only from Map::models. Parsing and decoding
// both end with it.
bool ValidateMap(const Map& map, std::string* error = nullptr);

// Returns a prefab's JSON by name, or nullopt with *error set.
using PrefabSource = std::function<std::optional<Json>(const std::string& name, std::string* error)>;

// Returns a model's colliders (model space) by name, or nullopt with *error set.
using ModelSource = std::function<std::optional<std::vector<PlacedShape>>(const std::string& name, std::string* error)>;

// Prefab (and model) names are relative paths without an extension: letters, digits, '_',
// '-' and '/' between parts ("crates/stack").
bool IsValidPrefabName(std::string_view name);

// Prefabs as files: <dir>/<name>.json.
std::filesystem::path PrefabFile(const std::filesystem::path& dir, const std::string& name);
PrefabSource PrefabFolder(const std::filesystem::path& dir);
// Models as files: <dir>/<name>.glb.
std::filesystem::path ModelFile(const std::filesystem::path& dir, const std::string& name);
ModelSource ModelFolder(const std::filesystem::path& dir);

// Parses a map; prefab instances and models are an error without a source.
std::optional<Map> ParseMap(const Json& json, std::string* error = nullptr);
std::optional<Map> ParseMap(const Json& json, const PrefabSource& prefabs, std::string* error = nullptr);
std::optional<Map> ParseMap(const Json& json, const PrefabSource& prefabs, const ModelSource& models,
                            std::string* error = nullptr);
// The same, also giving, for each loaded entity, the index in the file's
// "entities" list it came from (a prefab instance's children all name the
// instance). The editor uses it to select what was clicked.
std::optional<Map> ParseMap(const Json& json, const PrefabSource& prefabs, const ModelSource& models,
                            std::vector<std::size_t>* sources, std::string* error);

// Loads a map file, finding prefabs and models in the "prefabs" and "models"
// folders next to the map's folder (data/maps/x.json -> data/prefabs/, data/models/).
std::optional<Map> LoadMapFile(const std::filesystem::path& file, std::string* error = nullptr);
std::filesystem::path PrefabDirForMap(const std::filesystem::path& mapFile);
std::filesystem::path ModelDirForMap(const std::filesystem::path& mapFile);

// The GUID of a prefab child placed by an instance.
Guid DerivedGuid(const Guid& instance, const Guid& child);

} // namespace tg::sim
