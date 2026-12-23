#pragma once

// What the client remembers between runs (settings.json beside the download
// cache, in the user's app data folder): the name to play under, the
// servers joined lately, the crosshair and the last offline game.

#include <filesystem>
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
