#pragma once

// Compiled maps: the binary form a server runs and clients load. Compiling a
// map parses its JSON, expands its prefabs, places its models' colliders and
// adds a manifest listing every asset it uses (each model file's BLAKE3 hash
// and size), so the result needs no other file to simulate and tells a client
// exactly what to fetch. JSON stays the source form: servers compile at
// start-up, tools/mapc compiles ahead of time (.tgmap files).
//
// Compiling is deterministic: the same sources give the same bytes on every
// platform, so a compiled map's hash identifies it.
//
// Layout (little-endian; strings are varint length + UTF-8; counts varints):
//   magic "TGMAP" 0 0 0, u16 version
//   header: name, author, license, url; f32 width, f32 depth
//   manifest: count, each { u8 kind, name, u64 size, hash[32] }, sorted
//   prefabs:  count, each name (the prefabs expanded into it), sorted
//   entities: count, each {
//     guid, name, f32 x, y, z, yaw, u8 components (bit per component, in order:
//     shape, spawn, target, pickup, flag, model, mover, trigger), then each present one:
//       shape:  u8 type, f32 size x, y, z, material
//       spawn:  u8 team, f32 radius
//       target: f32 hit points, f32 respawn
//       pickup: u8 type, f32 respawn
//       flag:   u8 team
//       model:  name, f32 tint r, g, b, u8 collision,
//               count, each collider { shape as above, f32 x, y, z, yaw }
//       mover:  u8 mode, f32 hold, count, each key { f32 time, x, y, z, yaw }
//       trigger: f32 size x, y, z, i8 team, count, each mover guid }
//
// Decoding checks every count, string and value, since a compiled map may
// come over the network, and rejects anything left over.

#include "sim/Map.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tg::sim
{

inline constexpr std::uint16_t COMPILED_MAP_VERSION = 2;
inline constexpr std::string_view COMPILED_MAP_EXTENSION = ".tgmap";

struct CompiledMap
{
    Map map;                         // decoded from bytes, so it is exactly what they say
    std::vector<std::uint8_t> bytes; // the compiled file
    ContentHash hash;                // of bytes
};

// Fills map.assets with the hash and size of each model file in modelDir, and
// of each model's sidecar (<name>.model.json) where it has one.
bool BuildManifest(Map& map, const std::filesystem::path& modelDir, std::string* error = nullptr);

std::vector<std::uint8_t> EncodeMap(const Map& map);
std::optional<Map> DecodeMap(std::span<const std::uint8_t> bytes, std::string* error = nullptr);

// Decodes compiled bytes (from a .tgmap file or the network).
std::optional<CompiledMap> LoadCompiledMap(std::vector<std::uint8_t> bytes, std::string* error = nullptr);
// Compiles a JSON map file, finding prefabs and models as LoadMapFile does.
std::optional<CompiledMap> CompileMapFile(const std::filesystem::path& file, std::string* error = nullptr);
// A .tgmap file is read as it is; anything else is compiled from JSON.
std::optional<CompiledMap> LoadMap(const std::filesystem::path& file, std::string* error = nullptr);

// "twin_bases" -> <dataDir>/maps/twin_bases.json; a name with an extension is a path.
std::filesystem::path ResolveMapPath(const std::filesystem::path& dataDir, const std::string& nameOrFile);

} // namespace tg::sim
