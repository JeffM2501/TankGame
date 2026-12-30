#include "game/ClientSettings.h"

#include "core/Json.h"

#include <algorithm>
#include <array>
#include <cstdint>

namespace tg::game
{

namespace
{

// {"forward": [26, 82], ...}: the numbers of Controls.h, 0 for no key. The
// file's keys go first; an action it doesn't name (or not properly) then gets
// its usual keys, but never one the player has put on something else.
Controls ReadControls(const Json& json)
{
    Controls controls = Controls::None();
    std::array<bool, CONTROL_ACTIONS> read{};
    for (const ControlInfo& c : ControlList())
    {
        const auto it = json.find(std::string(c.id));
        if (it == json.end() || !it->is_array() || it->size() > KEYS_PER_ACTION ||
            !std::all_of(it->begin(), it->end(),
                         [](const Json& key)
                         {
                             return key.is_number_integer();
                         }))
        {
            continue;
        }
        read[static_cast<std::size_t>(c.action)] = true;
        for (std::size_t slot = 0; slot < it->size(); ++slot)
        {
            const auto key = (*it)[slot].get<std::int64_t>();
            if (key > 0 && key <= MOUSE_INPUT + MAX_MOUSE_BUTTON && !controls.ActionFor(static_cast<int>(key)))
            {
                controls.Bind(c.action, slot, static_cast<int>(key));
            }
        }
    }
    for (const ControlInfo& c : ControlList())
    {
        for (std::size_t slot = 0; slot < KEYS_PER_ACTION && !read[static_cast<std::size_t>(c.action)]; ++slot)
        {
            if (!controls.ActionFor(c.defaults[slot]))
            {
                controls.Bind(c.action, slot, c.defaults[slot]);
            }
        }
    }
    return controls;
}

} // namespace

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
    get("botMap", s.botMap);
    get("botMode", s.botMode);
    get("botSkill", s.botSkill);
    get("botCount", s.botCount);
    s.botCount = std::clamp(s.botCount, 1, MAX_BOTS);
    if (s.botMode != "ffa" && s.botMode != "tdm" && s.botMode != "ctf")
    {
        s.botMode = ClientSettings{}.botMode;
    }
    if (s.botSkill != "easy" && s.botSkill != "normal" && s.botSkill != "hard")
    {
        s.botSkill = ClientSettings{}.botSkill;
    }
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
    get("mouseSensitivity", s.mouseSensitivity);
    get("invertMouse", s.invertMouse);
    get("fullscreen", s.fullscreen);
    get("vsync", s.vsync);
    get("crashSeen", s.crashSeen);
    get("controlsLearned", s.controlsLearned);
    get("fieldOfView", s.fieldOfView);
    s.mouseSensitivity = std::clamp(s.mouseSensitivity, MIN_MOUSE_SENSITIVITY, MAX_MOUSE_SENSITIVITY);
    s.fieldOfView = std::clamp(s.fieldOfView, MIN_FIELD_OF_VIEW, MAX_FIELD_OF_VIEW);
    if (const auto it = json->find("controls"); it != json->end() && it->is_object())
    {
        s.controls = ReadControls(*it);
    }
    if (s.graphicsQuality != "low" && s.graphicsQuality != "medium" && s.graphicsQuality != "high")
    {
        s.graphicsQuality = DEFAULT_GRAPHICS_QUALITY;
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
    json["mouseSensitivity"] = s.mouseSensitivity;
    json["invertMouse"] = s.invertMouse;
    json["fullscreen"] = s.fullscreen;
    json["vsync"] = s.vsync;
    json["crashSeen"] = s.crashSeen;
    json["controlsLearned"] = s.controlsLearned;
    json["fieldOfView"] = s.fieldOfView;
    json["controls"] = Json::object();
    for (const ControlInfo& c : ControlList())
    {
        json["controls"][std::string(c.id)] = s.controls.Keys(c.action);
    }
    json["effects"] = Json::object();
    for (const auto& [name, on] : s.effectOverrides)
    {
        json["effects"][name] = on;
    }
    json["reticleDistance"] = s.reticleDistance;
    json["offlineMap"] = s.offlineMap;
    json["offlineMode"] = s.offlineMode;
    json["botMap"] = s.botMap;
    json["botMode"] = s.botMode;
    json["botSkill"] = s.botSkill;
    json["botCount"] = s.botCount;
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
