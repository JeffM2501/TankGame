#pragma once

// What the client remembers between runs (settings.json beside the download
// cache, in the user's app data folder): the name to play under, the
// servers joined lately and their keys, the crosshair, the last offline
// game, chat choices (blocked players, filtered lines), graphics quality,
// the display, the mouse and the keys.

#include "game/Controls.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace tg::game
{

#ifdef __EMSCRIPTEN__
inline constexpr const char* DEFAULT_GRAPHICS_QUALITY = "medium"; // a browser runs on any computer
#else
inline constexpr const char* DEFAULT_GRAPHICS_QUALITY = "high";
#endif

struct ClientSettings
{
    std::string playerName;                 // empty: ask (the menu suggests "player")
    std::vector<std::string> recentServers; // "host" or "host:port", most recent first
    bool reticleOnHit = true;
    float reticleDistance = 50.0f; // metres, for the fixed crosshair
    std::string offlineMap = "proving_ground";
    std::string offlineMode; // "", ffa, tdm or ctf ("" = practice)
    // The last match against bots; a newcomer's first is an easy team game.
    std::string botMap = "gatehouse";
    std::string botMode = "tdm";   // ffa, tdm or ctf
    std::string botSkill = "easy"; // easy, normal or hard
    int botCount = 7;
    std::vector<std::string> blockedNames; // chat and DMs from these players are hidden
    bool hideFiltered = false;             // hide chat lines the server's filter masked (else show the ***)
    // "host:port" -> the server's identity key (hex), learned on the first
    // visit; a different key later gets a warning.
    std::map<std::string, std::string> knownServers;
    // The central service for signing in (https://..., or http:// on this
    // machine for development); empty: the build's own (DEFAULT_CENTRAL_URL).
    std::string centralUrl;
    std::string graphicsQuality = DEFAULT_GRAPHICS_QUALITY; // low, medium or high: shadow size, cascades and distance, effects
    // Effects switched apart from the preset, by name (bloom, fxaa, ssao, lights,
    // decals): on or off. Choosing a preset clears them.
    std::map<std::string, bool> effectOverrides;
    // Sound volumes, 0-1: everything, then each bus.
    float masterVolume = 0.8f;
    float effectsVolume = 1.0f;
    float enginesVolume = 1.0f;
    float interfaceVolume = 1.0f;
    // The mouse, the keys and the display.
    float mouseSensitivity = 1.0f; // times the usual speed
    bool invertMouse = false;      // moving the mouse up aims down
    Controls controls;
    bool fullscreen = false;
    bool vsync = true;
    float fieldOfView = 70.0f; // degrees, up and down (the width follows the window's shape)

    bool controlsLearned = false; // the first match's list of controls has done its work
    std::string crashSeen;        // the newest crash report the player was told about (a file name)

    bool operator==(const ClientSettings&) const = default;
};

inline constexpr std::size_t MAX_RECENT_SERVERS = 8;
inline constexpr int MAX_BOTS = 15; // in a match against bots
inline constexpr float MIN_MOUSE_SENSITIVITY = 0.1f, MAX_MOUSE_SENSITIVITY = 5.0f;
inline constexpr float MIN_FIELD_OF_VIEW = 50.0f, MAX_FIELD_OF_VIEW = 90.0f;

// Missing or unreadable files give the defaults (and *error says why, for
// the log); a value of the wrong kind is skipped.
[[nodiscard]] ClientSettings LoadClientSettings(const std::filesystem::path& file, std::string* error = nullptr);
bool SaveClientSettings(const std::filesystem::path& file, const ClientSettings& settings);

// Puts a server at the top of the recent list (once; the list stays short).
void RememberServer(ClientSettings& settings, const std::string& address);

} // namespace tg::game
