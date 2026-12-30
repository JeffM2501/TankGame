#pragma once

// What only the browser version of the client does (docs/WEB.md). On desktop
// all of this is empty, so callers need no #ifdef: `if (browser::ACTIVE)`.

#include "core/Hash.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace tg::client::browser
{

#ifdef __EMSCRIPTEN__

inline constexpr bool ACTIVE = true;

// Gives the page its turn, until it is time to draw again. Every loop that
// draws or waits must call it, or the page hangs. While the page is hidden
// it doesn't come back.
void WaitForNextFrame();

// The page's own origin: https://host.
[[nodiscard]] std::string PageOrigin();

// Asks for the mouse (pointer lock). The browser decides: it says no without
// a recent click, and for a second or so after the player pressed Esc.
void AskForMouse();
[[nodiscard]] bool HasMouse();

void SetFullscreen(bool on);
[[nodiscard]] bool IsFullscreen();

// Models and map textures come when they are needed (core/DataFiles.h). Call
// first; the rest is for doing it with a progress bar.
void UseDataFiles();
void StartDataFile(const std::filesystem::path& file); // nothing if it is here or unknown
[[nodiscard]] bool DataFileComing(const std::filesystem::path& file);
void StartRestOfDataFiles(); // quietly, for later
// Is our file the one with this size and hash, made smaller for the web?
[[nodiscard]] bool StandsFor(const std::filesystem::path& file, std::uint64_t size, const ContentHash& hash);

#else

inline constexpr bool ACTIVE = false;

inline void WaitForNextFrame()
{
}
[[nodiscard]] inline std::string PageOrigin()
{
    return {};
}
inline void AskForMouse()
{
}
[[nodiscard]] inline bool HasMouse()
{
    return false;
}
inline void SetFullscreen(bool)
{
}
inline void UseDataFiles()
{
}
inline void StartDataFile(const std::filesystem::path&)
{
}
[[nodiscard]] inline bool DataFileComing(const std::filesystem::path&)
{
    return false;
}
inline void StartRestOfDataFiles()
{
}
[[nodiscard]] inline bool StandsFor(const std::filesystem::path&, std::uint64_t, const ContentHash&)
{
    return false;
}
[[nodiscard]] inline bool IsFullscreen()
{
    return false;
}

#endif

} // namespace tg::client::browser
