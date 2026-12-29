#pragma once

// Finding, checking and compiling a room's scripts, in the order they layer
// over the mode's rules (data/scripts/modes/<ffa|tdm|ctf>.json, which come
// with the Defs and which every World runs as its bottom layer):
//
//   1. the map's script:    data/scripts/maps/<map file name>.json, if there is one
//   2. room overrides:      each one named (a name under data/scripts/, or a .json file)
//
// Scripts take shared functions from data/scripts/functions/ (see script/Graph.h).
// Entity ids in a script must name entities of the room's map.

#include "sim/Defs.h"
#include "sim/Map.h"

#include <filesystem>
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

struct RoomScript
{
    enum class Layer : std::uint8_t
    {
        MAP,
        OVERRIDE
    };
    Layer layer = Layer::OVERRIDE;
    std::string name; // the script's name in its file
    std::filesystem::path file;
    std::shared_ptr<const script::Program> program;
    std::vector<std::string> warnings;
    std::vector<std::filesystem::path> imports; // the function files it takes in
};

[[nodiscard]] const char* LayerName(RoomScript::Layer layer); // "map", "override"

// Nullopt (and *error) if a script is missing (overrides only), unreadable, or
// doesn't check or compile.
[[nodiscard]] std::optional<std::vector<RoomScript>> LoadRoomScripts(const std::filesystem::path& dataDir,
                                                                     const Map& map, const std::string& mapFileName,
                                                                     const std::vector<std::string>& overrides,
                                                                     std::string* error);

[[nodiscard]] std::vector<std::shared_ptr<const script::Program>> ProgramsOf(const std::vector<RoomScript>& scripts);

} // namespace tg::sim
