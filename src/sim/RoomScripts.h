#pragma once

// Finding, checking and compiling a room's scripts, in the order they layer
// over the mode's rules (data/scripts/modes/<ffa|tdm|ctf>.json, which come
// with the Defs and which every World runs as its bottom layer):
//
//   1. the map's script:    data/scripts/maps/<map file name>.json, if there is one
//   2. room overrides:      each one named (a name under data/scripts/, or a .json file)
//
// Entity ids in a script must name entities of the room's map.

#include "sim/Defs.h"
#include "sim/Map.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tg::script {
struct Program;
}

namespace tg::sim {

struct RoomScript {
    enum class Layer : std::uint8_t { Map, Override };
    Layer layer = Layer::Override;
    std::string name;            // the script's name in its file
    std::filesystem::path file;
    std::shared_ptr<const script::Program> program;
    std::vector<std::string> warnings;
};

[[nodiscard]] const char* layerName(RoomScript::Layer layer); // "map", "override"

// Nullopt (and *error) if a script is missing (overrides only), unreadable, or
// doesn't check or compile.
[[nodiscard]] std::optional<std::vector<RoomScript>>
loadRoomScripts(const std::filesystem::path& dataDir, const Map& map, const std::string& mapFileName,
                const std::vector<std::string>& overrides, std::string* error);

[[nodiscard]] std::vector<std::shared_ptr<const script::Program>> programsOf(const std::vector<RoomScript>& scripts);

} // namespace tg::sim
