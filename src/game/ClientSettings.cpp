#include "game/ClientSettings.h"

#include "core/Json.h"

#include <algorithm>

namespace tg::game
{

ClientSettings LoadClientSettings(const std::filesystem::path& file, std::string* error)
{
    ClientSettings s;
    std::error_code ec;
    if (!std::filesystem::exists(file, ec))
    {
        return s;
    }
    const auto json = LoadJsonFile(file, error);
    if (!json || !json->is_object())
    {
        return s;
    }
    // A value of the wrong kind keeps the default.
    const auto get = [&](const char* key, auto& value)
    {
        value = JsonGetOr(*json, key, value);
    };
    get("playerName", s.playerName);
    get("recentServers", s.recentServers);
    get("reticleOnHit", s.reticleOnHit);
    get("reticleDistance", s.reticleDistance);
    get("offlineMap", s.offlineMap);
    get("offlineMode", s.offlineMode);
    get("blockedNames", s.blockedNames);
    get("hideFiltered", s.hideFiltered);
    get("knownServers", s.knownServers);
    get("centralUrl", s.centralUrl);
    get("graphicsQuality", s.graphicsQuality);
    get("masterVolume", s.masterVolume);
    get("effectsVolume", s.effectsVolume);
    get("enginesVolume", s.enginesVolume);
    get("interfaceVolume", s.interfaceVolume);
    for (float* v : {&s.masterVolume, &s.effectsVolume, &s.enginesVolume, &s.interfaceVolume})
    {
        *v = std::clamp(*v, 0.0f, 1.0f);
    }
    if (s.graphicsQuality != "low" && s.graphicsQuality != "medium" && s.graphicsQuality != "high")
    {
        s.graphicsQuality = "high";
    }
    if (const auto it = json->find("effects"); it != json->end() && it->is_object())
    {
        for (const auto& [name, on] : it->items())
        {
            if (on.is_boolean())
            {
                s.effectOverrides[name] = on.get<bool>();
            }
        }
    }
    std::erase_if(s.blockedNames,
                  [](const std::string& n)
                  {
                      return n.empty();
                  });
    s.reticleDistance = std::clamp(s.reticleDistance, 1.0f, 1000.0f);
    std::erase_if(s.recentServers,
                  [](const std::string& a)
                  {
                      return a.empty();
                  });
    if (s.recentServers.size() > MAX_RECENT_SERVERS)
    {
        s.recentServers.resize(MAX_RECENT_SERVERS);
    }
    return s;
}

bool SaveClientSettings(const std::filesystem::path& file, const ClientSettings& s)
{
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    Json json;
    json["playerName"] = s.playerName;
    json["recentServers"] = s.recentServers;
    json["reticleOnHit"] = s.reticleOnHit;
    json["blockedNames"] = s.blockedNames;
    json["hideFiltered"] = s.hideFiltered;
    json["knownServers"] = s.knownServers;
    json["centralUrl"] = s.centralUrl;
    json["graphicsQuality"] = s.graphicsQuality;
    json["masterVolume"] = s.masterVolume;
    json["effectsVolume"] = s.effectsVolume;
    json["enginesVolume"] = s.enginesVolume;
    json["interfaceVolume"] = s.interfaceVolume;
    json["effects"] = Json::object();
    for (const auto& [name, on] : s.effectOverrides)
    {
        json["effects"][name] = on;
    }
    json["reticleDistance"] = s.reticleDistance;
    json["offlineMap"] = s.offlineMap;
    json["offlineMode"] = s.offlineMode;
    return SaveJsonFile(file, json);
}

void RememberServer(ClientSettings& settings, const std::string& address)
{
    if (address.empty())
    {
        return;
    }
    std::erase(settings.recentServers, address);
    settings.recentServers.insert(settings.recentServers.begin(), address);
    if (settings.recentServers.size() > MAX_RECENT_SERVERS)
    {
        settings.recentServers.resize(MAX_RECENT_SERVERS);
    }
}

} // namespace tg::game
