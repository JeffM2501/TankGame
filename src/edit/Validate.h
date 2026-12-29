#pragma once

// The editor's live check: what mapc would refuse (loading, the model
// manifest, compiling), and warnings about maps that load but play badly.
// Each problem names the file entity it is about when that can be told.

#include "edit/MapDocument.h"
#include "edit/Scene.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace tg::edit
{

struct Problem
{
    bool error = false; // else a warning
    std::string text;
    std::optional<std::size_t> source; // index in the file's "entities"
    std::string function{};            // a script's: the function it is in (source: a node of its graph)
    std::string import{};              // ... and the function file that is in, if imported
};

// The problems of a document. `scene` is the result of building it (valid or
// not) and `buildError` the reason it failed; `prefab` is true for a prefab
// file (it has no spawns of its own).
std::vector<Problem> CheckDocument(const MapDocument& doc, const Scene& scene, const std::string& buildError,
                                   const std::filesystem::path& modelDir, bool prefab);

// Which file entity a loader error is about, if it says.
std::optional<std::size_t> ErrorSource(const MapDocument& doc, const Scene& failed, const std::string& error);

// Spawn and flag counts per team (0-3) in a loaded map.
struct TeamCounts
{
    int spawns[4] = {};
    int flags[4] = {};
};
TeamCounts CountTeams(const sim::Map& map);

} // namespace tg::edit
