#include "core/DataFiles.h"

#include <system_error>

namespace tg
{

namespace
{

DataFileSource g_source; // set once at start, before any other thread runs

bool OnDisk(const std::filesystem::path& file)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(file, ec);
}

} // namespace

void SetDataFileSource(DataFileSource source)
{
    g_source = source;
}

bool DataFileExists(const std::filesystem::path& file)
{
    return OnDisk(file) || (g_source.has && g_source.has(file));
}

void NeedDataFile(const std::filesystem::path& file)
{
    if (g_source.has && g_source.fetch && !OnDisk(file) && g_source.has(file))
    {
        g_source.fetch(file);
    }
}

} // namespace tg
