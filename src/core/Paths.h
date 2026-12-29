#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace tg
{

// Directory containing the running executable.
std::filesystem::path ExecutableDir();

// Finds the game's data/ directory: $TANKGAME_DATA if set, otherwise the first
// "data" folder found in the executable's directory or up to 4 parents
// (so bin/<system>-<config>/ finds the repo's data/ during development).
std::optional<std::filesystem::path> FindDataDir();

// The player's own folder for the game (settings, downloads, logs): the one
// SDL_GetPrefPath() gives, for programs without SDL. None if the system names no such place.
std::optional<std::filesystem::path> UserDataDir();

// A path as UTF-8, with forward slashes. (path::string() can throw on Windows.)
std::string PathText(const std::filesystem::path& path);

} // namespace tg
