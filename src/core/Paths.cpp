#include "core/Paths.h"

#include "core/Version.h"

#include <cstdlib>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace tg
{

std::filesystem::path ExecutableDir()
{
#ifdef _WIN32
    wchar_t buffer[MAX_PATH * 4];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer))
    {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buffer).parent_path();
#else
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::current_path() : exe.parent_path();
#endif
}

std::optional<std::filesystem::path> FindDataDir()
{
    std::error_code ec;
    if (const char* env = std::getenv("TANKGAME_DATA"); env && *env)
    {
        if (std::filesystem::is_directory(env, ec))
        {
            return std::filesystem::path(env);
        }
        return std::nullopt;
    }
    std::filesystem::path dir = ExecutableDir();
    for (int i = 0; i < 5; ++i)
    {
        const auto candidate = dir / "data";
        if (std::filesystem::is_directory(candidate, ec))
        {
            return candidate;
        }
        if (!dir.has_parent_path() || dir.parent_path() == dir)
        {
            break;
        }
        dir = dir.parent_path();
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> UserDataDir()
{
    std::filesystem::path base;
#ifdef _WIN32
    if (const wchar_t* appData = _wgetenv(L"APPDATA"); appData && *appData)
    {
        base = appData;
    }
#else
    if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data)
    {
        base = data;
    }
    else if (const char* home = std::getenv("HOME"); home && *home)
    {
        base = std::filesystem::path(home) / ".local" / "share";
    }
#endif
    if (base.empty())
    {
        return std::nullopt;
    }
    return base / GAME_NAME / GAME_NAME;
}

std::string PathText(const std::filesystem::path& path)
{
    const auto text = path.generic_u8string();
    return {text.begin(), text.end()};
}

} // namespace tg
