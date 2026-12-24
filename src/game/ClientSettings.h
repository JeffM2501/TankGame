#pragma once

// What the client remembers between runs (settings.json beside the download
// cache, in the user's app data folder): the name to play under, the
// servers joined lately and their keys, the crosshair, the last offline
// game, chat choices (blocked players, filtered lines) and graphics quality.

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace tg::game {

struct ClientSettings {
    std::string playerName;                 // empty: ask (the menu suggests "player")
    std::vector<std::string> recentServers; // "host" or "host:port", most recent first
    bool reticleOnHit = true;
    float reticleDistance = 50.0f;          // metres, for the fixed crosshair
    std::string offlineMap = "proving_ground";
    std::string offlineMode;                // "", ffa, tdm or ctf ("" = practice)
    std::vector<std::string> blockedNames;  // chat and DMs from these players are hidden
    bool hideFiltered = false;              // hide chat lines the server's filter masked (else show the ***)
    // "host:port" -> the server's identity key (hex), learned on the first
    // visit; a different key later gets a warning.
    std::map<std::string, std::string> knownServers;
    // The central service for signing in (https://..., or http:// on this
    // machine for development); empty: no accounts.
    std::string centralUrl;
    std::string graphicsQuality = "high"; // low, medium or high: shadow size, cascades and distance, effects
    // Effects switched apart from the preset, by name (bloom, fxaa, ssao, lights,
    // decals): on or off. Choosing a preset clears them.
    std::map<std::string, bool> effectOverrides;
    // Sound volumes, 0-1: everything, then each bus.
    float masterVolume = 0.8f;
    float effectsVolume = 1.0f;
    float enginesVolume = 1.0f;
    float interfaceVolume = 1.0f;

    bool operator==(const ClientSettings&) const = default;
};

inline constexpr std::size_t kMaxRecentServers = 8;

// Missing or unreadable files give the defaults (and *error says why, for
// the log); a value of the wrong kind is skipped.
[[nodiscard]] ClientSettings loadClientSettings(const std::filesystem::path& file, std::string* error = nullptr);
bool saveClientSettings(const std::filesystem::path& file, const ClientSettings& settings);

// Puts a server at the top of the recent list (once; the list stays short).
void rememberServer(ClientSettings& settings, const std::string& address);

} // namespace tg::game
