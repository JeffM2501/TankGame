#pragma once

#include <filesystem>
#include <optional>

namespace tg {

// Directory containing the running executable.
std::filesystem::path executableDir();

// Finds the game's data/ directory: $TANKGAME_DATA if set, otherwise the first
// "data" folder found in the executable's directory or up to 4 parents
// (so bin/<system>-<config>/ finds the repo's data/ during development).
std::optional<std::filesystem::path> findDataDir();

} // namespace tg
