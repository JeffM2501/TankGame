#pragma once

// Data files that aren't on disk from the start. The browser version starts
// with the small ones and downloads models and map textures when they are
// needed (src/web/DataFilesWeb.cpp), so whatever opens one of those asks here
// first. Elsewhere every file is simply there, and this does nothing.

#include <filesystem>

namespace tg
{

struct DataFileSource
{
    bool (*has)(const std::filesystem::path& file) = nullptr;   // can `fetch` get it?
    void (*fetch)(const std::filesystem::path& file) = nullptr; // returns once it is on disk, or can't be
};

void SetDataFileSource(DataFileSource source); // {} for none

// Is it on disk, or can it be fetched?
[[nodiscard]] bool DataFileExists(const std::filesystem::path& file);
// Puts it on disk if it isn't. A file that can't be had is left missing, for the caller to find.
void NeedDataFile(const std::filesystem::path& file);

} // namespace tg
