#include "client/Game.h"

#include "client/Browser.h"
#include "core/CrashReport.h"
#include "core/DataFiles.h"
#include "core/Json.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/Version.h"
#include "game/Chat.h"
#include "game/Interest.h"
#include "game/Protocol.h"
#include "game/ServerRoom.h"
#include "net/Net.h"
#include "online/CentralClient.h"
#include "online/Pkce.h"
#include "sim/ModelSetup.h"
#include "sim/RoomScripts.h"
#include "sim/Visibility.h"

#include <SDL3/SDL.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <fstream>
#include <iterator>

namespace tg::client
{

namespace
{

constexpr float MOUSE_SENSITIVITY = 0.0025f; // radians per pixel, at the settings' 1.0
constexpr float MIN_PITCH = glm::radians(-10.0f);
constexpr float MAX_PITCH = glm::radians(30.0f);
constexpr double CONNECT_TIMEOUT_SECONDS = 5.0;

// The builds with a key of their own, in the order of their ControlActions.
constexpr const char* PRESETS[] = {"scout", "support", "sniper", "tank"};
constexpr const char* STARTERS[] = {"light", "medium", "heavy"};

float WrapAngle(float a)
{
    a = std::fmod(a + glm::pi<float>(), glm::two_pi<float>());
    if (a < 0.0f)
    {
        a += glm::two_pi<float>();
    }
    return a - glm::pi<float>();
}

float LerpAngle(float a, float b, float t)
{
    return a + WrapAngle(b - a) * t;
}

// Shared with the editor (render/MapDraw.h).
using render::BoxMatrix;
using render::TeamColor;

// Tints applied to tank models in team modes (free-for-all keeps the model's colours).
glm::vec4 TeamTint(int team, int teams)
{
    if (teams <= 1)
    {
        return {1.0f, 1.0f, 1.0f, 1.0f};
    }
    switch (team)
    {
    case 0:
        return {1.35f, 0.75f, 0.70f, 1.0f};
    case 1:
        return {0.75f, 0.85f, 1.35f, 1.0f};
    case 2:
        return {0.80f, 1.30f, 0.75f, 1.0f};
    case 3:
        return {1.30f, 1.20f, 0.70f, 1.0f};
    default:
        return {1.0f, 1.0f, 1.0f, 1.0f};
    }
}

// Placeholder sound for a weapon, by how it behaves.
std::pair<audio::Sound, float> WeaponSound(const sim::WeaponDef* w)
{
    if (!w)
    {
        return {audio::Sound::CANNON, 1.0f};
    }
    switch (w->type)
    {
    case sim::WeaponType::HITSCAN:
        if (w->heal > 0.0f)
        {
            return {audio::Sound::HEAL, 1.3f};
        }
        return {audio::Sound::LASER, w->damage > 0.0f ? std::clamp(1.4f - w->damage / 100.0f, 0.7f, 1.4f) : 1.6f};
    case sim::WeaponType::AREA:
        return {audio::Sound::HEAL, 1.0f};
    case sim::WeaponType::SHIELD:
        return {audio::Sound::DEFLECT, 1.0f};
    case sim::WeaponType::PROJECTILE:
        break;
    }
    if (w->homing > 0.0f || w->lock != sim::LockMode::NONE)
    {
        return {audio::Sound::MISSILE, 1.0f};
    }
    if (w->gravity > 0.0f)
    {
        return {audio::Sound::MORTAR, 1.0f};
    }
    if (w->pellets > 1)
    {
        return {audio::Sound::SHOTGUN, 1.0f};
    }
    return {audio::Sound::CANNON, std::clamp(1.35f - w->damage / 100.0f, 0.75f, 1.4f)};
}

std::string Ordinal(int n)
{
    const int mod100 = n % 100;
    const char* suffix = (mod100 >= 11 && mod100 <= 13) ? "th"
                         : n % 10 == 1                  ? "st"
                         : n % 10 == 2                  ? "nd"
                         : n % 10 == 3                  ? "rd"
                                                        : "th";
    return std::to_string(n) + suffix;
}

std::string ClockText(float seconds)
{
    const int s = static_cast<int>(std::ceil(std::max(0.0f, seconds)));
    return std::format("{}:{:02}", s / 60, s % 60);
}

// A box stretched between two points (beams), `thickness` across.
glm::mat4 SegmentMatrix(const glm::vec3& a, const glm::vec3& b, float thickness)
{
    const glm::vec3 d = b - a;
    const float length = glm::length(d);
    if (length < 1e-4f)
    {
        return glm::scale(glm::translate(glm::mat4(1.0f), a), glm::vec3(thickness));
    }
    const float yaw = std::atan2(d.x, d.z);
    const float pitch = std::asin(std::clamp(d.y / length, -1.0f, 1.0f));
    glm::mat4 m = glm::translate(glm::mat4(1.0f), (a + b) * 0.5f);
    m = glm::rotate(m, yaw, glm::vec3(0, 1, 0));
    m = glm::rotate(m, -pitch, glm::vec3(1, 0, 0));
    return glm::scale(m, glm::vec3(thickness, thickness, length));
}

template <class T>
const T* FindById(const std::vector<T>& items, std::uint32_t id)
{
    for (const T& item : items)
    {
        if (item.id == id)
        {
            return &item;
        }
    }
    return nullptr;
}

std::string Describe(const sim::Tank& t)
{
    std::string s = t.chassis ? t.chassis->id : "?";
    for (const sim::WeaponDef* w : t.weapons)
    {
        if (w)
        {
            s += " | " + w->name;
        }
    }
    for (const sim::AccessoryDef* a : t.passives)
    {
        s += " | " + a->name;
    }
    if (t.active)
    {
        s += " | " + t.active->name;
    }
    return s;
}

} // namespace

Game::Game() = default;
Game::~Game()
{
    if (m_transport)
    {
        m_transport->Disconnect();
    }
    m_central.reset(); // joins its thread
}

bool Game::FetchDataFiles(const std::vector<std::filesystem::path>& files, const std::string& what, std::string* error)
{
    std::vector<std::filesystem::path> coming;
    for (const auto& file : files)
    {
        browser::StartDataFile(file);
        if (browser::DataFileComing(file))
        {
            coming.push_back(file);
        }
    }
    const std::size_t total = coming.size();
    while (!coming.empty())
    {
        DrawLoading(what, 1.0f - static_cast<float>(coming.size()) / static_cast<float>(total));
        if (m_session && !PumpNetwork(0, error)) // stays connected meanwhile
        {
            return false;
        }
        std::erase_if(coming, [](const auto& file) { return !browser::DataFileComing(file); });
    }
    if (browser::ACTIVE)
    {
        std::error_code ec;
        for (const auto& file : files)
        {
            if (!std::filesystem::exists(file, ec))
            {
                *error = "Could not download part of the game (" + file.filename().string() +
                         "). Check the connection, then reload the page.";
                return false;
            }
        }
    }
    return true;
}

bool Game::LoadKit(std::string* error)
{
    if (m_kitLoaded)
    {
        return true;
    }
    const std::vector<std::string> models = m_defs.visuals.ModelNames();
    std::vector<std::filesystem::path> files;
    for (const std::string& name : models)
    {
        files.push_back(sim::ModelFile(m_dataDir / "models", name));
    }
    for (const auto& [name, material] : m_defs.materials.materials)
    {
        for (const std::string& texture : {material.albedo, material.normal, material.roughnessMap, material.metallicMap})
        {
            if (!texture.empty())
            {
                files.push_back(m_dataDir / "textures" / (texture + ".png"));
            }
        }
    }
    if (!FetchDataFiles(files, "Downloading the tanks...", error))
    {
        return false;
    }
    std::vector<std::string> warnings;
    m_looks.Create(m_renderer, m_defs.materials, m_dataDir, &warnings);
    for (const std::string& w : warnings)
    {
        TG_WARN("materials: {}", w);
    }
    // The tank kit, from our own data (a server's differing models replace them online).
    for (const std::string& name : models)
    {
        if (PropModel(name).nodes.empty())
        {
            *error = "tank model '" + name + "' failed to load";
            return false;
        }
    }
    m_kitLoaded = true;
    return true;
}

std::vector<std::filesystem::path> Game::ModelsOfMap(const std::string& name) const
{
    std::vector<std::filesystem::path> files;
    if (!browser::ACTIVE)
    {
        return files; // they are here
    }
    const auto json = LoadJsonFile(sim::ResolveMapPath(m_dataDir, name), nullptr);
    if (!json)
    {
        return files; // loading the map says why
    }
    const auto collect = [&](const auto& self, const Json& j) -> void
    {
        if (j.is_object() && j.contains("model") && j["model"].is_object())
        {
            const auto file = sim::ModelFile(m_dataDir / "models", JsonGetOr<std::string>(j["model"], "name", ""));
            if (DataFileExists(file))
            {
                files.push_back(file);
            }
        }
        if (j.is_structured())
        {
            for (const Json& child : j)
            {
                self(self, child);
            }
        }
    };
    collect(collect, *json);
    return files;
}

bool Game::LoadMap(const std::string& name, std::optional<sim::CompiledMap>& map, std::string* error)
{
    map = sim::LoadMap(sim::ResolveMapPath(m_dataDir, name), error);
    if (!map)
    {
        return false;
    }
    // The props are drawn from our own model files; say if they aren't the ones the map was compiled with.
    for (const sim::AssetRef& asset : map->map.assets)
    {
        const auto model = sim::ModelFile(m_dataDir / "models", asset.name);
        const bool setup = asset.kind == sim::AssetKind::MODEL_SETUP;
        const auto hash = HashFile(setup ? sim::ModelSetupFile(model) : model);
        if (!hash || *hash != asset.hash)
        {
            TG_WARN("{} '{}' is missing or differs from the one map '{}' was compiled with",
                    setup ? "model setup" : "model", asset.name, name);
        }
    }
    return true;
}

std::optional<sim::Loadout> Game::BuildLoadout(std::string* error) const
{
    sim::Loadout l;
    if (!m_options.preset.empty())
    {
        const auto it = m_defs.presets.find(m_options.preset);
        if (it == m_defs.presets.end())
        {
            *error = "unknown preset '" + m_options.preset + "'";
            return std::nullopt;
        }
        l = it->second.loadout;
    }
    else
    {
        l = m_defs.DefaultLoadout(m_options.chassis);
        l.chassis = m_options.chassis;
    }
    auto pick = [](const std::optional<std::string>& value, std::string& out)
    {
        if (value)
        {
            out = *value == "none" ? std::string() : *value;
        }
    };
    pick(m_options.mainWeapon, l.main);
    pick(m_options.altWeapon, l.alt);
    pick(m_options.active, l.active);
    if (m_options.passives)
    {
        l.passives = *m_options.passives;
    }
    if (std::string why = sim::ValidateLoadout(m_defs, l); !why.empty())
    {
        *error = "invalid loadout: " + why;
        return std::nullopt;
    }
    return l;
}

bool Game::Init(SDL_Window* window, const GameOptions& options, std::string* error)
{
    m_window = window;
    m_options = options;

    const auto dataDir = FindDataDir();
    if (!dataDir)
    {
        *error = "data/ directory not found (set TANKGAME_DATA)";
        return false;
    }
    m_dataDir = *dataDir;
    browser::UseDataFiles();
    auto defs = sim::LoadDefs(m_dataDir, error);
    if (!defs)
    {
        return false;
    }
    m_defs = std::move(*defs);
    const auto loadout = BuildLoadout(error);
    if (!loadout)
    {
        return false;
    }

    if (options.sound)
    {
        std::string audioError;
        if (!m_audio.Init(m_dataDir / "sounds", &audioError))
        {
            TG_WARN("no sound: {}", audioError);
        }
    }

    const std::filesystem::path shaderDir = std::filesystem::path(SDL_GetBasePath()) / "shaders";
    if (!m_renderer.Init(window, shaderDir, error))
    {
        return false;
    }
    if (!m_ui.Init(m_renderer, m_dataDir, m_defs, error))
    {
        return false;
    }
    m_cube = m_renderer.CreateMesh(render::MakeCube());
    m_wedge = m_renderer.CreateMesh(render::MakeWedge());
    m_cylinder = m_renderer.CreateMesh(render::MakeCylinder());
    m_sphere = m_renderer.CreateMesh(render::MakeSphere());
    m_puff = m_renderer.CreateMesh(render::MakePuff());
    {
        render::PbrMaterial shiny; // polished metal, tinted by each draw's colour (shell casings)
        shiny.metallic = 1.0f;
        shiny.roughness = 0.22f;
        m_shinyMetal = m_renderer.CreateMaterial(shiny);
    }
    m_shieldSphere = m_renderer.CreateMesh(render::MakeSphere(48, 32));
    m_beamTube = m_renderer.CreateMesh(render::MakeBeamTube());
    MakeShieldArcs(m_defs);
    if (!browser::ACTIVE && !LoadKit(error))
    {
        return false;
    }

    // Settings: the name, recent servers, crosshair and last offline game.
    {
        char* pref = SDL_GetPrefPath(GAME_NAME, GAME_NAME);
        m_settingsFile = (pref ? std::filesystem::path(pref) : m_dataDir.parent_path()) / "settings.json";
        SDL_free(pref);
        std::string why;
        m_settings = game::LoadClientSettings(m_settingsFile, &why);
        if (!why.empty())
        {
            TG_WARN("settings: {}", why);
        }
        if (!m_options.nameSet && !m_settings.playerName.empty())
        {
            m_options.playerName = m_settings.playerName;
        }
        if (!m_options.reticleSet)
        {
            m_options.reticleOnHit = m_settings.reticleOnHit;
            m_options.reticleDistance = m_settings.reticleDistance;
        }
        ApplyGraphicsQuality(render::ParseQuality(m_settings.graphicsQuality).value_or(render::Quality::HIGH));
    }
    ApplyVolumes();
    ApplyDisplay();
    RefreshSettings();
    m_renderer.SetProfile(&m_profile);
    m_perfVisible = options.perfOverlay;

    StartCentral();

    if (!options.connectHost.empty())
    {
        return StartOnline(error);
    }
    if (options.startInMenu)
    {
        OpenMainMenu("", false);
        browser::StartRestOfDataFiles();
        return true;
    }
    return options.bots > 0 ? StartBots(error) : StartOffline(error);
}

bool Game::StartBots(std::string* error)
{
    game::RoomSpec room;
    room.name = "Bots";
    room.map = m_options.map;
    room.mode = sim::ParseMode(m_options.mode.empty() ? "tdm" : m_options.mode);
    const auto skill = game::ParseBotSkill(m_options.botSkill);
    if (!room.mode || *room.mode == sim::GameMode::LOBBY || !skill)
    {
        *error = room.mode && *room.mode != sim::GameMode::LOBBY
                     ? "unknown bot skill '" + m_options.botSkill + "' (easy, normal or hard)"
                     : "unknown mode '" + m_options.mode + "' (ffa, tdm or ctf)";
        return false;
    }
    room.bots = std::clamp(m_options.bots, 1, game::MAX_BOTS);
    room.botSkill = *skill;
    if (!LoadKit(error) || !FetchDataFiles(ModelsOfMap(room.map), "Downloading the map...", error))
    {
        return false;
    }
    DrawLoading("Setting up the match...", -1.0f);
    m_localServer = game::LocalServer::Start(m_defs, m_dataDir, room, error);
    if (!m_localServer)
    {
        if (const std::string prefix = "room '" + room.name + "': "; error->starts_with(prefix))
        {
            error->erase(0, prefix.size()); // the player never named one
        }
        return false;
    }
    // Joined like any no-auth server; what the player chose for real ones is kept.
    const GameOptions before = m_options;
    m_options.connectHost = "127.0.0.1";
    m_options.port = m_localServer->Port();
    m_options.room.clear();
    m_options.noAuth = true;
    m_options.serverId = 0;
    const bool ok = StartOnline(error);
    m_options.connectHost = before.connectHost;
    m_options.port = before.port;
    m_options.room = before.room;
    m_options.noAuth = before.noAuth;
    m_options.serverId = before.serverId;
    return ok;
}

bool Game::StartOffline(std::string* error)
{
    const auto loadout = BuildLoadout(error);
    if (!loadout)
    {
        return false;
    }
    if (!LoadKit(error) || !FetchDataFiles(ModelsOfMap(m_options.map), "Downloading the map...", error))
    {
        return false;
    }
    std::optional<sim::CompiledMap> compiled;
    if (!LoadMap(m_options.map, compiled, error))
    {
        return false;
    }
    const sim::Map* map = &compiled->map;
    sim::WorldRules rules; // practice: no match rules
    if (!m_options.mode.empty())
    {
        const auto mode = sim::ParseMode(m_options.mode);
        if (!mode)
        {
            *error = "unknown mode '" + m_options.mode + "' (ffa, tdm or ctf)";
            return false;
        }
        rules.mode = *mode;
        rules.teams = *mode == sim::GameMode::FREE_FOR_ALL || *mode == sim::GameMode::LOBBY ? 1 : 2;
        rules.scoreLimit = m_defs.match.DefaultsFor(*mode).scoreLimit;
        rules.timeLimit = m_defs.match.DefaultsFor(*mode).timeLimit;
        if (std::string why = game::CheckMapForMode(*map, *mode, rules.teams); !why.empty())
        {
            *error = why;
            return false;
        }
    }
    auto world = std::make_unique<sim::World>(m_defs, *map, rules);
    if (!m_options.mode.empty())
    {
        // The map's script, as a server would run it (over the mode's rules, which every World runs).
        const auto scripts =
            sim::LoadRoomScripts(m_dataDir, *map, std::filesystem::path(m_options.map).stem().string(), {}, error);
        if (!scripts)
        {
            return false;
        }
        for (const sim::RoomScript& s : *scripts)
        {
            TG_INFO("script '{}' ({}): {}", s.name, sim::LayerName(s.layer), s.file.generic_string());
        }
        world->SetScripts(sim::ProgramsOf(*scripts));
    }
    m_world = std::move(world);
    m_offlineTankId = m_world->AddTank(*loadout, 0, 0.0f, !m_options.autopilot);
    m_world->SetTankName(m_offlineTankId, m_options.playerName);
    m_prevTanks = m_world->Tanks();
    m_prevProjectiles = m_world->Projectiles();
    EnterPlay();
    return true;
}

bool Game::StartOnline(std::string* error)
{
    if (!LoadKit(error) || !Connect(error))
    {
        return false;
    }
    EnterPlay();
    return true;
}

void Game::EnterPlay()
{
    m_clock = FixedTimestep(60.0);
    ResetRoomView();
    const sim::Map& map = GetWorld().GetMap();
    TG_INFO("map '{}' by {}: {} solids, {} targets", map.name, map.author, GetWorld().Solids().size(),
            GetWorld().Targets().size());
    TG_INFO("controls: Esc, then Settings, lists and changes the keys{}",
            m_session ? "; /help in the chat lists its commands" : "");
    if (!Practice())
    {
        TG_INFO("{} on '{}', {} team{}", sim::ModeName(GetWorld().Rules().mode), map.name, GetWorld().Rules().teams,
                GetWorld().Rules().teams == 1 ? "" : "s");
    }
    // Autopilot leaves the mouse alone so it can run while you use other windows.
    if (!m_options.autopilot)
    {
        SetMouseCaptured(true);
    }
    m_controlsHelp.StartMatch(m_settings.controlsLearned || m_options.autopilot);
}

void Game::DropGame()
{
    m_controlsHelp.Close();
    if (m_transport)
    {
        m_transport->Disconnect();
    }
    m_ui.SetDefs(m_defs); // the room's go with the session
    m_session.reset();
    m_transport.reset();
    m_localServer.reset();
    m_content.reset();
    m_modelKeys.clear();
    m_world.reset();
    m_offlineTankId = 0;
    m_prevTanks.clear();
    m_prevProjectiles.clear();
    m_offlineVisibility.Clear();
    m_roomChangesSeen = 0;
    m_roomListsSeen = 0;
    m_hud = {};
    m_ui.CloseLoadout();
    m_ui.HideGameMenu();
    m_ui.HideRooms();
    if (m_ui.SettingsOpen())
    {
        m_ui.HideSettings();
    }
}

void Game::OpenMainMenu(const std::string& status, bool bad)
{
    DropGame();
    SetMouseCaptured(false);
    ui::MainMenuState state;
    state.name = m_options.playerName;
    state.address = m_settings.recentServers.empty() ? std::string("127.0.0.1") : m_settings.recentServers.front();
    state.recent = m_settings.recentServers;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(m_dataDir / "maps", ec))
    {
        if (entry.path().extension() == ".json")
        {
            state.maps.push_back(entry.path().stem().string());
        }
    }
    std::sort(state.maps.begin(), state.maps.end());
    state.offlineMap = m_settings.offlineMap;
    state.offlineMode = m_settings.offlineMode;
    state.botMap = m_settings.botMap;
    state.botMode = m_settings.botMode;
    state.botSkill = m_settings.botSkill;
    state.botCount = m_settings.botCount;
    state.status = status;
    state.statusBad = bad;
    // After a crash, once: where its report is.
    if (const auto report = crash::NewestReport(log::File().parent_path(), "client"); report && status.empty())
    {
        if (const std::string name = PathText(report->filename()); name != m_settings.crashSeen)
        {
            state.status = "The game crashed last time. The report is in Settings, under Help.";
            state.statusBad = true;
            m_settings.crashSeen = name;
            SaveSettings();
        }
    }
    state.noAuth = m_options.noAuth;
    m_ui.ShowMainMenu(state);
    m_serversAt = -1e9; // a fresh server list
}

void Game::StartCentral()
{
    if (!browser::ACTIVE && !m_options.centralUrl.empty() && m_options.centralUrl != m_settings.centralUrl)
    {
        m_settings.centralUrl = m_options.centralUrl;
        SaveSettings();
    }
    // The browser version's page comes from the account service's own address.
    const std::string address = browser::ACTIVE               ? browser::PageOrigin()
                                : m_settings.centralUrl.empty() ? DEFAULT_CENTRAL_URL
                                                                : m_settings.centralUrl;
    if (address.empty())
    {
        return;
    }
    std::string why;
    const auto url = online::CheckServiceUrl(address, &why);
    if (!url)
    {
        TG_WARN("account service {}: {}", address, why);
        return;
    }
    online::CentralClient::Config config;
    config.serviceUrl = *url;
    config.rememberSession = !m_options.noRemember;
    // The browser is opened from this thread (SDL wants the main thread).
    config.openUrl = [this](const std::string& address)
    {
        const std::lock_guard lock(m_openUrlMutex);
        m_openUrls.push_back(address);
        return true;
    };
    m_central = std::make_unique<online::CentralClient>(std::move(config));
    m_central->Start();
    m_ui.SetStatsAvailable(true);
    if (!m_options.claimServer.empty())
    {
        m_central->ClaimServer(m_options.claimServer); // after the saved sign-in is resumed
    }
    m_account.enabled = true;
    m_account.note = "Connecting to " + *url + "...";
    UpdateQuickplay();
    m_ui.SetAccount(m_account);
    TG_INFO("account service: {}", *url);
}

void Game::PollCentral()
{
    if (!m_central)
    {
        return;
    }
    std::vector<std::string> urls;
    {
        const std::lock_guard lock(m_openUrlMutex);
        urls.swap(m_openUrls);
    }
    for (const std::string& url : urls)
    {
        if (!SDL_OpenURL(url.c_str()))
        {
            TG_WARN("cannot open the browser: {}", SDL_GetError());
            m_central->CancelSignIn();
        }
    }
    bool changed = false;
    for (online::CentralEvent& e : m_central->Poll())
    {
        changed = true;
        switch (e.kind)
        {
        case online::CentralEvent::Kind::PROVIDERS:
        {
            static const std::map<std::string, std::string> LABELS = {
                {"discord", "Discord"}, {"github", "GitHub"}, {"google", "Google"}, {"fake", "Test sign-in"}};
            m_account.providers.clear();
            m_providerIds.clear();
            for (const std::string& id : e.providers)
            {
                const auto label = LABELS.contains(id) ? LABELS.at(id) : id;
                m_account.providers.push_back(label);
                m_providerIds[label] = id;
            }
            if (!m_central->SignedIn())
            {
                m_account.note = m_account.providers.empty() ? "This account service offers no sign-in" : "";
            }
            m_account.noteBad = false;
            break;
        }
        case online::CentralEvent::Kind::WAITING:
            m_account.waiting = true;
            m_account.note = e.text;
            m_account.noteBad = false;
            break;
        case online::CentralEvent::Kind::SIGNED_IN:
            m_account.waiting = false;
            m_account.name = e.account.displayName;
            m_account.note.clear();
            m_account.noteBad = false;
            m_accountId = e.account.id;
            m_accountName = e.account.displayName;
            m_ui.SetFriendsAvailable(true);
            m_presenceAt = -1e9;
            TG_INFO("signed in as {} (account {})", e.account.displayName, e.account.id);
            break;
        case online::CentralEvent::Kind::SIGNED_OUT:
            ForgetFriends();
            m_account.waiting = false;
            m_account.name.clear();
            m_account.note = e.text;
            m_account.noteBad = false;
            TG_INFO("signed out{}", e.text.empty() ? "" : ": " + e.text);
            break;
        case online::CentralEvent::Kind::FAILED:
            m_account.waiting = false;
            m_account.note = e.text;
            m_account.noteBad = true;
            TG_WARN("account service: {}", e.text);
            break;
        case online::CentralEvent::Kind::SERVERS:
            m_servers = std::move(e.servers);
            m_account.servers.clear();
            for (const online::ListedServer& s : m_servers)
            {
                ui::ServerRow row;
                row.name = s.name;
                row.official = s.official;
                row.detail = std::format("{} of {} players - {} room{} - {}:{}", s.players, s.maxPlayers,
                                         s.rooms.size(), s.rooms.size() == 1 ? "" : "s", s.address, s.port);
                if (browser::ACTIVE && s.webUrl.empty())
                {
                    row.detail += " - desktop game only";
                }
                m_account.servers.push_back(std::move(row));
            }
            m_serversListed = true;
            m_account.serversNote = m_servers.empty() ? "No servers are listed right now" : "";
            break;
        case online::CentralEvent::Kind::TICKET:
            m_ticket = std::move(e.ticket);
            break;
        case online::CentralEvent::Kind::JOIN_FAILED:
            m_joinFailure = e.text.empty() ? std::string("the account service gave no ticket") : e.text;
            break;
        case online::CentralEvent::Kind::CLAIMED:
            m_account.note = e.text;
            m_account.noteBad = false;
            TG_INFO("account service: {}", e.text);
            break;
        case online::CentralEvent::Kind::FRIENDS:
        case online::CentralEvent::Kind::PRESENCE:
        case online::CentralEvent::Kind::FRIEND_CHAT:
        case online::CentralEvent::Kind::FRIEND_CHAT_REFUSED:
        case online::CentralEvent::Kind::FRIEND_NOTICE:
        case online::CentralEvent::Kind::SOCIAL:
            OnFriendsEvent(e);
            break;
        case online::CentralEvent::Kind::STATS:
        case online::CentralEvent::Kind::STATS_FAILED:
            OnStatsEvent(e);
            break;
        }
    }
    UpdatePresence();
    // The server list, while the main menu is up.
    if (!InGame() && MonotonicSeconds() - m_serversAt > 30.0)
    {
        m_serversAt = MonotonicSeconds();
        m_central->ListServers();
    }
    if (changed)
    {
        UpdateQuickplay();
        m_ui.SetAccount(m_account);
    }
}

void Game::UpdateQuickplay()
{
    const online::ListedServer* server = online::QuickplayServer(m_servers);
    m_account.quickplay = server != nullptr && !m_account.name.empty();
    if (!m_serversListed)
    {
        m_account.quickplayNote = m_account.noteBad ? "No server list yet: try Refresh" : "Looking for servers...";
    }
    else if (!server)
    {
        m_account.quickplayNote =
            "No game server is running on " + online::ServiceHost(m_central->ServiceUrl()) + " right now";
    }
    else if (m_account.name.empty())
    {
        m_account.quickplayNote = "Sign in to join " + server->name;
    }
    else
    {
        m_account.quickplayNote = "Straight into " + server->name;
    }
}

bool Game::FetchTicket(const net::PublicKey& connectionKey, std::string* error)
{
    if (!m_central)
    {
        *error = "no account service is set (--central URL); to join a local server, choose \"Local server, no "
                 "auth\" (or --no-auth)";
        return false;
    }
    m_ticket.reset();
    m_joinFailure.clear();
    m_serverId = 0;
    if (m_options.serverId != 0)
    {
        m_central->Join(m_options.serverId, connectionKey);
    }
    else
    {
        m_central->Join(
            std::format("{}:{}", m_options.connectHost, m_options.port ? m_options.port : net::DEFAULT_PORT),
            connectionKey);
    }
    const double deadline = MonotonicSeconds() + CONNECT_TIMEOUT_SECONDS;
    while (!m_ticket && m_joinFailure.empty())
    {
        if (MonotonicSeconds() > deadline)
        {
            *error = "the account service didn't answer in time";
            return false;
        }
        SDL_PumpEvents();
        PollCentral();
        DrawLoading("Asking the account service to let you in...", -1.0f);
        if (!browser::ACTIVE) // it has waited for the next frame
        {
            SDL_Delay(10);
        }
    }
    if (!m_ticket)
    {
        *error = m_joinFailure;
        return false;
    }
    if (browser::ACTIVE && m_ticket->webUrl.empty())
    {
        *error = m_ticket->name + " doesn't take players in browsers: join it with the desktop game";
        return false;
    }
    // From here on, the server is where (and who) the account service says.
    m_serverId = m_ticket->serverId;
    m_options.connectHost = m_ticket->address;
    m_options.port = m_ticket->port;
    TG_INFO("join ticket for {} (server {}) at {}:{}", m_ticket->name, m_ticket->serverId, m_ticket->address,
            m_ticket->port);
    return true;
}

void Game::ApplyGraphicsQuality(render::Quality quality)
{
    m_renderer.SetQuality(quality);
    std::string label = render::QualityName(quality);
    label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
    m_ui.SetGraphicsQuality(label);
    ApplyEffects();
}

void Game::ApplyVolumes()
{
    m_audio.SetVolumes(m_settings.masterVolume, m_settings.effectsVolume, m_settings.enginesVolume,
                       m_settings.interfaceVolume);
    const auto percent = [](float v)
    {
        return static_cast<int>(std::lround(v * 100.0f));
    };
    m_ui.SetVolumes(percent(m_settings.masterVolume), percent(m_settings.effectsVolume),
                    percent(m_settings.enginesVolume), percent(m_settings.interfaceVolume));
}

void Game::ApplyEffects()
{
    render::EffectSettings effects = render::EffectsFor(m_renderer.GetQuality());
    for (const auto& [name, on] : m_settings.effectOverrides)
    {
        if (bool* flag = render::EffectSwitch(effects, name))
        {
            *flag = on;
        }
    }
    m_renderer.SetEffects(effects);
    m_ui.SetEffectSwitches(effects.bloom, effects.fxaa, effects.ssao, effects.lights, effects.decals);
}

void Game::SaveSettings()
{
    m_settings.playerName = m_options.playerName;
    m_settings.reticleOnHit = m_options.reticleOnHit;
    m_settings.reticleDistance = m_options.reticleDistance;
    if (!game::SaveClientSettings(m_settingsFile, m_settings))
    {
        TG_WARN("could not save {}", m_settingsFile.generic_string());
    }
}

bool Game::Connect(std::string* error)
{
    m_transport = m_localServer ? m_localServer->MakeClientTransport() : net::MakeClientTransport();
    if (m_options.link.Enabled())
    {
        m_transport->SetLinkSimulation(m_options.link);
        TG_WARN("link simulation: {} ms latency, {} ms jitter, {}% loss", m_options.link.latencyMs,
                m_options.link.jitterMs, m_options.link.lossPercent);
    }
    // Through the account service, the server must prove the key it gave,
    // and the ticket (bound to this connection's key) says who we are. A
    // local no-auth server takes us on our word.
    std::optional<net::PublicKey> expected;
    std::vector<std::uint8_t> ticket;
    m_serverId = 0;
    if (!m_options.noAuth)
    {
        if (!FetchTicket(m_transport->PrepareKey(), error))
        {
            return false;
        }
        expected = m_ticket->key;
        ticket = std::move(m_ticket->ticket);
    }
    const std::uint16_t port = m_options.port    ? m_options.port
                               : browser::ACTIVE ? net::DEFAULT_WEB_PORT
                                                 : net::DEFAULT_PORT;
    const bool byWeb = browser::ACTIVE && expected; // the ticket has the address for browsers
    if (!m_transport->Connect(byWeb ? m_ticket->webUrl : m_options.connectHost, port, expected))
    {
        *error = "cannot connect to " + m_options.connectHost;
        return false;
    }
    TG_INFO("connecting to {}:{}", m_options.connectHost, port);
    m_serverAddress = m_options.port ? std::format("{}:{}", m_options.connectHost, port) : m_options.connectHost;
    DrawLoading(m_localServer ? std::string("Setting up the match...") : "Connecting to " + m_serverAddress + "...",
                -1.0f);

    net::Hello hello;
    hello.protocolVersion = net::PROTOCOL_VERSION;
    hello.playerName = m_options.playerName;
    hello.room = m_options.room;
    hello.ticket = std::move(ticket);
    hello.loadout = game::ToWire(*BuildLoadout(error));
    m_session = std::make_unique<game::ClientSession>(m_defs, hello);

    // Wait for the handshake (keeping the window responsive).
    const double deadline = MonotonicSeconds() + CONNECT_TIMEOUT_SECONDS;
    while (m_session->GetState() == game::ClientSession::State::CONNECTING)
    {
        if (MonotonicSeconds() > deadline)
        {
            *error = "timed out connecting to " + m_options.connectHost;
            return false;
        }
        SDL_PumpEvents();
        browser::WaitForNextFrame();
        if (!PumpNetwork(10, error))
        {
            return false;
        }
    }
    if (m_session->GetState() == game::ClientSession::State::REJECTED)
    {
        *error = "server rejected us: " + m_session->RejectReason();
        return false;
    }
    m_roomChangesSeen = m_session->RoomChanges();
    if (!EnterRoom(error))
    {
        return false;
    }
    if (!m_keyWarning.empty())
    {
        Notify(ui::MessageKind::BAD, "Server key changed: " + m_keyWarning);
    }
    return true;
}

bool Game::EnterRoom(std::string* error)
{
    if (m_session->GetState() == game::ClientSession::State::REJECTED)
    { // a room we moved to whose Welcome doesn't fit
        *error = "can't join the room: " + m_session->RejectReason();
        return false;
    }
    m_ui.SetDefs(m_session->GetDefs());
    MakeShieldArcs(m_session->GetDefs());
    if (!m_session->GetWelcome().weapons.empty())
    {
        TG_INFO("this room changes {} weapon value{}", m_session->GetWelcome().weapons.size(),
                m_session->GetWelcome().weapons.size() == 1 ? "" : "s");
    }
    // Fetch what the manifest lists, then join.
    m_content.reset();
    m_modelKeys.clear();
    if (!FetchContent(error))
    {
        return false;
    }
    m_modelKeys.clear(); // anything drawn while it downloaded
    const net::Welcome& welcome = m_session->GetWelcome();
    std::optional<sim::CompiledMap> map;
    if (m_content)
    {
        map = sim::LoadCompiledMap(m_content->File(0), error);
        if (!map)
        {
            *error = "the server's map: " + *error;
            return false;
        }
    }
    else if (!LoadMap(welcome.mapName, map, error))
    { // a server without a manifest: we need the map ourselves
        return false;
    }
    const auto hash = game::HashGameContent(m_dataDir, m_defs, *map);
    if (!hash || *hash != welcome.contentHash)
    {
        *error = m_content ? "game rules (data/defs) differ from the server's"
                           : "game data differs from the server's (map '" + welcome.mapName + "')";
        return false;
    }
    m_transport->Send(m_session->Start(map->map, !m_options.autopilot), true);
    const double joinDeadline = MonotonicSeconds() + CONNECT_TIMEOUT_SECONDS;
    while (m_session->GetState() == game::ClientSession::State::JOINING)
    {
        if (MonotonicSeconds() > joinDeadline)
        {
            *error = "timed out joining";
            return false;
        }
        DrawLoading("Joining " + map->map.name + "...", -1.0f);
        if (!PumpNetwork(10, error))
        {
            return false;
        }
    }
    if (m_session->GetState() != game::ClientSession::State::PLAYING)
    {
        *error = "server rejected us: " + m_session->RejectReason();
        return false;
    }
    m_clock = FixedTimestep(static_cast<double>(welcome.tickRate));
    TG_INFO("joined as client {}, tank {} ({} teams{})", welcome.clientId, m_session->LocalTankId(), int{welcome.teams},
            welcome.friendlyFire ? ", friendly fire" : "");
    if (m_central && m_central->SignedIn() && m_serverId != 0)
    {
        SendBlockList();
        if (!m_ui.RoomsOpen()) // the room's name, for friends to see
        {
            m_transport->Send(m_session->RoomListRequest(false), true);
        }
        m_presenceAt = -1e9;
    }
    return true;
}

bool Game::PumpNetwork(std::uint32_t waitMs, std::string* error)
{
    if (m_localServer)
    {
        m_localServer->Step();
    }
    m_netEvents.clear();
    m_transport->Poll(m_netEvents, waitMs);
    for (const auto& ev : m_netEvents)
    {
        if (ev.type == net::TransportEvent::Type::CONNECTED)
        {
            CheckServerKey();
            m_transport->Send(m_session->HelloPacket(), true);
        }
        else if (ev.type == net::TransportEvent::Type::DISCONNECTED)
        {
            if (m_session->GetState() == game::ClientSession::State::REJECTED)
            {
                return true; // the caller reports the reason
            }
            *error = ev.reason.empty() ? std::string("server closed the connection") : ev.reason;
            return false;
        }
        else if (!m_content || !m_content->OnPacket(ev.bytes))
        {
            m_session->OnPacket(ev.bytes);
        }
    }
    return true;
}

void Game::CheckServerKey()
{
    const auto& key = m_transport->GetServerIdentity();
    if (!key || m_localServer) // our own makes a new key each time
    {
        return;
    }
    const std::string where =
        std::format("{}:{}", m_options.connectHost, m_options.port ? m_options.port : net::DEFAULT_PORT);
    const std::string hex = net::ToHex(*key);
    m_serverFingerprint = net::Fingerprint(*key);
    std::string& known = m_settings.knownServers[where];
    m_keyWarning.clear();
    if (known.empty())
    {
        TG_INFO("{}: first visit, server key {}", where, m_serverFingerprint);
    }
    else if (known != hex)
    {
        const auto before = net::PublicKeyFromHex(known);
        m_keyWarning = std::format("{} has a different key than last time ({} -> {}). It may have been reinstalled, "
                                   "or this may not be the same server.",
                                   where, before ? net::Fingerprint(*before) : std::string("?"), m_serverFingerprint);
        TG_WARN("{}", m_keyWarning);
    }
    else
    {
        TG_INFO("{}: server key {} (as before)", where, m_serverFingerprint);
    }
    if (known != hex)
    {
        known = hex;
        SaveSettings();
    }
}

bool Game::FetchContent(std::string* error)
{
    const net::Welcome& welcome = m_session->GetWelcome();
    if (welcome.manifest.empty())
    {
        return true;
    }

    if (!m_cache)
    {
        std::filesystem::path dir = m_options.cacheDir;
        if (dir.empty())
        {
            char* pref = SDL_GetPrefPath(GAME_NAME, GAME_NAME);
            dir = pref ? std::filesystem::path(pref) / "cache" : m_dataDir.parent_path() / "cache";
            SDL_free(pref);
        }
        m_cache = std::make_unique<game::ContentCache>(dir);
    }
    // Our own data counts when it is exactly the server's: stock maps and models need no download.
    const auto local = [this](const net::ManifestEntry& e) -> std::optional<std::vector<std::uint8_t>>
    {
        if (e.kind == net::ManifestEntry::Kind::MAP)
        {
            const auto file = m_dataDir / "maps" / (e.name + ".json");
            std::error_code ec;
            if (!std::filesystem::exists(file, ec))
            {
                return std::nullopt;
            }
            auto compiled = sim::CompileMapFile(file);
            return compiled ? std::optional(std::move(compiled->bytes)) : std::nullopt;
        }
        const auto file = sim::ModelFile(m_dataDir / "models", e.name);
        NeedDataFile(file);
        std::ifstream in(file, std::ios::binary);
        if (!in)
        {
            return std::nullopt;
        }
        return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    const auto standsIn = [this](const net::ManifestEntry& e)
    {
        return e.kind == net::ManifestEntry::Kind::MODEL &&
               browser::StandsFor(sim::ModelFile(m_dataDir / "models", e.name), e.size, e.hash);
    };
    std::vector<std::filesystem::path> models; // those the page has, all at once
    for (const net::ManifestEntry& e : welcome.manifest)
    {
        const auto file = sim::ModelFile(m_dataDir / "models", e.name);
        if (e.kind == net::ManifestEntry::Kind::MODEL && browser::ACTIVE && sim::IsValidPrefabName(e.name) &&
            DataFileExists(file))
        {
            models.push_back(file);
        }
    }
    if (std::string why; !FetchDataFiles(models, "Downloading the map...", &why))
    {
        TG_WARN("{}", why); // the server has them too
    }
    m_content = std::make_unique<game::ContentDownload>(welcome.manifest, local, m_cache.get(), standsIn);
    m_modelKeys.clear(); // models by name now come from this manifest
    const auto request = m_content->begin();
    if (!request)
    {
        *error = "bad content from the server: " + m_content->Error();
        return false;
    }
    if (request->empty())
    {
        return true;
    }
    TG_INFO("downloading {} file{} ({} KB) from the server into {}", m_content->FilesToDownload(),
            m_content->FilesToDownload() == 1 ? "" : "s", (m_content->BytesToDownload() + 1023) / 1024,
            m_cache->Dir().string());
    m_transport->Send(*request, true);

    // Give up only when nothing arrives for a while, not on a slow but steady download.
    constexpr double STALL_SECONDS = 15.0;
    double lastProgressAt = MonotonicSeconds();
    std::uint64_t lastBytes = 0;
    while (!m_content->Done())
    {
        if (m_content->Failed())
        {
            *error = "download failed: " + m_content->Error();
            return false;
        }
        if (m_session->GetState() == game::ClientSession::State::REJECTED)
        {
            *error = "server rejected us: " + m_session->RejectReason();
            return false;
        }
        if (m_content->BytesDownloaded() != lastBytes)
        {
            lastBytes = m_content->BytesDownloaded();
            lastProgressAt = MonotonicSeconds();
        }
        else if (MonotonicSeconds() - lastProgressAt > STALL_SECONDS)
        {
            *error = "download stalled";
            return false;
        }
        DrawLoading(std::format("Downloading {}: {} / {} KB", welcome.mapName,
                                (m_content->BytesDownloaded() + 1023) / 1024,
                                (m_content->BytesToDownload() + 1023) / 1024),
                    m_content->Progress());
        if (!PumpNetwork(5, error))
        {
            return false;
        }
    }
    if (!m_content->Warning().empty())
    {
        TG_WARN("content cache: {}", m_content->Warning());
    }
    TG_INFO("download complete");
    return true;
}

void Game::DrawLoading(const std::string& text, float progress)
{
    SDL_PumpEvents();
    ui::HudState hud;
    hud.notice = text;
    m_ui.Update(1.0f / 60.0f, hud);
    if (progress >= 0.0f)
    {
        const glm::vec2 size = glm::vec2(m_renderer.PixelSize());
        const glm::vec2 barMin{size.x * 0.3f, size.y * 0.6f};
        const glm::vec2 barMax{size.x * 0.7f, size.y * 0.6f + 14.0f};
        m_renderer.DrawRect(barMin - 2.0f, barMax + 2.0f, {0.0f, 0.0f, 0.0f, 0.6f});
        m_renderer.DrawRect(barMin, {barMin.x + (barMax.x - barMin.x) * std::clamp(progress, 0.0f, 1.0f), barMax.y},
                            {0.35f, 0.75f, 1.0f, 0.9f});
    }
    m_renderer.Render(glm::mat4(1.0f), glm::vec3(0.0f));
    browser::WaitForNextFrame();
}

const sim::World& Game::GetWorld() const
{
    return m_session ? *m_session->GetWorld() : *m_world;
}

std::uint32_t Game::LocalTankId() const
{
    return m_session ? m_session->LocalTankId() : m_offlineTankId;
}

int Game::TeamCount() const
{
    return GetWorld().Rules().teams;
}

bool Game::IsEnemy(const sim::Tank& me, std::uint32_t otherId, int otherTeam) const
{
    return GetWorld().IsEnemy(me.team, me.id, otherTeam, otherId);
}

bool Game::MatchPlaying() const
{
    return m_session ? m_match.phase == sim::MatchPhase::PLAYING : m_world->Playing();
}

std::string Game::TankName(std::uint32_t id) const
{
    for (const sim::Tank& t : m_viewTanks)
    {
        if (t.id == id && !t.name.empty())
        {
            return t.name;
        }
    }
    if (const sim::Tank* t = GetWorld().FindTank(id); t && !t->name.empty())
    {
        return t->name;
    }
    return std::format("tank {}", id);
}

void Game::Notify(ui::MessageKind kind, const std::string& text)
{
    if (kind == ui::MessageKind::BAD)
    {
        TG_WARN("{}", text);
    }
    else
    {
        TG_INFO("{}", text);
    }
    m_ui.PushMessage(text, kind);
}

const sim::Tank* Game::LocalTank() const
{
    return m_session ? m_session->PredictedTank() : m_world->FindTank(m_offlineTankId);
}

void Game::RequestLoadout(const sim::Loadout& loadout, const std::string& label)
{
    if (std::string why = sim::ValidateLoadout(m_defs, loadout); !why.empty())
    {
        Notify(ui::MessageKind::BAD, label + ": " + why);
        return;
    }
    if (m_session)
    {
        m_transport->Send(m_session->LoadoutRequest(loadout), true);
        TG_INFO("requested loadout: {}", label);
        return;
    }
    switch (m_world->RequestLoadout(m_offlineTankId, loadout))
    {
    case sim::LoadoutChange::APPLIED:
        break; // reported by the LoadoutChanged event
    case sim::LoadoutChange::PENDING:
        Notify(ui::MessageKind::INFO,
               label + " will be fitted when you respawn, or in your spawn zone once you are out of combat");
        break;
    case sim::LoadoutChange::INVALID:
        Notify(ui::MessageKind::BAD, label + " refused");
        break;
    case sim::LoadoutChange::REFUSED:
        Notify(ui::MessageKind::BAD, label + ": not allowed by this room's rules");
        break;
    }
}

void Game::ToggleLoadoutScreen()
{
    if (m_ui.LoadoutOpen())
    {
        m_ui.CloseLoadout();
        return;
    }
    const sim::Tank* me = LocalTank();
    if (!me || !me->chassis)
    {
        return;
    }
    const bool now = me->alive && GetWorld().InSpawnZone(*me);
    m_ui.OpenLoadout(me->loadout, me->waiting ? "Choose your tank, then fire to spawn."
                                  : now       ? "You are in your spawn zone: changes apply as soon as you deploy."
                                              : "Changes apply when you respawn or return to your spawn zone.");
    SetMouseCaptured(false);
}

void Game::SetMouseCaptured(bool captured)
{
    m_mouseCaptured = captured;
    SDL_SetWindowRelativeMouseMode(m_window, captured);
    m_browserMouse = false;
    if (captured)
    {
        browser::AskForMouse();
        m_mouseWantedAt = m_mouseAskedAt = m_time;
    }
}

void Game::OpenGameMenu()
{
    SetMouseCaptured(false);
    const std::string where =
        m_localServer
            ? std::format("{} on {}, against bots", sim::ModeName(GetWorld().Rules().mode), GetWorld().GetMap().name)
        : m_session ? std::format("{} on {}, {}", sim::ModeName(GetWorld().Rules().mode), GetWorld().GetMap().name,
                                  m_serverAddress)
                    : std::format("Offline: {} on {}", Practice() ? "practice" : sim::ModeName(GetWorld().Rules().mode),
                                  GetWorld().GetMap().name);
    m_ui.ShowGameMenu(where, m_session != nullptr && !m_localServer, InLobby());
}

void Game::CheckBrowser()
{
    if (!browser::ACTIVE)
    {
        return;
    }
    if (const bool on = browser::IsFullscreen(); on != m_settings.fullscreen)
    {
        m_settings.fullscreen = on;
        RefreshSettings();
    }
    if (!m_mouseCaptured)
    {
        return;
    }
    if (browser::HasMouse())
    {
        m_browserMouse = true;
    }
    else if (m_browserMouse)
    {
        // The browser keeps the Esc that frees the mouse to itself: this is that key.
        m_mouseLostAt = m_time;
        if (InGame() && !m_ui.OverlayOpen())
        {
            OpenGameMenu();
        }
        else
        {
            SetMouseCaptured(false);
        }
    }
    else if (m_time > m_mouseWantedAt + 2.0f)
    {
        SetMouseCaptured(false); // it said no: the next click asks again
    }
    else if (m_time > m_mouseAskedAt + 0.25f)
    {
        browser::AskForMouse(); // right after letting go of the mouse it says no at first
        m_mouseAskedAt = m_time;
    }
}

void Game::HandleEvent(const SDL_Event& event)
{
    if (event.type == SDL_EVENT_QUIT)
    {
        m_quit = true;
        return;
    }
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE && m_mouseLostAt >= 0.0f &&
        m_time < m_mouseLostAt + 0.3f)
    {
        return; // a browser that passes on the Esc that freed the mouse: the menu is already open
    }
    SDL_Event copy = event;
    const bool wasOpen = m_ui.OverlayOpen();
    // What the player has put on this key or button. A button only counts
    // while the game has the mouse: the first click takes it.
    std::optional<game::ControlAction> control;
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat)
    {
        control = m_settings.controls.ActionFor(static_cast<int>(event.key.scancode));
    }
    else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && m_mouseCaptured)
    {
        control = m_settings.controls.ActionFor(game::MOUSE_INPUT + event.button.button);
    }
    if (control == game::ControlAction::LOADOUT && InGame() && (m_ui.LoadoutOpen() || !m_ui.OverlayOpen()))
    {
        ToggleLoadoutScreen();
    }
    else if (m_ui.HandleEvent(copy))
    {
        // Closed with Esc, Cancel or Deploy: back to driving.
        if (wasOpen && !m_ui.OverlayOpen() && InGame() && !m_options.autopilot)
        {
            SetMouseCaptured(true);
        }
        return;
    }
    if (m_ui.OverlayOpen() || !InGame())
    {
        return;
    }
    switch (event.type)
    {
    case SDL_EVENT_KEY_DOWN:
        if (event.key.key == SDLK_ESCAPE && !event.key.repeat)
        {
            OpenGameMenu();
        }
        else if (control)
        {
            HandleControl(*control);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (!m_mouseCaptured && !m_options.autopilot && !wasOpen)
        {
            SetMouseCaptured(true);
        }
        else if (control)
        {
            HandleControl(*control);
        }
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (m_mouseCaptured)
        {
            SetMouseCaptured(false);
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (m_mouseCaptured)
        {
            const float speed = MOUSE_SENSITIVITY * m_settings.mouseSensitivity;
            const float up = m_settings.invertMouse ? event.motion.yrel : -event.motion.yrel;
            m_aimYaw = WrapAngle(m_aimYaw - event.motion.xrel * speed);
            m_aimPitch = std::clamp(m_aimPitch + up * speed, MIN_PITCH, MAX_PITCH);
            if (const sim::Tank* me = LocalTank(); me && me->alive)
            {
                m_controlsHelp.Aimed(event.motion.xrel * speed);
            }
        }
        break;
    default:
        break;
    }
}

void Game::HandleControl(game::ControlAction action)
{
    using enum game::ControlAction;
    switch (action)
    {
    case CHAT:
        if (m_session)
        {
            m_ui.OpenChat();
        }
        else
        {
            Notify(ui::MessageKind::INFO, "Chat needs a server");
        }
        break;
    case SCORE_LIST:
        m_sideList = !m_sideList;
        break;
    case PERFORMANCE:
        m_perfVisible = !m_perfVisible;
        m_nextGpuTiming = m_time;
        break;
    case FIRE:
        if (const sim::Tank* me = LocalTank(); me && me->waiting)
        {
            m_spawnPressed = true;
        }
        break;
    case HELP:
        if (m_controlsHelp.Toggle())
        {
            ControlsLearned();
        }
        break;
    case RETICLE:
        m_options.reticleOnHit = !m_options.reticleOnHit;
        Notify(ui::MessageKind::INFO, m_options.reticleOnHit
                                          ? "Crosshair: on what the barrel hits"
                                          : std::format("Crosshair: fixed at {:.0f} m", m_options.reticleDistance));
        SaveSettings();
        break;
    case PRESET_SCOUT:
    case PRESET_SUPPORT:
    case PRESET_SNIPER:
    case PRESET_TANK:
    {
        const auto it = m_defs.presets.find(PRESETS[static_cast<int>(action) - static_cast<int>(PRESET_SCOUT)]);
        if (it != m_defs.presets.end())
        {
            RequestLoadout(it->second.loadout, it->second.name);
        }
        break;
    }
    case STARTER_LIGHT:
    case STARTER_MEDIUM:
    case STARTER_HEAVY:
    {
        const char* chassis = STARTERS[static_cast<int>(action) - static_cast<int>(STARTER_LIGHT)];
        RequestLoadout(m_defs.DefaultLoadout(chassis), std::string(chassis) + " starter");
        break;
    }
    case ROOMS:
        if (m_localServer)
        {
            Notify(ui::MessageKind::INFO, "Rooms are on servers: this match is on your own computer");
        }
        else if (m_session)
        {
            OpenRooms();
        }
        break;
    case FRIENDS:
        OpenFriends();
        break;
    case LOBBY:
        if (m_session && !m_localServer)
        {
            m_transport->Send(m_session->LeaveRoom(), true);
        }
        break;
    case FULLSCREEN:
        SetFullscreen(!m_settings.fullscreen);
        SaveSettings();
        break;
    default:
        break; // held keys (SampleInput) and the loadout screen (HandleEvent)
    }
}

sim::TankInput Game::SampleInput()
{
    sim::TankInput input;
    input.aimYaw = m_aimYaw;
    input.aimPitch = m_aimPitch;

    if (m_options.autopilot && MatchPlaying())
    {
        input.forward = 0.6f;
        input.turn = 0.25f;
        m_aimYaw = WrapAngle(m_aimYaw + 0.004f);
        input.fire = true;
        input.fireAlt = std::fmod(m_time, 3.0f) < 0.5f;
        input.active = std::fmod(m_time, 5.0f) < 1.0f;
        return input;
    }
    if (!m_mouseCaptured || m_ui.OverlayOpen() || !MatchPlaying())
    {
        m_spawnPressed = false;
        return input; // also frozen between matches (the server ignores input then)
    }

    using enum game::ControlAction;
    if (const sim::Tank* me = LocalTank(); !me || me->waiting)
    {
        input.fire = m_spawnPressed; // a fresh press (HandleControl), not a button still down from a menu
        m_holdFire = m_spawnPressed;
        return input;
    }
    m_spawnPressed = false;
    m_holdFire = m_holdFire && Held(FIRE);
    input.forward = (Held(FORWARD) ? 1.0f : 0.0f) - (Held(REVERSE) ? 1.0f : 0.0f);
    input.turn = (Held(TURN_LEFT) ? 1.0f : 0.0f) - (Held(TURN_RIGHT) ? 1.0f : 0.0f);
    input.active = Held(ACTIVE);
    input.fire = Held(FIRE) && !m_holdFire;
    input.fireAlt = Held(FIRE_ALT);
    if (input.forward != 0.0f || input.turn != 0.0f)
    {
        m_controlsHelp.Drove();
    }
    if (input.fire)
    {
        m_controlsHelp.Fired();
    }
    return input;
}

void Game::EmitThrust(const glm::vec3& at, const glm::vec3& dir, render::Thrust style, float scale)
{
    const float reach = 4.0f * scale + 0.5f;
    const float ground = std::min(GetWorld().RaycastStatic(at, dir, reach), reach);
    m_explosions.EmitThrust(at, dir, style, m_frameDt,
                            ground >= reach ? std::numeric_limits<float>::infinity() : ground, scale);
    render::Explosions::DrawFlame(m_renderer, {m_puff, m_cube}, at, dir, style, m_time, scale);
}

void Game::ShakeFrom(const glm::vec3& position, float strength, float range)
{
    const float distance = glm::distance(position, m_lastCameraPos);
    m_shake = std::max(m_shake, strength * std::clamp(1.0f - distance / range, 0.0f, 1.0f));
}

glm::vec3 Game::ShakeOffset() const
{
    // A jitter that dies away with the square of the shake, so small ones are slight.
    const float amplitude = 0.35f * m_shake * m_shake;
    const float t = m_time;
    return amplitude * glm::vec3(std::sin(t * 37.0f), 0.7f * std::sin(t * 43.0f + 1.0f), std::sin(t * 31.0f + 2.0f));
}

const sim::Defs& Game::RoomDefs() const
{
    return m_session ? m_session->GetDefs() : m_defs;
}

void Game::MakeShieldArcs(const sim::Defs& defs)
{
    for (const auto& [id, w] : defs.weapons)
    {
        if (w.type == sim::WeaponType::SHIELD)
        {
            const int arc = static_cast<int>(std::lround(w.arc));
            if (!m_shieldArcs.contains(arc))
            {
                m_shieldArcs[arc] = m_renderer.CreateMesh(render::MakeShieldArc(static_cast<float>(arc)));
            }
        }
    }
}

glm::vec3 Game::WeaponColor(std::uint16_t weaponIndex) const
{
    const sim::WeaponDef* w = RoomDefs().WeaponByIndex(weaponIndex);
    return w ? w->color : glm::vec3(1.0f, 0.8f, 0.4f);
}

void Game::ConsumeEvents(const std::vector<sim::SimEvent>& events)
{
    using Type = sim::SimEvent::Type;
    const std::uint32_t me = LocalTankId();
    for (const sim::SimEvent& e : events)
    {
        PlaySound(e);
        const glm::vec3 wc = WeaponColor(e.weapon);
        switch (e.type)
        {
        case Type::SHOT_FIRED:
        {
            m_explosions.EmitBurst(e.position, wc, render::Burst::MUZZLE);
            m_lightPool.Add(e.position, glm::mix(wc, glm::vec3(1.0f, 0.75f, 0.45f), 0.5f) * 30.0f, 7.0f, 0.09f);
            // Spent casings flick out of the breech, a little behind the
            // muzzle, to the gun's right and up.
            const sim::WeaponDef* w = RoomDefs().WeaponByIndex(e.weapon);
            if (w && w->casingSize > 0.0f)
            {
                const sim::Tank* t = e.a != 0 ? GetWorld().FindTank(e.a) : nullptr;
                const float yaw = t ? t->aimYaw : 0.0f;
                const glm::vec3 forward{std::sin(yaw), 0.0f, std::cos(yaw)};
                const glm::vec3 right{-std::cos(yaw), 0.0f, std::sin(yaw)};
                m_explosions.Casing(e.position - forward * 1.2f + right * 0.4f,
                                    right + glm::vec3(0.0f, 0.6f, 0.0f) - forward * 0.2f,
                                    t ? t->velocity : glm::vec3(0.0f), w->casingSize, w->casingColor, w->casingMetal);
            }
            break;
        }
        case Type::PROJECTILE_HIT:
            m_explosions.Impact(e.position, wc);
            m_lightPool.Add(e.position, wc * 14.0f, 4.0f, 0.18f);
            m_decalPool.Add(e.position, 0.8f);
            break;
        case Type::EXPLOSION:
        {
            // A ring along the ground only if there is ground just below.
            const bool onGround =
                GetWorld().RaycastStatic(e.position + glm::vec3(0, 0.3f, 0), glm::vec3(0, -1, 0), 1.5f) < 1.5f;
            m_explosions.Blast(e.position, e.amount, onGround);
            ShakeFrom(e.position, std::clamp(e.amount / 6.0f, 0.25f, 1.0f), 10.0f + e.amount * 4.0f);
            m_lightPool.Add(e.position + glm::vec3(0, 0.5f, 0), glm::vec3(1.0f, 0.55f, 0.22f) * 90.0f,
                            std::max(e.amount * 3.0f, 6.0f), 0.5f);
            m_decalPool.Add(e.position, std::clamp(e.amount * 0.7f, 1.0f, 4.0f));
            break;
        }
        case Type::BEAM:
        {
            // The look follows what the beam does: it hurts (laser), marks
            // (designator) or mends (repair).
            const sim::WeaponDef* w = RoomDefs().WeaponByIndex(e.weapon);
            Effect fx{Effect::Kind::BEAM, e.position, e.end, glm::vec4(wc, 1.0f), 0.5f, 0.0f, 0.25f};
            if (w && w->damage <= 0.0f && w->heal > 0.0f)
            {
                fx.beam = render::BeamStyle::REPAIR;
                fx.size = 1.0f;
                fx.duration = 0.35f;
            }
            else if (w && w->damage <= 0.0f)
            {
                fx.beam = render::BeamStyle::DESIGNATOR;
                fx.size = 0.12f;
                fx.duration = 0.3f;
            }
            m_effects.push_back(fx);
            // A glow at the muzzle and where it lands; a laser that strikes
            // something throws sparks and leaves a scorch.
            const float glow = fx.beam == render::BeamStyle::REPAIR ? 0.8f : fx.size * 2.5f + 0.2f;
            m_effects.push_back({Effect::Kind::GLOW, e.end, {}, glm::vec4(wc, 1.0f), glow, 0.0f, fx.duration});
            m_effects.push_back(
                {Effect::Kind::GLOW, e.position, {}, glm::vec4(wc, 1.0f), glow * 0.6f, 0.0f, fx.duration * 0.6f});
            if (fx.beam == render::BeamStyle::LASER && w && glm::distance(e.position, e.end) < w->range - 0.5f)
            {
                m_explosions.Impact(e.end, wc);
                m_decalPool.Add(e.end, 0.5f);
            }
            break;
        }
        case Type::SHIELD_BLOCKED:
            m_shieldHits[e.a] = m_time; // the tank's shield flashes
            break;
        case Type::HEALED:
            m_explosions.EmitBurst(e.position + glm::vec3(0, 0.5f, 0), {0.3f, 1.0f, 0.5f}, render::Burst::HEAL);
            if (e.a == me && e.b != me)
            {
                Notify(ui::MessageKind::GOOD, std::format("Repaired {:.0f} HP", e.amount));
            }
            break;
        case Type::AREA_EFFECT:
            m_effects.push_back(
                {Effect::Kind::SPHERE, e.position, {}, glm::vec4(wc, 0.3f), e.amount * 2.0f, 0.0f, 0.6f});
            break;
        case Type::TANK_MARKED:
            if (e.a == me)
            {
                Notify(ui::MessageKind::BAD, "You have been marked by a target designator");
            }
            break;
        case Type::PICKUP_COLLECTED:
            m_explosions.EmitBurst(e.position,
                                   e.index == 0 ? glm::vec3(0.3f, 1.0f, 0.4f) : glm::vec3(1.0f, 0.85f, 0.2f),
                                   render::Burst::PICKUP);
            if (e.a == me)
            {
                Notify(ui::MessageKind::GOOD, e.index == 0 ? "Picked up armor" : "Picked up ammo");
            }
            break;
        case Type::DRONE_DEPLOYED:
            m_explosions.EmitBurst(e.position + glm::vec3(0, 0.6f, 0), {0.7f, 0.8f, 1.0f}, render::Burst::DRONE);
            break;
        case Type::DRONE_DESTROYED:
            m_explosions.TargetDestroyed(e.position + glm::vec3(0, 0.6f, 0), {0.45f, 0.47f, 0.5f});
            break;
        case Type::LOADOUT_CHANGED:
            if (e.a == me)
            {
                if (const sim::Tank* t = GetWorld().FindTank(me))
                {
                    Notify(ui::MessageKind::GOOD, "Refitted: " + Describe(*t));
                }
            }
            break;
        case Type::TARGET_DAMAGED:
            if (e.index < m_targetFlash.size())
            {
                m_targetFlash[e.index] = 0.12f;
            }
            if (e.b == me)
            {
                m_hitMarker = 0.15f;
            }
            break;
        case Type::TARGET_DESTROYED:
            m_explosions.TargetDestroyed(e.position, glm::vec3(m_looks.Look("target").color));
            ShakeFrom(e.position, 0.35f, 18.0f);
            break;
        case Type::TANK_DAMAGED:
            if (e.b == me)
            {
                m_hitMarker = 0.15f;
            }
            if (e.a == me)
            {
                m_damageFlash = 0.25f;
            }
            break;
        case Type::TANK_DESTROYED:
            if (e.index != sim::SimEvent::UNSEEN)
            { // out of sight: the kill list only
                // Bits of it in its team's paint (free-for-all: the hull's plain grey).
                const sim::Tank* dead = FindById(m_viewTanks, e.a);
                if (!dead)
                {
                    dead = GetWorld().FindTank(e.a);
                }
                const glm::vec3 paint = dead && TeamCount() > 1 ? TeamColor(dead->team) : glm::vec3(0.42f, 0.44f, 0.4f);
                m_explosions.TankDestroyed(e.position, paint, 6.0f);
                ShakeFrom(e.position, 1.0f, 40.0f);
                m_lightPool.Add(e.position + glm::vec3(0, 1, 0), glm::vec3(1.0f, 0.5f, 0.2f) * 120.0f, 14.0f, 0.6f);
                // The wreck burns on a while.
                m_lightPool.Add(e.position + glm::vec3(0, 1.6f, 0), glm::vec3(1.0f, 0.42f, 0.12f) * 22.0f, 8.0f, 6.0f,
                                true);
                m_decalPool.Add(e.position, 3.2f);
            }
            if (e.b == me && e.a != me)
            {
                Notify(ui::MessageKind::GOOD, "You destroyed " + TankName(e.a));
            }
            else if (e.a == me)
            {
                Notify(ui::MessageKind::BAD,
                       e.b == me || e.b == 0 ? std::string("You were destroyed") : "Destroyed by " + TankName(e.b));
            }
            else if (e.b != 0)
            {
                Notify(ui::MessageKind::INFO, TankName(e.b) + " destroyed " + TankName(e.a));
            }
            break;
        case Type::FLAG_TAKEN:
        case Type::FLAG_DROPPED:
        case Type::FLAG_RETURNED:
        case Type::FLAG_CAPTURED:
        {
            const int flagTeam = static_cast<int>(e.index);
            const sim::Tank* self = LocalTank();
            const bool ours = self && self->team == flagTeam;
            const std::string flag = std::string("the ") + sim::TeamName(flagTeam) + " flag";
            const std::string who = e.a == me ? std::string("You") : TankName(e.a);
            if (e.type == Type::FLAG_TAKEN)
            {
                Notify(ours ? ui::MessageKind::BAD : ui::MessageKind::GOOD, who + " took " + flag);
            }
            else if (e.type == Type::FLAG_DROPPED)
            {
                Notify(ours ? ui::MessageKind::GOOD : ui::MessageKind::INFO, who + " dropped " + flag);
            }
            else if (e.type == Type::FLAG_RETURNED)
            {
                Notify(ours ? ui::MessageKind::GOOD : ui::MessageKind::INFO,
                       e.a == 0 ? "The " + flag.substr(4) + " went home" : who + " returned " + flag);
            }
            else
            {
                Notify(ours ? ui::MessageKind::BAD : ui::MessageKind::GOOD, who + " captured " + flag + "!");
            }
            m_explosions.EmitBurst(e.position, TeamColor(flagTeam), render::Burst::FLAG);
            break;
        }
        case Type::MATCH_ENDED:
        {
            const sim::Tank* self = LocalTank();
            if (GetWorld().Rules().teams <= 1)
            {
                Notify(e.a == me ? ui::MessageKind::GOOD : ui::MessageKind::INFO,
                       e.a == 0    ? std::string("The match is a draw")
                       : e.a == me ? std::string("You win the match!")
                                   : TankName(e.a) + " wins the match");
            }
            else if (e.index == 0)
            {
                Notify(ui::MessageKind::INFO, "The match is a draw");
            }
            else
            {
                Notify(self && self->team == static_cast<int>(e.index) - 1 ? ui::MessageKind::GOOD
                                                                           : ui::MessageKind::BAD,
                       std::string(sim::TeamName(static_cast<int>(e.index) - 1)) + " team wins the match");
            }
            break;
        }
        case Type::MATCH_STARTED:
            Notify(ui::MessageKind::INFO,
                   std::format("Match {} - {}", e.index, sim::ModeName(GetWorld().Rules().mode)));
            break;
        default:
            break;
        }
    }
}

void Game::PlaySound(const sim::SimEvent& e)
{
    if (!m_audio.Active())
    {
        return;
    }
    using Type = sim::SimEvent::Type;
    using audio::Sound;
    const std::uint32_t me = LocalTankId();
    switch (e.type)
    {
    case Type::SHOT_FIRED:
    {
        const auto [sound, pitch] = WeaponSound(RoomDefs().WeaponByIndex(e.weapon));
        // e.a == 0: a drone turret firing (quieter, a little higher).
        m_audio.Play(sound, e.position, e.a == 0 ? 0.6f : 0.9f, e.a == 0 ? pitch * 1.15f : pitch);
        break;
    }
    case Type::PROJECTILE_HIT:
    {
        const sim::WeaponDef* w = RoomDefs().WeaponByIndex(e.weapon);
        if (!w || w->splashRadius <= 0.0f) // splash weapons play an explosion instead
        {
            m_audio.Play(Sound::IMPACT, e.position, 0.6f);
        }
        break;
    }
    case Type::EXPLOSION:
        m_audio.Play(Sound::EXPLOSION, e.position, std::clamp(e.amount / 6.0f, 0.35f, 1.1f),
                     std::clamp(1.4f - e.amount / 12.0f, 0.8f, 1.3f));
        break;
    case Type::TANK_DAMAGED:
        if (e.b == me && e.a != me)
        {
            m_audio.Play2D(Sound::HIT, 0.35f, 1.2f); // hit confirmation
        }
        else
        {
            m_audio.Play(Sound::HIT, e.position, e.a == me ? 0.9f : 0.6f);
        }
        break;
    case Type::TANK_DESTROYED:
        if (e.index != sim::SimEvent::UNSEEN)
        {
            m_audio.Play(Sound::EXPLOSION, e.position, 1.3f, 0.75f);
        }
        break;
    case Type::TARGET_DESTROYED:
    case Type::DRONE_DESTROYED:
        m_audio.Play(Sound::EXPLOSION, e.position, 0.7f, 1.2f);
        break;
    case Type::SHIELD_BLOCKED:
        m_audio.Play(Sound::DEFLECT, e.position, 0.8f);
        break;
    case Type::PICKUP_COLLECTED:
        if (e.a == me)
        {
            m_audio.Play2D(Sound::PICKUP, 0.6f, e.index == 0 ? 1.0f : 1.2f);
        }
        else
        {
            m_audio.Play(Sound::PICKUP, e.position, 0.5f);
        }
        break;
    case Type::DRONE_DEPLOYED:
        m_audio.Play(Sound::DEPLOY, e.position, 0.7f);
        break;
    case Type::LOADOUT_CHANGED:
        if (e.a == me)
        {
            m_audio.Play2D(Sound::DEPLOY, 0.6f, 1.3f);
        }
        break;
    case Type::FLAG_TAKEN:
        m_audio.Play2D(Sound::FLAG_TAKEN, 0.7f);
        break;
    case Type::FLAG_DROPPED:
        m_audio.Play2D(Sound::FLAG_RETURNED, 0.5f, 0.8f);
        break;
    case Type::FLAG_RETURNED:
        m_audio.Play2D(Sound::FLAG_RETURNED, 0.7f);
        break;
    case Type::FLAG_CAPTURED:
    case Type::MATCH_ENDED:
        m_audio.Play2D(Sound::FLAG_CAPTURED, 0.8f);
        break;
    case Type::MATCH_STARTED:
        m_audio.Play2D(Sound::MATCH_START, 0.7f);
        break;
    default:
        break;
    }
}

void Game::StepOffline(double elapsedSeconds)
{
    const int ticks = m_clock.Advance(elapsedSeconds);
    const float step = static_cast<float>(m_clock.StepSeconds());
    for (int i = 0; i < ticks; ++i)
    {
        m_prevTanks = m_world->Tanks();
        m_prevProjectiles = m_world->Projectiles();
        m_world->SetInput(m_offlineTankId, SampleInput());
        m_world->Step(step);
        m_offlineVisibility.Update(*m_world, m_world->Events(), step);
        ConsumeEvents(m_world->Events());
        const sim::Tank* self = m_world->FindTank(m_offlineTankId);
        for (const sim::ScriptMessage& m : m_world->TakeScriptMessages())
        {
            if (m.to == sim::ScriptMessage::To::ALL ||
                (m.to == sim::ScriptMessage::To::TANK && m.tank == m_offlineTankId) ||
                (m.to == sim::ScriptMessage::To::TEAM && self && self->team == m.team))
            {
                Notify(ui::MessageKind::INFO, m.text);
            }
        }
    }
}

game::RadarView Game::CurrentRadar() const
{
    if (m_session)
    {
        return m_session->Radar();
    }
    return game::ToRadarView(game::BuildRadar(*m_world, m_offlineVisibility, m_offlineTankId));
}

void Game::DrawRadar(const game::ClientView& view, const game::RadarView& radar, const sim::Tank& player, float scale)
{
    // Bottom-right, above the key hints. Heading-up: where the turret points is up.
    constexpr float RANGE = 100.0f; // metres from the centre to the edge
    const glm::vec2 screen = glm::vec2(m_renderer.PixelSize());
    const float half = 100.0f * scale;
    const glm::vec2 centre{screen.x - half - 16.0f * scale, screen.y - half - 40.0f * scale};
    const glm::vec2 lo = centre - glm::vec2(half), hi = centre + glm::vec2(half);
    const float ppm = half / RANGE;

    const glm::vec3 forward = sim::ForwardFromYaw(player.aimYaw);
    const glm::vec3 right{-forward.z, 0.0f, forward.x}; // screen-right when looking along forward
    auto toPixel = [&](const glm::vec3& world)
    {
        const glm::vec3 rel = world - player.position;
        return centre + glm::vec2(glm::dot(rel, right), -glm::dot(rel, forward)) * ppm;
    };
    auto toPixelVec = [&](const glm::vec3& w)
    {
        return glm::vec2(glm::dot(w, right), -glm::dot(w, forward)) * ppm;
    };
    // A heading-aligned square of `size` pixels centred on `p`.
    auto marker = [&](glm::vec2 p, float yaw, float size, const glm::vec4& color)
    {
        const glm::vec2 u = glm::normalize(toPixelVec(sim::RotateY({1, 0, 0}, yaw))) * size;
        const glm::vec2 v = glm::normalize(toPixelVec(sim::RotateY({0, 0, 1}, yaw))) * size;
        m_renderer.DrawQuad(p - 0.5f * (u + v), u, v, color);
    };
    auto nose = [&](glm::vec2 p, float yaw, float size, const glm::vec4& color)
    {
        const glm::vec2 dir = glm::normalize(toPixelVec(sim::ForwardFromYaw(yaw)));
        marker(p + dir * size, yaw, size * 0.5f, color);
    };

    // A filled disc of `radius` pixels, as horizontal strips that don't overlap
    // (so a see-through one is even).
    auto disc = [&](glm::vec2 p, float radius, const glm::vec4& color)
    {
        const int strips = std::clamp(static_cast<int>(radius), 3, 40);
        const float h = 2.0f * radius / static_cast<float>(strips);
        for (int i = 0; i < strips; ++i)
        {
            const float y = -radius + (static_cast<float>(i) + 0.5f) * h;
            const float w = std::sqrt(std::max(radius * radius - y * y, 0.0f));
            m_renderer.DrawRect({p.x - w, p.y + y - 0.5f * h}, {p.x + w, p.y + y + 0.5f * h}, color);
        }
    };
    // A pickup: a diamond, with a dark edge so it reads over floors and walls.
    auto diamond = [&](glm::vec2 p, float size, const glm::vec4& color)
    {
        const glm::vec2 u = glm::vec2(0.7071f, 0.7071f) * size, v{-u.y, u.x};
        const float edge = 1.4f;
        m_renderer.DrawQuad(p - 0.5f * edge * (u + v), u * edge, v * edge, {0.0f, 0.0f, 0.0f, 0.7f});
        m_renderer.DrawQuad(p - 0.5f * (u + v), u, v, color);
    };

    m_renderer.DrawRect(lo, hi, {0.05f, 0.07f, 0.09f, 0.88f});
    m_renderer.SetClip(lo, hi);
    // Spawn zones underneath everything: faint discs in their team's colour
    // (white in free-for-all), with a brighter dot where tanks appear.
    const bool teams = TeamCount() > 1;
    for (const sim::SpawnPoint& sp : GetWorld().SpawnPoints())
    {
        const glm::vec3 rgb = teams ? TeamColor(sp.team) : glm::vec3(0.85f);
        const glm::vec2 p = toPixel(sp.position);
        disc(p, std::max(sp.radius * ppm, 4.0f * scale), glm::vec4(rgb, 0.2f));
        disc(p, 2.0f * scale, glm::vec4(rgb, 0.7f));
    }
    for (const sim::Solid& s : GetWorld().Solids())
    {
        const sim::CollisionShape& b = s.shape;
        // Footprints: boxes and ramps as their rectangles (ramps a little
        // dimmer, since you can drive over them), cylinders as octagons;
        // movers tinted, so lifts and doors stand out.
        const bool cylinder = b.kind == sim::ShapeKind::CYLINDER;
        const glm::vec4 color = s.mover >= 0                     ? glm::vec4(0.62f, 0.55f, 0.36f, 0.85f)
                                : b.kind == sim::ShapeKind::RAMP ? glm::vec4(0.42f, 0.45f, 0.48f, 0.8f)
                                                                 : glm::vec4(0.55f, 0.58f, 0.62f, 0.8f);
        const float extent = cylinder ? 0.8284f : 1.0f; // an octagon's square sides
        const float turns[] = {0.0f, glm::quarter_pi<float>()};
        for (int i = 0; i < (cylinder ? 2 : 1); ++i)
        {
            const float turn = turns[i];
            const glm::vec3 ax = sim::RotateY({1, 0, 0}, b.yaw + turn) * (2.0f * b.half.x * extent);
            const glm::vec3 az = sim::RotateY({0, 0, 1}, b.yaw + turn) * (2.0f * b.half.z * extent);
            const glm::vec3 corner = glm::vec3(b.base.x, 0.0f, b.base.z) - 0.5f * (ax + az);
            m_renderer.DrawQuad(toPixel(corner), toPixelVec(ax), toPixelVec(az), color);
        }
    }
    // Pickups on the ground now (the same colours as the fallback cubes:
    // green armor, yellow ammo); a taken one is gone until it comes back.
    for (const sim::Pickup& p : view.pickups)
    {
        diamond(toPixel(p.position), 5.0f * scale,
                p.type == sim::PickupType::ARMOR ? glm::vec4(0.25f, 0.9f, 0.35f, 1.0f)
                                                 : glm::vec4(1.0f, 0.8f, 0.2f, 1.0f));
    }
    for (const sim::Flag& f : view.flags)
    {
        marker(toPixel(f.position), 0.0f, 5.0f * scale, glm::vec4(TeamColor(f.team), 1.0f));
    }

    const bool ffa = !teams;
    for (const game::RadarBlip& b : radar.blips)
    {
        const sim::Tank* t = FindById(view.tanks, b.id);
        const int team = t ? t->team : 0;
        const bool enemy = !(b.flags & sim::CONTACT_TEAMMATE);
        glm::vec3 rgb = ffa ? glm::vec3(1.0f, 0.3f, 0.25f) : TeamColor(team);
        // Only reported (not in your own sight): dimmer.
        const float alpha = (b.flags & (sim::CONTACT_SEEN | sim::CONTACT_TEAMMATE)) ? 1.0f : 0.55f;
        const glm::vec2 p = toPixel(b.position);
        if (b.flags & sim::CONTACT_CARRIER)
        {
            marker(p, b.heading, 13.0f * scale, {1.0f, 0.9f, 0.2f, 0.9f});
        }
        if (enemy && (b.flags & sim::CONTACT_MARKED))
        {
            marker(p, b.heading, 11.0f * scale, {1.0f, 0.55f, 0.1f, 0.9f});
        }
        if (enemy && (b.flags & sim::CONTACT_FIRED) && std::fmod(m_time, 0.4f) < 0.2f)
        {
            rgb = glm::vec3(1.0f);
        }
        marker(p, b.heading, 7.0f * scale, glm::vec4(rgb, alpha));
        nose(p, b.heading, 4.0f * scale, glm::vec4(rgb, alpha));
    }
    // You, in the middle.
    marker(centre, player.hullYaw, 8.0f * scale, {1.0f, 1.0f, 1.0f, 1.0f});
    nose(centre, player.hullYaw, 4.5f * scale, {1.0f, 1.0f, 1.0f, 1.0f});

    if (radar.jammed)
    { // static
        std::uint32_t seed = static_cast<std::uint32_t>(m_time * 30.0f) * 2654435761u;
        for (int i = 0; i < 90; ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            const float x = static_cast<float>((seed >> 8) % 1000) / 1000.0f;
            seed = seed * 1664525u + 1013904223u;
            const float y = static_cast<float>((seed >> 8) % 1000) / 1000.0f;
            const glm::vec2 q = lo + glm::vec2(x, y) * (hi - lo);
            m_renderer.DrawRect(q, q + glm::vec2(6.0f, 2.0f) * scale, {0.8f, 0.8f, 0.8f, 0.5f});
        }
    }
    m_renderer.ClearClip();

    const glm::vec4 frame{0.8f, 0.85f, 0.9f, 0.7f};
    const float w = 1.5f * scale;
    m_renderer.DrawRect(lo, {hi.x, lo.y + w}, frame);
    m_renderer.DrawRect({lo.x, hi.y - w}, hi, frame);
    m_renderer.DrawRect(lo, {lo.x + w, hi.y}, frame);
    m_renderer.DrawRect({hi.x - w, lo.y}, hi, frame);
}

void Game::ResetRoomView()
{
    const sim::Map& map = GetWorld().GetMap();
    const int size = static_cast<int>(std::ceil(std::max(map.size.x, map.size.y) * 2.0f));
    auto ground = m_groundMeshes.find(size);
    if (ground == m_groundMeshes.end())
    {
        ground = m_groundMeshes.emplace(size, m_renderer.CreateMesh(render::MakeGroundPlane(static_cast<float>(size))))
                     .first;
    }
    m_ground = ground->second;
    m_targetFlash.assign(GetWorld().Targets().size(), 0.0f);
    m_match = {};
    m_flags.clear();
    m_viewTanks.clear();
    m_effects.clear();
    m_explosions.Clear();
    m_shieldHits.clear();
    m_trailNozzles.clear();
    m_shake = 0.0f;
    m_lightPool.Clear();
    m_decalPool.Clear();
    m_hitMarker = 0.0f;
    m_damageFlash = 0.0f;
    m_aimInitialized = false;
    m_spawnPressed = m_holdFire = false;
    m_reticleInvDistance = 0.0f;
}

namespace
{

std::string CssHex(const glm::vec3& c)
{
    const auto byte = [](float v)
    {
        return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    return std::format("#{:02x}{:02x}{:02x}", byte(c.r), byte(c.g), byte(c.b));
}

// The first word of a chat command's arguments ("quoted names" kept whole), and the rest.
std::pair<std::string, std::string> SplitName(std::string_view args)
{
    while (!args.empty() && args.front() == ' ')
    {
        args.remove_prefix(1);
    }
    std::string name;
    if (!args.empty() && args.front() == '"')
    {
        const auto close = args.find('"', 1);
        name = std::string(args.substr(1, close == std::string_view::npos ? std::string_view::npos : close - 1));
        args = close == std::string_view::npos ? std::string_view{} : args.substr(close + 1);
    }
    else
    {
        const auto space = args.find(' ');
        name = std::string(args.substr(0, space));
        args = space == std::string_view::npos ? std::string_view{} : args.substr(space + 1);
    }
    while (!args.empty() && args.front() == ' ')
    {
        args.remove_prefix(1);
    }
    return {name, std::string(args)};
}

} // namespace

bool Game::Blocked(const std::string& name) const
{
    return std::any_of(m_settings.blockedNames.begin(), m_settings.blockedNames.end(),
                       [&](const std::string& b)
                       {
                           return game::SameName(b, name);
                       });
}

void Game::ChatNote(const std::string& text)
{
    m_ui.PushChat("", "", text, "#93a0aa");
}

void Game::ShowChat(const net::ChatMessage& line)
{
    const bool mine = m_session && line.fromClient == m_session->GetWelcome().clientId && line.fromClient != 0;
    if (line.channel != net::ChatChannel::SYSTEM && !mine)
    {
        if (Blocked(line.from) || AccountBlocked(line.from))
        {
            return;
        }
        if (line.filtered && m_settings.hideFiltered)
        {
            return;
        }
    }
    const bool teams = InGame() && GetWorld().Rules().teams > 1;
    const std::string whoColor = teams && line.team != 255
                                     ? CssHex(glm::mix(TeamColor(line.team), glm::vec3(1.0f), 0.25f))
                                     : std::string("#ffffff");
    switch (line.channel)
    {
    case net::ChatChannel::ROOM:
        m_ui.PushChat(line.from + ":", whoColor, line.text, "#e8eef2");
        break;
    case net::ChatChannel::TEAM:
        m_ui.PushChat("[Team] " + line.from + ":", whoColor, line.text, "#cfe6ff");
        break;
    case net::ChatChannel::DIRECT:
        if (mine)
        {
            m_ui.PushChat("To " + line.to + ":", "#d9a6ff", line.text, "#efdcff");
            m_lastDirect = line.to;
        }
        else
        {
            m_ui.PushChat("From " + line.from + ":", "#d9a6ff", line.text, "#efdcff");
            m_lastDirect = line.from;
        }
        break;
    case net::ChatChannel::SYSTEM:
        if (line.from.empty())
        {
            m_ui.PushChat("", "", line.text, "#ffd98a");
        }
        else
        {
            m_ui.PushChat("[" + line.from + "]", "#ffcf5a", line.text, "#ffe7a8");
        }
        break;
    }
}

void Game::SubmitChat(const std::string& typed)
{
    const std::string text = game::CleanText(typed, net::MAX_CHAT_LENGTH, net::MAX_CHAT_BYTES);
    if (text.empty() || !m_session)
    {
        return;
    }
    const auto send = [&](net::ChatChannel channel, const std::string& body, const std::string& to = {})
    {
        if (body.empty())
        {
            return ChatNote("Nothing to send");
        }
        m_transport->Send(m_session->ChatSend(channel, body, to), true);
    };
    if (text.front() != '/')
    {
        return send(net::ChatChannel::ROOM, text);
    }
    const auto space = text.find(' ');
    std::string verb = text.substr(1, space == std::string::npos ? std::string::npos : space - 1);
    std::transform(verb.begin(), verb.end(), verb.begin(),
                   [](unsigned char c)
                   {
                       return static_cast<char>(std::tolower(c));
                   });
    const std::string args = space == std::string::npos ? std::string() : text.substr(space + 1);

    if (verb == "t" || verb == "team")
    {
        return send(net::ChatChannel::TEAM, args);
    }
    if (verb == "r" || verb == "reply")
    {
        if (m_lastDirect.empty())
        {
            return ChatNote("No one to reply to yet");
        }
        return send(net::ChatChannel::DIRECT, args, m_lastDirect);
    }
    if (verb == "msg" || verb == "m" || verb == "w" || verb == "tell")
    {
        const auto [name, body] = SplitName(args);
        if (name.empty())
        {
            return ChatNote("/msg NAME text (names with spaces in quotes)");
        }
        return send(net::ChatChannel::DIRECT, body, name);
    }
    if (verb == "friend")
    {
        const std::string name = SplitName(args).first;
        if (name.empty())
        {
            return ChatNote("/friend NAME (/friends opens your friends)");
        }
        if (!m_central || !m_central->SignedIn())
        {
            return ChatNote("Sign in to have friends");
        }
        m_central->RequestFriend(name);
        return;
    }
    if (verb == "friends")
    {
        OpenFriends();
        return;
    }
    if (verb == "report")
    {
        const auto [name, rest] = SplitName(args);
        const auto space2 = rest.find(' ');
        std::string category = rest.substr(0, space2);
        std::transform(category.begin(), category.end(), category.begin(),
                       [](unsigned char c)
                       {
                           return static_cast<char>(std::tolower(c));
                       });
        const auto parsed = net::ParseReportCategory(category);
        if (name.empty() || !parsed)
        {
            return ChatNote("/report NAME cheating|chat|name|griefing|other [what happened] (names with spaces in "
                            "quotes)");
        }
        net::ReportPlayer report;
        report.name = name;
        report.category = *parsed;
        report.details = space2 == std::string::npos ? std::string() : rest.substr(space2 + 1);
        m_transport->Send(net::Encode(report), true);
        return;
    }
    if (verb == "block" || verb == "unblock")
    {
        const std::string name = SplitName(args).first;
        if (name.empty())
        {
            return ChatNote("/" + verb + " NAME");
        }
        // Signed in on a server with accounts: the block is the account's,
        // everywhere (the server enforces it too).
        if (m_central && m_central->SignedIn() && m_serverId != 0)
        {
            if (verb == "block")
            {
                m_central->Block(name);
                return ChatNote("Blocking " + name + " on your account...");
            }
            const auto it = std::find_if(m_friends.blocked.begin(), m_friends.blocked.end(),
                                         [&](const online::Person& p)
                                         {
                                             return game::SameName(p.name, name);
                                         });
            if (it == m_friends.blocked.end())
            {
                return ChatNote(name + " isn't blocked on your account (/friends lists your blocks)");
            }
            m_central->Unblock(it->id);
            return ChatNote("Unblocking " + name + "...");
        }
        auto& list = m_settings.blockedNames;
        if (verb == "block")
        {
            if (!Blocked(name))
            {
                list.push_back(name);
            }
            ChatNote("Blocked " + name + ": their chat and messages are hidden (/unblock " + name + " to undo)");
        }
        else
        {
            const auto before = list.size();
            std::erase_if(list,
                          [&](const std::string& b)
                          {
                              return game::SameName(b, name);
                          });
            ChatNote(list.size() < before ? "Unblocked " + name : name + " wasn't blocked");
        }
        SaveSettings();
        return;
    }
    if (verb == "blocks" || verb == "blocked")
    {
        if (m_settings.blockedNames.empty())
        {
            return ChatNote("You haven't blocked anyone");
        }
        std::string names;
        for (const std::string& n : m_settings.blockedNames)
        {
            names += (names.empty() ? "" : ", ") + n;
        }
        return ChatNote("Blocked: " + names);
    }
    if (verb == "filter")
    {
        m_settings.hideFiltered = !m_settings.hideFiltered;
        SaveSettings();
        return ChatNote(m_settings.hideFiltered ? "Lines with filtered words are now hidden"
                                                : "Filtered words now show as ***");
    }
    if (verb == "help" || verb == "?")
    {
        ChatNote("Enter: chat to the room. /t team, /msg NAME private message, /r reply,");
        ChatNote("/block NAME, /unblock NAME, /blocks, /filter (hide or show filtered lines),");
        ChatNote("/friend NAME asks someone to be friends; /friends opens your friends");
        ChatNote("/report NAME cheating|chat|name|griefing|other [what happened] tells the moderators");
        return;
    }
    ChatNote("Unknown command /" + verb + " (/help lists them)");
}

bool Game::InLobby() const
{
    return InGame() && GetWorld().Rules().mode == sim::GameMode::LOBBY;
}

void Game::OpenRooms()
{
    if (!m_session)
    {
        return;
    }
    m_transport->Send(m_session->RoomListRequest(true), true); // and again whenever it changes, while open
    RefreshRoomBrowser();
    m_ui.ShowRooms();
    SetMouseCaptured(false);
}

void Game::RefreshRoomBrowser()
{
    ui::RoomBrowserState state;
    state.server = m_serverFingerprint.empty() ? m_serverAddress : m_serverAddress + "   key " + m_serverFingerprint;
    state.inLobby = InLobby();
    state.suggestedName = (m_options.playerName + "'s room").substr(0, net::MAX_ROOM_NAME_LENGTH);
    if (const auto& list = m_session ? m_session->GetRoomList() : std::nullopt)
    {
        for (const net::RoomInfo& r : list->rooms)
        {
            const auto mode = static_cast<sim::GameMode>(std::min<int>(r.mode, sim::GAME_MODE_COUNT - 1));
            ui::RoomRow row;
            row.id = r.id;
            row.name = r.name;
            row.mine = r.id == list->yourRoom;
            row.permanent = r.permanent;
            row.full = r.players + r.bots >= r.maxPlayers;
            row.detail = std::format("{} on {}", sim::ModeName(mode), r.mapName);
            if (r.scores.size() > 1)
            {
                std::string scores;
                for (std::size_t t = 0; t < r.scores.size(); ++t)
                {
                    scores += std::format("{}{} {}", t ? ", " : "", sim::TeamName(static_cast<int>(t)), r.scores[t]);
                }
                row.detail += " - " + scores;
            }
            else if (r.scores.size() == 1 && r.scores[0] > 0)
            {
                row.detail += std::format(" - leader on {}", r.scores[0]);
            }
            if (r.intermission)
            {
                row.detail += " - between matches";
            }
            else if (r.timeLimit > 0.0f)
            {
                const int left = static_cast<int>(std::max(0.0f, r.timeLimit - r.elapsed));
                row.detail += std::format(" - {}:{:02} left", left / 60, left % 60);
            }
            row.players = std::format("{} player{}", r.players, r.players == 1 ? "" : "s");
            if (r.bots > 0)
            {
                row.players += std::format(" + {} bot{}", r.bots, r.bots == 1 ? "" : "s");
            }
            state.rooms.push_back(std::move(row));
        }
        const net::PlayerRoomOffer& offer = list->offer;
        state.canCreate = offer.enabled && !offer.maps.empty() && !offer.modes.empty();
        state.maps = offer.maps;
        for (const std::uint8_t mode : offer.modes)
        {
            if (mode < sim::GAME_MODE_COUNT)
            {
                state.modes.push_back({mode, sim::ModeName(static_cast<sim::GameMode>(mode))});
            }
        }
        state.scripts = offer.scripts;
        state.maxBots = offer.maxBots;
    }
    m_ui.SetRooms(state);
}

void Game::SendCreateRoom(const ui::CreateRoomForm& form)
{
    // Numbers as typed: blank means the usual. The server checks the rest.
    const auto number = [](const std::string& text, int& out)
    {
        std::string t = text;
        std::erase_if(t,
                      [](char c)
                      {
                          return c == ' ';
                      });
        if (t.empty())
        {
            return true;
        }
        const auto [ptr, ec] = std::from_chars(t.data(), t.data() + t.size(), out);
        return ec == std::errc{} && ptr == t.data() + t.size() && out >= 0;
    };
    int bots = 0, score = -1, minutes = -1;
    if (!number(form.bots, bots) || bots > 255)
    {
        return m_ui.SetRoomProblem("Bots: a whole number");
    }
    if (!number(form.scoreLimit, score))
    {
        return m_ui.SetRoomProblem("Score limit: a whole number, or blank");
    }
    if (!number(form.minutes, minutes))
    {
        return m_ui.SetRoomProblem("Minutes: a whole number, or blank");
    }
    net::CreateRoom room;
    room.name = form.name;
    room.map = form.map;
    room.mode = static_cast<std::uint8_t>(form.mode);
    room.friendlyFire = form.friendlyFire;
    room.bots = static_cast<std::uint8_t>(bots);
    room.botSkill = static_cast<std::uint8_t>(std::clamp(form.botSkill, 0, 2));
    room.scoreLimit = score;
    room.timeLimit = minutes >= 0 ? static_cast<float>(minutes) * 60.0f : -1.0f;
    room.scripts = form.scripts;
    m_ui.SetRoomProblem("Opening " + room.name + "...");
    m_transport->Send(m_session->CreateRoom(room), true);
}

// By value: the server list can be fetched again while joining.
void Game::JoinListed(online::ListedServer server, const std::string& name)
{
    if (!name.empty())
    {
        m_options.playerName = name.substr(0, net::MAX_PLAYER_NAME_LENGTH);
    }
    m_options.connectHost = server.address;
    m_options.port = server.port;
    m_options.room.clear();
    m_options.noAuth = false;
    m_options.serverId = server.id;
    m_ui.HideMainMenu();
    std::string error;
    if (!StartOnline(&error))
    {
        TG_WARN("{}", error);
        OpenMainMenu(error, true);
        return;
    }
    m_serverAddress = server.name;
}

void Game::HandleUiActions()
{
    for (const ui::UiAction& a : m_ui.TakeActions())
    {
        m_audio.Play2D(audio::Sound::UI_CLICK);
        switch (a.kind)
        {
        case ui::UiAction::Kind::CONNECT:
        {
            std::string address = a.address;
            std::erase_if(address,
                          [](char c)
                          {
                              return c == ' ';
                          });
            std::string host = address;
            std::uint16_t port = 0;
            if (const auto colon = address.rfind(':'); colon != std::string::npos)
            {
                host = address.substr(0, colon);
                const auto [ptr, ec] =
                    std::from_chars(address.data() + colon + 1, address.data() + address.size(), port);
                if (ec != std::errc{} || ptr != address.data() + address.size() || host.empty())
                {
                    m_ui.SetMainMenuStatus("A server is host or host:port", true, false);
                    break;
                }
            }
            if (!a.name.empty())
            {
                m_options.playerName = a.name.substr(0, net::MAX_PLAYER_NAME_LENGTH);
            }
            m_options.connectHost = host;
            m_options.port = port;
            m_options.room.clear();
            m_options.noAuth = a.noAuth;
            m_options.serverId = 0;
            m_ui.HideMainMenu();
            std::string error;
            if (!StartOnline(&error))
            {
                TG_WARN("{}", error);
                OpenMainMenu(error, true);
                break;
            }
            m_serverAddress = address;
            game::RememberServer(m_settings, address);
            SaveSettings();
            break;
        }
        case ui::UiAction::Kind::JOIN_LISTED:
        {
            if (a.serverIndex >= m_servers.size())
            {
                break;
            }
            JoinListed(m_servers[a.serverIndex], a.name);
            break;
        }
        case ui::UiAction::Kind::QUICKPLAY:
            if (const online::ListedServer* server = online::QuickplayServer(m_servers))
            {
                JoinListed(*server, a.name);
            }
            break;
        case ui::UiAction::Kind::REFRESH_SERVERS:
            m_serversAt = -1e9; // asked again at the next frame
            break;
        case ui::UiAction::Kind::SIGN_IN:
            if (m_central && m_providerIds.contains(a.provider))
            {
                m_account.note = browser::ACTIVE ? "Opening the sign-in window..." : "Opening your web browser...";
                m_account.noteBad = false;
                m_account.waiting = true;
                m_ui.SetAccount(m_account);
                m_central->SignIn(m_providerIds.at(a.provider));
            }
            break;
        case ui::UiAction::Kind::SIGN_OUT:
            if (m_central)
            {
                m_central->SignOut();
            }
            break;
        case ui::UiAction::Kind::CANCEL_SIGN_IN:
            if (m_central)
            {
                m_central->CancelSignIn();
            }
            break;
        case ui::UiAction::Kind::PLAY_BOTS:
        {
            if (!a.name.empty())
            {
                m_options.playerName = a.name.substr(0, net::MAX_PLAYER_NAME_LENGTH);
            }
            m_options.map = a.map;
            m_options.mode = a.mode;
            m_options.bots = a.count;
            m_options.botSkill = a.text;
            m_settings.botMap = a.map;
            m_settings.botMode = a.mode;
            m_settings.botSkill = a.text;
            m_settings.botCount = a.count;
            SaveSettings();
            m_ui.HideMainMenu();
            std::string error;
            if (!StartBots(&error))
            {
                TG_WARN("{}", error);
                OpenMainMenu(error, true);
            }
            break;
        }
        case ui::UiAction::Kind::PLAY_OFFLINE:
        {
            if (!a.name.empty())
            {
                m_options.playerName = a.name.substr(0, net::MAX_PLAYER_NAME_LENGTH);
            }
            m_options.map = a.map.empty() ? std::string("proving_ground") : a.map;
            m_options.mode = a.mode;
            m_ui.HideMainMenu();
            std::string error;
            if (!StartOffline(&error))
            {
                TG_WARN("{}", error);
                OpenMainMenu(error, true);
                break;
            }
            m_settings.offlineMap = m_options.map;
            m_settings.offlineMode = m_options.mode;
            SaveSettings();
            break;
        }
        case ui::UiAction::Kind::QUIT:
            m_quit = true;
            break;
        case ui::UiAction::Kind::RESUME:
        case ui::UiAction::Kind::ROOMS_CLOSED:
            if (a.kind == ui::UiAction::Kind::ROOMS_CLOSED && m_session)
            {
                m_transport->Send(m_session->RoomListRequest(false), true); // stop the updates
            }
            if (!m_ui.OverlayOpen() && InGame() && !m_options.autopilot)
            {
                SetMouseCaptured(true);
            }
            break;
        case ui::UiAction::Kind::OPEN_ROOMS:
            OpenRooms();
            break;
        case ui::UiAction::Kind::OPEN_FRIENDS:
        case ui::UiAction::Kind::FRIENDS_CLOSED:
        case ui::UiAction::Kind::FRIEND_ADD:
        case ui::UiAction::Kind::FRIEND_ACCEPT:
        case ui::UiAction::Kind::FRIEND_DECLINE:
        case ui::UiAction::Kind::FRIEND_SELECT:
        case ui::UiAction::Kind::FRIEND_REMOVE:
        case ui::UiAction::Kind::FRIEND_BLOCK:
        case ui::UiAction::Kind::FRIEND_UNBLOCK:
        case ui::UiAction::Kind::FRIEND_SEND:
        case ui::UiAction::Kind::FRIEND_APPEAR_OFFLINE:
            HandleFriendAction(a);
            break;
        case ui::UiAction::Kind::OPEN_STATS:
        case ui::UiAction::Kind::STATS_CLOSED:
        case ui::UiAction::Kind::STATS_SEASON:
            HandleStatsAction(a);
            break;
        case ui::UiAction::Kind::OPEN_LOADOUT:
            ToggleLoadoutScreen();
            break;
        case ui::UiAction::Kind::OPEN_SETTINGS:
        case ui::UiAction::Kind::SETTINGS_CLOSED:
        case ui::UiAction::Kind::ADJUST_SETTING:
        case ui::UiAction::Kind::BIND_KEY:
        case ui::UiAction::Kind::RESET_CONTROLS:
        case ui::UiAction::Kind::OPEN_LOGS:
            HandleSettingsAction(a);
            break;
        case ui::UiAction::Kind::CYCLE_GRAPHICS:
        {
            const render::Quality next = m_renderer.GetQuality() == render::Quality::LOW      ? render::Quality::MEDIUM
                                         : m_renderer.GetQuality() == render::Quality::MEDIUM ? render::Quality::HIGH
                                                                                              : render::Quality::LOW;
            m_settings.effectOverrides.clear(); // a preset sets every switch
            ApplyGraphicsQuality(next);
            m_settings.graphicsQuality = render::QualityName(next);
            SaveSettings();
            break;
        }
        case ui::UiAction::Kind::ADJUST_VOLUME:
        {
            float* volume = a.text == "master"      ? &m_settings.masterVolume
                            : a.text == "effects"   ? &m_settings.effectsVolume
                            : a.text == "engines"   ? &m_settings.enginesVolume
                            : a.text == "interface" ? &m_settings.interfaceVolume
                                                    : nullptr;
            if (volume)
            {
                *volume = std::clamp(std::round(*volume * 10.0f + (a.flag ? 1.0f : -1.0f)) / 10.0f, 0.0f, 1.0f);
                ApplyVolumes();
                SaveSettings();
            }
            break;
        }
        case ui::UiAction::Kind::TOGGLE_EFFECT:
        {
            render::EffectSettings effects = m_renderer.Effects();
            if (bool* flag = render::EffectSwitch(effects, a.text))
            {
                const bool on = !*flag;
                // An override only where it differs from the preset.
                render::EffectSettings preset = render::EffectsFor(m_renderer.GetQuality());
                if (*render::EffectSwitch(preset, a.text) == on)
                {
                    m_settings.effectOverrides.erase(a.text);
                }
                else
                {
                    m_settings.effectOverrides[a.text] = on;
                }
                ApplyEffects();
                SaveSettings();
            }
            break;
        }
        case ui::UiAction::Kind::LEAVE_ROOM:
            if (m_session)
            {
                m_transport->Send(m_session->LeaveRoom(), true);
            }
            break;
        case ui::UiAction::Kind::MAIN_MENU:
            OpenMainMenu("", false);
            break;
        case ui::UiAction::Kind::JOIN_ROOM:
            if (m_session)
            {
                m_ui.SetRoomProblem("");
                m_transport->Send(m_session->JoinRoom(a.roomId), true);
            }
            break;
        case ui::UiAction::Kind::CREATE_ROOM:
            if (m_session)
            {
                SendCreateRoom(a.form);
            }
            break;
        }
    }
}

bool Game::StepOnline(double elapsedSeconds)
{
    m_netEvents.clear();
    m_transport->Poll(m_netEvents);
    for (const auto& ev : m_netEvents)
    {
        if (ev.type == net::TransportEvent::Type::DISCONNECTED)
        {
            TG_ERROR("lost connection to the server{}", ev.reason.empty() ? "" : ": " + ev.reason);
            m_dropReason = "Lost the connection to " + m_serverAddress;
            if (!ev.reason.empty())
            {
                m_dropReason += " (" + ev.reason + ")";
            }
            return false;
        }
        if (ev.type == net::TransportEvent::Type::PACKET)
        {
            m_session->OnPacket(ev.bytes);
        }
    }
    for (const std::string& text : m_session->TakeHudMessages())
    {
        Notify(ui::MessageKind::INFO, text);
    }
    for (const net::ChatMessage& line : m_session->TakeChat())
    {
        ShowChat(line);
    }
    if (const auto typed = m_ui.TakeChatLine())
    {
        SubmitChat(*typed);
    }
    if (m_session->RoomChanges() != m_roomChangesSeen)
    {
        // A new room's Welcome: load it as we loaded the first one.
        m_roomChangesSeen = m_session->RoomChanges();
        const bool browsing = m_ui.RoomsOpen();
        m_ui.HideRooms();
        m_ui.HideGameMenu();
        m_ui.CloseLoadout();
        std::string error;
        if (!EnterRoom(&error))
        {
            TG_ERROR("{}", error);
            m_dropReason = error;
            return false;
        }
        ResetRoomView();
        TG_INFO("{} on '{}'", sim::ModeName(GetWorld().Rules().mode), GetWorld().GetMap().name);
        Notify(ui::MessageKind::GOOD,
               std::format("{} on {}", sim::ModeName(GetWorld().Rules().mode), GetWorld().GetMap().name));
        if (browsing)
        {
            m_transport->Send(m_session->RoomListRequest(false), true);
        }
        if (!m_options.autopilot)
        {
            SetMouseCaptured(true);
        }
        return true;
    }
    if (const auto result = m_session->TakeRoomResult())
    {
        if (result->status == net::RoomResult::Status::REFUSED)
        {
            if (m_ui.RoomsOpen())
            {
                m_ui.SetRoomProblem(result->reason);
            }
            else
            {
                Notify(ui::MessageKind::BAD, "Can't change rooms: " + result->reason);
            }
        }
    }
    if (m_session->RoomListsReceived() != m_roomListsSeen && m_session->GetRoomList())
    {
        m_roomListsSeen = m_session->RoomListsReceived();
        if (m_ui.RoomsOpen())
        {
            RefreshRoomBrowser();
        }
    }
    if (const auto result = m_session->TakeLoadoutResult())
    {
        switch (result->status)
        {
        case net::LoadoutResult::Status::APPLIED:
            break; // reported by the LoadoutChanged event
        case net::LoadoutResult::Status::PENDING_RESPAWN:
            Notify(
                ui::MessageKind::INFO,
                "Your new loadout will be fitted when you respawn, or in your spawn zone once you are out of combat");
            break;
        case net::LoadoutResult::Status::REFUSED:
            Notify(ui::MessageKind::BAD, "Loadout refused: " + result->reason);
            break;
        }
    }

    const int ticks = m_clock.Advance(elapsedSeconds);
    for (int i = 0; i < ticks; ++i)
    {
        m_transport->Send(m_session->Tick(SampleInput()), false);
    }
    m_session->AdvanceTime(elapsedSeconds);
    ConsumeEvents(m_session->TakeEvents());
    return true;
}

game::ClientView Game::OfflineView(float alpha) const
{
    game::ClientView view;
    for (const sim::Tank& tank : m_world->Tanks())
    {
        sim::Tank t = tank;
        if (const sim::Tank* prev = FindById(m_prevTanks, tank.id))
        {
            t.position = glm::mix(prev->position, tank.position, alpha);
            t.hullYaw = LerpAngle(prev->hullYaw, tank.hullYaw, alpha);
            t.aimYaw = LerpAngle(prev->aimYaw, tank.aimYaw, alpha);
            t.aimPitch = glm::mix(prev->aimPitch, tank.aimPitch, alpha);
        }
        view.tanks.push_back(t);
    }
    for (const sim::Projectile& p : m_world->Projectiles())
    {
        sim::Projectile q = p;
        if (const sim::Projectile* prev = FindById(m_prevProjectiles, p.id))
        {
            q.position = glm::mix(prev->position, p.position, alpha);
        }
        view.projectiles.push_back(q);
    }
    view.drones = m_world->Drones();
    view.pickups = m_world->Pickups();
    view.match = m_world->Match();
    view.flags = m_world->Flags();
    for (sim::Flag& f : view.flags) // ride on the interpolated carrier
    {
        if (f.state == sim::Flag::State::CARRIED)
        {
            if (const sim::Tank* carrier = FindById(view.tanks, f.carrier))
            {
                f.position = carrier->position;
            }
        }
    }
    return view;
}

bool Game::Frame(double elapsedSeconds)
{
    const float dt = static_cast<float>(elapsedSeconds);
    m_frameDt = dt;
    m_time += dt;
    CheckBrowser();
    // The last frame's figures, then this frame's timings. A GPU-timing
    // frame is slow on purpose: its length isn't counted.
    if (m_renderer.TakeGpuTimes(m_gpuTimes))
    {
        for (const auto& [name, ms] : m_gpuTimes)
        {
            m_profile.Add(name, ms);
        }
    }
    else
    {
        m_profile.Add("frame", elapsedSeconds * 1000.0);
    }
    m_profile.EndFrame(elapsedSeconds);
    if (m_perfVisible && m_time >= m_nextGpuTiming)
    {
        m_renderer.RequestGpuTiming(); // the GPU's share, once a second (that frame runs slower)
        m_nextGpuTiming = m_time + 1.0f;
    }
    {
        const ProfileScope scope(&m_profile, "game: menus and accounts");
        HandleUiActions();
        PollCentral();
    }
    if (m_localServer && m_localServer->Stepped())
    {
        const ProfileScope scope(&m_profile, "game: the match's server");
        m_localServer->Step();
    }
    if (m_session)
    {
        const ProfileScope scope(&m_profile, "game: network");
        if (!StepOnline(elapsedSeconds))
        {
            OpenMainMenu(m_dropReason, true); // the server went away: back to the menu, saying why
        }
    }
    if (!InGame())
    {
        // The main menu: the UI over an empty scene.
        m_ui.Update(dt, {});
        return m_renderer.Render(glm::mat4(1.0f), glm::vec3(0.0f));
    }
    if (!m_session)
    {
        const ProfileScope scope(&m_profile, "game: simulation");
        StepOffline(elapsedSeconds);
    }

    m_hitMarker = std::max(0.0f, m_hitMarker - dt);
    m_damageFlash = std::max(0.0f, m_damageFlash - dt);
    for (float& f : m_targetFlash)
    {
        f = std::max(0.0f, f - dt);
    }
    for (Effect& fx : m_effects)
    {
        fx.age += dt;
    }
    std::erase_if(m_effects,
                  [](const Effect& fx)
                  {
                      return fx.age >= fx.duration;
                  });
    m_explosions.Update(dt,
                        [this](const glm::vec3& origin, const glm::vec3& dir, float maxDistance)
                        {
                            return GetWorld().RaycastStatic(origin, dir, maxDistance);
                        });
    m_shake = std::max(0.0f, m_shake - dt * 2.2f);
    m_lightPool.Update(dt);
    m_decalPool.Update(dt);

    const float alpha = static_cast<float>(m_clock.Alpha());
    // Movers are drawn between the last two ticks, like the tank they carry.
    m_moverTick = m_session ? m_session->MoverTick(alpha)
                            : std::max(0.0, static_cast<double>(m_world->TickCount()) - 1.0 + alpha);
    {
        const ProfileScope scope(&m_profile, "game: scene");
        Draw(m_session ? m_session->View(alpha) : OfflineView(alpha));
    }
    if (m_options.openLoadoutScreen && LocalTank() && LocalTank()->chassis)
    {
        m_options.openLoadoutScreen = false;
        ToggleLoadoutScreen();
    }
    if (auto choice = m_ui.TakeLoadoutChoice())
    {
        RequestLoadout(*choice, "Custom loadout");
    }
    if (m_controlsHelp.Update(dt))
    {
        ControlsLearned();
    }
    FillControlsHelp();
    FillPerfOverlay();
    {
        const ProfileScope scope(&m_profile, "ui: layout");
        m_ui.Update(dt, m_hud);
    }
    return m_renderer.Render(m_lastViewProj, m_lastCameraPos);
}

void Game::FillPerfOverlay()
{
    ui::HudPerf& perf = m_hud.perf;
    perf = {};
    perf.visible = m_perfVisible;
    if (!m_perfVisible)
    {
        return;
    }
    const FrameProfile::Stat* frame = m_profile.Find("frame");
    perf.summary = std::format("{:.0f} fps, {:.2f} ms a frame (worst {:.1f}; budget {:.1f})", m_profile.Fps(),
                               frame ? frame->averageMs : 0.0, frame ? frame->worstMs : 0.0, perf.budgetMs);
    perf.notes.push_back(std::format("{}, {} quality, {} tanks known", BackendName(),
                                     render::QualityName(m_renderer.GetQuality()), m_lastViewTanks));
    perf.notes.push_back(std::format("{} draw calls ({} shadow), {} out of view", m_renderer.LastDrawCalls(),
                                     m_renderer.LastShadowDrawCalls(), m_renderer.LastCulled()));
    perf.notes.push_back(std::format("{} lights, {} decals; GPU {}", m_renderer.LastLightCount(),
                                     m_renderer.LastDecalCount(),
                                     browser::ACTIVE ? "not timed in a browser" : "timed once a second"));
    for (const FrameProfile::Stat& s : m_profile.Stats())
    {
        if (s.name != "frame")
        {
            perf.rows.push_back({s.name, s.averageMs, s.worstMs, s.name.starts_with("gpu:")});
        }
    }
}

std::string Game::StatusText() const
{
    if (!InGame())
    {
        return "main menu";
    }
    const sim::Tank* me = m_session ? m_session->PredictedTank() : m_world->FindTank(m_offlineTankId);
    std::string build = me && me->chassis ? Describe(*me) : std::string("waiting");
    if (!m_session)
    {
        return "offline - " + build;
    }
    const game::ClientStats s = m_session->Stats();
    return std::format("{} - rtt {} ms, snapshots {} ok / {} dropped, correction {:.2f} m", build,
                       m_transport->RoundTripMs(), s.snapshotsReceived, s.snapshotsDropped, s.lastCorrection);
}

std::optional<glm::vec2> Game::Project(const glm::vec3& p) const
{
    const glm::vec4 clip = m_lastViewProj * glm::vec4(p, 1.0f);
    if (clip.w <= 0.01f)
    {
        return std::nullopt;
    }
    const glm::vec2 ndc = glm::vec2(clip) / clip.w;
    const glm::vec2 size = glm::vec2(m_renderer.PixelSize());
    return glm::vec2{(ndc.x * 0.5f + 0.5f) * size.x, (0.5f - ndc.y * 0.5f) * size.y};
}

const render::Model* Game::VisualModel(const sim::PartVisual& visual)
{
    if (visual.model.empty())
    {
        return nullptr;
    }
    const render::Model& model = PropModel(visual.model);
    return model.nodes.empty() ? nullptr : &model;
}

const render::Model& Game::PropModel(const std::string& name)
{
    if (const auto key = m_modelKeys.find(name); key != m_modelKeys.end())
    {
        return m_propModels[key->second];
    }
    // Online, models come from the server's manifest (our data or a download); offline from our data.
    const std::vector<std::uint8_t>* bytes = m_content ? m_content->GetModel(name) : nullptr;
    std::vector<std::uint8_t> local;
    if (!bytes)
    {
        const auto file = sim::ModelFile(m_dataDir / "models", name);
        NeedDataFile(file);
        std::ifstream in(file, std::ios::binary);
        local.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        bytes = &local;
    }
    const std::string key = bytes->empty() ? "missing:" + name : HashBytes(*bytes).ToHex();
    m_modelKeys[name] = key;
    if (const auto it = m_propModels.find(key); it != m_propModels.end())
    {
        return it->second;
    }
    std::string error = "no such file";
    auto model = bytes->empty() ? std::nullopt : render::LoadModel(m_renderer, *bytes, "model '" + name + "'", &error);
    if (!model)
    {
        TG_WARN("model '{}': {}", name, error);
    }
    return m_propModels.emplace(key, model ? std::move(*model) : render::Model{}).first->second;
}

void Game::DrawTank(const sim::Tank& t)
{
    // Assembled from the loadout (sim/Visuals.h): the hull, its turret turned
    // to the aim, and each part on its mount, riding the hull, turret or barrel.
    const sim::TankLook look = sim::AssembleTank(m_defs.visuals, t.loadout);
    if (!look.chassis)
    {
        return;
    }
    const sim::ChassisVisual& kit = *look.chassis;
    const render::Model& hull = PropModel(kit.hull);
    const bool teams = TeamCount() > 1;
    const glm::vec4 color = teams ? glm::vec4(TeamColor(t.team), 1.0f) : glm::vec4(1.0f);
    const float teamMask = teams ? 1.0f : 0.0f;
    const glm::vec3 up(0, 1, 0), right(1, 0, 0);

    glm::mat4 root = glm::translate(glm::mat4(1.0f), t.position);
    root = glm::rotate(root, t.hullYaw + glm::radians(kit.yaw), up);
    root = glm::scale(root, glm::vec3(kit.scale));
    // Kit space faces -Z, so raising the barrel is a positive turn about +X.
    const float turn = t.aimYaw - t.hullYaw;
    const glm::mat4 turret = glm::rotate(glm::translate(glm::mat4(1.0f), kit.turretPivot), turn, up);
    const glm::mat4 barrel = glm::rotate(glm::translate(turret, kit.barrelPivot - kit.turretPivot), t.aimPitch, right);

    // The hull's own turret is drawn straight ahead whatever way it was modelled.
    std::vector<render::NodePose> poses;
    if (const int node = hull.FindNode("turret"); node >= 0)
    {
        const glm::mat4& local = hull.nodes[static_cast<std::size_t>(node)].local;
        const float rest = std::atan2(local[2][0], local[2][2]);
        poses.push_back({node, glm::rotate(glm::mat4(1.0f), turn - rest, up)});
    }
    if (const int node = hull.FindNode("barrel"); node >= 0)
    {
        const glm::vec3 axis = glm::transpose(glm::mat3(hull.nodes[static_cast<std::size_t>(node)].local)) * right;
        poses.push_back({node, glm::rotate(glm::mat4(1.0f), t.aimPitch, axis), look.hideBarrel});
    }
    // Treads slide and wheels turn as far as their side of the tank has rolled.
    if (const auto motion = m_trackMotion.find(t.id); motion != m_trackMotion.end())
    {
        const float kitToTank = std::max(kit.scale, 1e-4f);
        const auto sideways = [&](const glm::vec3& kitPoint)
        {
            return kit.ToTank(kitPoint).x;
        };
        for (const sim::ModelTread& tread : kit.treads)
        {
            const int node = hull.FindNode(tread.node);
            if (node < 0 || hull.nodes[static_cast<std::size_t>(node)].parts.empty())
            {
                continue;
            }
            const glm::vec3 centre =
                m_renderer.MeshBounds(hull.nodes[static_cast<std::size_t>(node)].parts[0].mesh).first;
            const glm::vec3 kitCentre = glm::vec3(hull.RestTransform(node) * glm::vec4(centre, 1.0f));
            const double travel = motion->second.TravelAt(sideways(kitCentre)) / kitToTank; // kit metres
            render::NodePose pose{node};
            pose.uvOffset = {static_cast<float>(std::remainder(travel * tread.scroll.x, 1.0)),
                             static_cast<float>(std::remainder(travel * tread.scroll.y, 1.0))};
            poses.push_back(pose);
        }
        for (const sim::ModelWheel& wheel : kit.wheels)
        {
            const int node = hull.FindNode(wheel.node);
            if (node < 0)
            {
                continue;
            }
            const glm::mat4 rest = hull.RestTransform(node);
            const glm::vec3 pivot = wheel.pivot ? *wheel.pivot : glm::vec3(rest[3]);
            const double travel = motion->second.TravelAt(sideways(pivot)) / kitToTank;
            // Kit space faces -Z: rolling forward turns the top of the wheel
            // forward, a negative turn about +X.
            const float angle = static_cast<float>(-std::remainder(travel / wheel.radius, glm::two_pi<double>()));
            const glm::mat4 toNode = glm::inverse(rest);
            const glm::vec3 axis = glm::normalize(glm::mat3(toNode) * wheel.axis);
            const glm::vec3 p = glm::vec3(toNode * glm::vec4(pivot, 1.0f));
            poses.push_back({node, glm::translate(glm::mat4(1.0f), p) * glm::rotate(glm::mat4(1.0f), angle, axis) *
                                       glm::translate(glm::mat4(1.0f), -p)});
        }
    }
    render::DrawModel(m_renderer, hull, root, poses, color, teamMask);
    // Turbo Boost and Jump Jets fire from their part's nozzles (visuals.json "exhausts").
    const bool jets = t.EffectOn(sim::AccessoryEffect::JUMP_JETS);
    const bool thrusting = jets || t.EffectOn(sim::AccessoryEffect::TURBO);
    const render::Thrust style = jets ? render::Thrust::JETS : render::Thrust::TURBO;
    bool flamed = false;
    glm::vec3 flameCentre(0.0f);
    int flames = 0;
    for (const sim::TankPart& part : look.parts)
    {
        const glm::mat4& frame = part.node == sim::MountNode::TURRET   ? turret
                                 : part.node == sim::MountNode::BARREL ? barrel
                                                                       : glm::mat4(1.0f);
        const glm::mat4 m = glm::scale(glm::translate(root * frame, part.offset), glm::vec3(part.scale));
        render::DrawModel(m_renderer, PropModel(part.model), m, {}, color, teamMask);
        if (!thrusting || !part.visual || part.item != t.loadout.active)
        {
            continue;
        }
        const float scale = glm::length(glm::vec3(m[0]));
        for (const sim::PartExhaust& ex : part.visual->exhausts)
        {
            glm::vec3 at, dir;
            float size = scale;
            if (ex.mount.empty())
            { // on the part
                at = glm::vec3(m * glm::vec4(ex.at, 1.0f));
                dir = glm::normalize(glm::mat3(m) * ex.dir);
            }
            else
            { // on the hull, from one of its mount points
                const auto point = kit.points.find(ex.mount);
                if (point == kit.points.end())
                {
                    continue;
                }
                at = glm::vec3(root * glm::vec4(point->second + ex.at, 1.0f));
                dir = glm::normalize(glm::mat3(root) * ex.dir);
                size = kit.scale;
            }
            EmitThrust(at, dir, style, size);
            flameCentre += at;
            ++flames;
            flamed = true;
        }
    }
    if (thrusting && !flamed)
    {
        // A part with no exhausts given: two flames from the back of the hull (down, for jets).
        const glm::vec3 size = t.chassis->hitbox;
        for (int side = -1; side <= 1; side += 2)
        {
            const glm::vec3 local{side * size.x * 0.25f, size.y * 0.4f, -size.z * 0.5f};
            const glm::vec3 at = t.position + sim::RotateY(local, t.hullYaw);
            const glm::vec3 dir = jets ? glm::vec3(0, -1, 0) : sim::RotateY({0, 0, -1}, t.hullYaw);
            EmitThrust(at, dir, style, 1.0f);
            flameCentre += at;
            ++flames;
        }
    }
    if (flames > 0) // one light for the lot, renewed every frame while they burn
    {
        m_lightPool.Add(flameCentre / static_cast<float>(flames),
                        jets ? glm::vec3(1.0f, 0.55f, 0.2f) * 30.0f : glm::vec3(0.45f, 0.65f, 1.0f) * 20.0f,
                        jets ? 6.0f : 4.5f, std::max(m_frameDt * 1.5f, 0.02f));
    }

    const glm::vec3 size = t.chassis->hitbox;
    const glm::vec3 center = t.Hitbox().Center();
    // Team modes: a marker in the team's colour above the tank, readable at any
    // distance: its model (defs/visuals.json) spinning slowly, else a diamond.
    if (const render::Model* marker = TeamCount() > 1 ? VisualModel(m_defs.visuals.marker) : nullptr)
    {
        glm::mat4 m = glm::translate(glm::mat4(1.0f), t.position + glm::vec3(0.0f, size.y + 0.75f, 0.0f));
        m = glm::rotate(m, m_time * 1.5f, glm::vec3(0, 1, 0));
        render::DrawModel(m_renderer, *marker, glm::scale(m, glm::vec3(m_defs.visuals.marker.scale)), {},
                          glm::vec4(TeamColor(t.team), 1.0f), 1.0f);
    }
    else if (TeamCount() > 1)
    {
        glm::mat4 m = glm::translate(glm::mat4(1.0f), t.position + glm::vec3(0.0f, size.y + 1.1f, 0.0f));
        m = glm::rotate(m, glm::quarter_pi<float>(), glm::vec3(0, 0, 1));
        m = glm::rotate(m, glm::quarter_pi<float>(), glm::vec3(1, 0, 0));
        m_renderer.DrawMesh(m_cube, glm::scale(m, glm::vec3(0.45f)), glm::vec4(TeamColor(t.team), 1.0f),
                            render::Material::UNLIT);
    }
    // Accessory and shield visuals. Shields are hexagon forcefields that flash
    // when they stop a shot.
    float flash = 0.0f;
    if (const auto hit = m_shieldHits.find(t.id); hit != m_shieldHits.end())
    {
        flash = std::max(0.0f, 1.0f - (m_time - hit->second) * 3.0f);
    }
    const glm::vec4 shieldColor{0.4f, 0.75f, 1.0f, 0.3f};
    if (t.EffectOn(sim::AccessoryEffect::SHIELD))
    {
        const float d = std::max({size.x, size.y, size.z}) * 1.35f * (1.0f + 0.012f * std::sin(m_time * 5.0f));
        m_renderer.DrawMesh(m_shieldSphere, glm::scale(glm::translate(glm::mat4(1.0f), center), glm::vec3(d)),
                            shieldColor, render::Material::SHIELD, d / 0.6f, render::DEFAULT_MATERIAL, flash,
                            {m_time, 0.0f});
    }
    if (t.shieldUp)
    {
        // A curved panel around the turret, as wide as the arc it guards.
        float arc = 120.0f;
        for (const sim::WeaponDef* w : t.weapons)
        {
            if (w && w->type == sim::WeaponType::SHIELD)
            {
                arc = w->arc;
            }
        }
        if (const auto mesh = m_shieldArcs.find(static_cast<int>(std::lround(arc))); mesh != m_shieldArcs.end())
        {
            const float r = size.z * 0.5f + 0.6f;
            glm::mat4 m = glm::translate(glm::mat4(1.0f), t.TurretPivot());
            m = glm::rotate(m, t.aimYaw, glm::vec3(0, 1, 0));
            m_renderer.DrawMesh(mesh->second, glm::scale(m, glm::vec3(r)), shieldColor + glm::vec4(0, 0, 0, 0.15f),
                                render::Material::SHIELD, r / 0.45f, render::DEFAULT_MATERIAL, flash, {m_time, 1.0f});
        }
    }
    if (t.EffectOn(sim::AccessoryEffect::JAMMING) || t.EffectOn(sim::AccessoryEffect::SENSORS))
    {
        const bool jam = t.EffectOn(sim::AccessoryEffect::JAMMING);
        const float pulse = std::fmod(m_time, 1.0f);
        const float d = 2.0f + pulse * 6.0f;
        m_renderer.DrawMesh(m_sphere, glm::scale(glm::translate(glm::mat4(1.0f), t.TurretPivot()), glm::vec3(d)),
                            jam ? glm::vec4(0.8f, 0.3f, 1.0f, 0.25f * (1.0f - pulse))
                                : glm::vec4(0.3f, 1.0f, 0.6f, 0.2f * (1.0f - pulse)),
                            render::Material::UNLIT);
    }
}

void Game::Draw(const game::ClientView& view)
{
    m_match = view.match;
    m_flags = view.flags;
    m_viewTanks = view.tanks;
    const std::uint32_t me = LocalTankId();
    const sim::Tank* found = FindById(view.tanks, me);
    if (!found || !found->chassis)
    {
        m_hud = {};
        m_audio.SetEngines({});
        return; // not spawned yet (waiting for the first snapshot)
    }

    // The local tank uses the latest mouse aim for responsiveness.
    sim::Tank player = *found;
    if (!m_aimInitialized)
    {
        m_aimYaw = player.aimYaw;
        m_aimInitialized = true;
    }
    player.aimYaw = m_aimYaw;
    player.aimPitch = std::clamp(m_aimPitch, MIN_PITCH, MAX_PITCH);

    const sim::World& w = GetWorld();

    // Third-person camera behind the turret, pulled in if a wall is in the way.
    // The server checks line of sight from the same place (sim/Visibility).
    // Waiting to spawn: from above the spawn point, so nobody else's tank there
    // looks like ours.
    sim::CameraPose camera = sim::ThirdPersonCamera(w, player);
    if (player.waiting)
    {
        camera.direction = sim::DirectionFromYawPitch(player.aimYaw, player.aimPitch * 0.6f - 0.45f);
        const glm::vec3 from = player.TurretPivot();
        const glm::vec3 back = glm::normalize(glm::vec3(-camera.direction.x, 1.1f, -camera.direction.z));
        camera.position = from + back * std::max(1.0f, std::min(22.0f, w.RaycastStatic(from, back, 22.0f) - 0.4f));
    }
    const glm::vec3 camPos = camera.position + ShakeOffset();
    const glm::vec3 camDir = camera.direction;

    const glm::ivec2 px = m_renderer.PixelSize();
    const float aspect = px.y > 0 ? static_cast<float>(px.x) / static_cast<float>(px.y) : 16.0f / 9.0f;
    const float fov = glm::radians(m_settings.fieldOfView) *
                      (player.EffectOn(sim::AccessoryEffect::ZOOM) ? player.active->fovMultiplier : 1.0f);
    const glm::mat4 proj = glm::perspectiveRH_ZO(fov, aspect, 0.1f, 800.0f);
    const glm::mat4 viewMat = glm::lookAtRH(camPos, camPos + camDir, glm::vec3(0, 1, 0));
    m_lastViewProj = proj * viewMat;
    m_lastCameraPos = camPos;
    m_audio.SetListener(camPos, camDir);
    // Engines: ours while we drive, and the tanks we can see.
    m_engineSources.clear();
    for (const sim::Tank& tank : view.tanks)
    {
        const sim::Tank& t = tank.id == me ? player : tank;
        if (!t.alive || t.hidden || !t.chassis || (t.id == me && !MatchPlaying()))
        {
            continue;
        }
        const float topSpeed = t.chassis->topSpeed * t.stats.speedMultiplier;
        const float speed = topSpeed > 0.0f ? glm::length(glm::vec2(t.velocity.x, t.velocity.z)) / topSpeed : 0.0f;
        m_engineSources.push_back({t.id, t.chassis->id, t.position, speed, t.id == me});
    }
    m_audio.SetEngines(m_engineSources);

    // Ground and map geometry, each in its material's look (defs/materials.json).
    {
        const render::ShapeLook& ground = m_looks.Look("ground");
        m_renderer.DrawMesh(m_ground, glm::mat4(1.0f), ground.color, ground.shading, ground.cell, ground.surface);
    }
    for (std::size_t i = 0; i < w.Solids().size(); ++i)
    {
        const sim::Solid& s = w.Solids()[i];
        if (!s.visible)
        {
            continue; // a prop's collider: the model is drawn below
        }
        const sim::CollisionShape shape = s.mover >= 0 ? w.SolidShapeAt(i, m_moverTick) : s.shape;
        const render::MeshId mesh = shape.kind == sim::ShapeKind::RAMP       ? m_wedge
                                    : shape.kind == sim::ShapeKind::CYLINDER ? m_cylinder
                                                                             : m_cube;
        const render::ShapeLook& look = m_looks.Look(s.material);
        m_renderer.DrawMesh(mesh, BoxMatrix(shape.GetBounds()), look.color, look.shading, look.cell, look.surface);
    }
    // Props: every copy of a model shares its meshes, so the renderer draws
    // each mesh of a kind of prop in one instanced call.
    for (std::size_t i = 0; i < w.GetMap().entities.size(); ++i)
    {
        const sim::MapEntity& e = w.GetMap().entities[i];
        if (!e.model)
        {
            continue;
        }
        glm::vec3 position = e.transform.position;
        float yaw = glm::radians(e.transform.yawDegrees);
        if (const int m = e.mover ? w.MoverOfEntity(i) : -1; m >= 0)
        {
            const sim::Mover& mover = w.Movers()[static_cast<std::size_t>(m)];
            const sim::MoverPose pose = mover.PoseAt(m_moverTick);
            position = mover.Apply(pose, position);
            yaw += pose.yaw;
        }
        const glm::mat4 root = glm::rotate(glm::translate(glm::mat4(1.0f), position), yaw, glm::vec3(0, 1, 0));
        render::DrawModel(m_renderer, PropModel(e.model->name), root, {}, glm::vec4(e.model->tint, 1.0f));
    }
    const auto& targets = w.Targets();
    for (std::size_t i = 0; i < targets.size(); ++i)
    {
        const sim::Target& t = targets[i];
        if (!t.alive)
        {
            continue;
        }
        const float health = t.hitPoints / t.maxHitPoints;
        const render::ShapeLook& look = m_looks.Look("target");
        glm::vec4 color = look.color * glm::vec4(glm::vec3(0.5f + 0.5f * health), 1.0f);
        if (i < m_targetFlash.size() && m_targetFlash[i] > 0.0f)
        {
            color = {1.0f, 1.0f, 1.0f, 1.0f};
        }
        m_renderer.DrawMesh(m_cube, BoxMatrix(t.box), color, look.shading, look.cell, look.surface);
    }

    // Tanks.
    m_lastViewTanks = view.tanks.size();
    // Treads and wheels roll with the tank as drawn; tanks gone, or dead, start over.
    std::erase_if(m_trackMotion,
                  [&](const auto& entry)
                  {
                      return std::none_of(view.tanks.begin(), view.tanks.end(),
                                          [&](const sim::Tank& t)
                                          {
                                              return t.id == entry.first && t.alive;
                                          });
                  });
    for (const sim::Tank& tank : view.tanks)
    {
        if (tank.alive && !tank.hidden && tank.chassis)
        {
            const sim::Tank& drawn = tank.id == me ? player : tank;
            m_trackMotion[tank.id].Update(drawn.position, drawn.hullYaw);
            DrawTank(drawn);
        }
    }

    // Drones: their model (defs/visuals.json), the "turret" node turned to aim,
    // in team colours; without one, a base and a small turret of boxes.
    const render::Model* droneModel = VisualModel(m_defs.visuals.drone);
    for (const sim::Drone& d : view.drones)
    {
        if (droneModel)
        {
            const int teams = TeamCount();
            const glm::vec4 color = teams > 1 ? glm::vec4(TeamColor(d.team), 1.0f) : glm::vec4(1.0f);
            std::vector<render::NodePose> poses;
            if (const int turret = droneModel->FindNode("turret"); turret >= 0)
            {
                poses.push_back({turret, glm::rotate(glm::mat4(1.0f), d.aimYaw, glm::vec3(0, 1, 0))});
            }
            const glm::mat4 root =
                glm::scale(glm::translate(glm::mat4(1.0f), d.position), glm::vec3(m_defs.visuals.drone.scale));
            render::DrawModel(m_renderer, *droneModel, root, poses, color, teams > 1 ? 1.0f : 0.0f);
            continue;
        }
        const glm::vec4 tint = TeamTint(d.team, TeamCount());
        m_renderer.DrawMesh(m_cube, BoxMatrix(d.Hitbox()), glm::vec4(0.45f, 0.47f, 0.5f, 1.0f) * tint);
        glm::mat4 head = glm::translate(glm::mat4(1.0f), d.position + glm::vec3(0, 1.0f, 0));
        head = glm::rotate(head, d.aimYaw, glm::vec3(0, 1, 0));
        m_renderer.DrawMesh(m_cube, glm::scale(head, glm::vec3(0.6f, 0.4f, 0.6f)),
                            glm::vec4(0.6f, 0.6f, 0.65f, 1.0f) * tint);
        m_renderer.DrawMesh(m_cube,
                            glm::scale(glm::translate(head, glm::vec3(0, 0, 0.5f)), glm::vec3(0.15f, 0.15f, 0.8f)),
                            {0.2f, 0.2f, 0.22f, 1.0f});
    }

    // Pickups: their models (defs/visuals.json), spinning and bobbing; a type
    // without one is a cube (green armor, yellow ammo).
    for (const sim::Pickup& p : view.pickups)
    {
        const float bob = 0.6f + 0.2f * std::sin(m_time * 3.0f + static_cast<float>(p.id));
        const auto visual = m_defs.visuals.pickups.find(p.type == sim::PickupType::ARMOR ? "armor" : "ammo");
        const render::Model* model =
            visual != m_defs.visuals.pickups.end() ? &PropModel(visual->second.model) : nullptr;
        if (model && !model->nodes.empty())
        {
            // Its bottom where the cube's would be: 0.4 m below the bob height.
            glm::mat4 m = glm::translate(glm::mat4(1.0f), p.position + glm::vec3(0, bob - 0.4f, 0));
            m = glm::rotate(m, m_time * 2.0f, glm::vec3(0, 1, 0));
            render::DrawModel(m_renderer, *model, glm::scale(m, glm::vec3(visual->second.scale)));
            continue;
        }
        glm::mat4 m = glm::translate(glm::mat4(1.0f), p.position + glm::vec3(0, bob, 0));
        m = glm::rotate(m, m_time * 2.0f, glm::vec3(0, 1, 0));
        m = glm::scale(m, glm::vec3(0.8f));
        const glm::vec4 c =
            p.type == sim::PickupType::ARMOR ? glm::vec4(0.25f, 0.9f, 0.35f, 1.0f) : glm::vec4(1.0f, 0.8f, 0.2f, 1.0f);
        m_renderer.DrawMesh(m_cube, m, c, render::Material::UNLIT);
    }

    DrawFlags(view);

    // Projectiles: their weapon's model (defs/visuals.json), nose along the way
    // it flies; a weapon without one shoots cubes of its colour (unlit).
    // Rockets and missiles lay a trail from where their nozzle was last frame.
    std::unordered_map<std::uint32_t, glm::vec3> nozzles;
    for (const sim::Projectile& p : view.projectiles)
    {
        if (p.weapon)
        {
            const auto visual = m_defs.visuals.projectiles.find(p.weapon->id);
            if (const render::Model* model =
                    visual != m_defs.visuals.projectiles.end() ? VisualModel(visual->second) : nullptr)
            {
                const float speed = glm::length(p.velocity);
                const glm::vec3 forward = speed > 1e-3f ? p.velocity / speed : glm::vec3(0, 0, 1);
                const glm::vec3 up = std::abs(forward.y) > 0.99f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
                const glm::vec3 side = glm::normalize(glm::cross(up, forward));
                glm::mat4 m(glm::vec4(side, 0.0f), glm::vec4(glm::cross(forward, side), 0.0f), glm::vec4(forward, 0.0f),
                            glm::vec4(p.position, 1.0f));
                render::DrawModel(m_renderer, *model, glm::scale(m, glm::vec3(visual->second.scale)));
                if (const sim::ProjectileTrail& trail = visual->second.trail; trail.on)
                {
                    const glm::vec3 nozzle = p.position + forward * (trail.at * visual->second.scale);
                    if (const auto last = m_trailNozzles.find(p.id); last != m_trailNozzles.end())
                    {
                        m_explosions.Trail(last->second, nozzle, trail.color, trail.scale);
                    }
                    nozzles[p.id] = nozzle;
                }
                continue;
            }
        }
        const glm::vec3 c = p.weapon ? p.weapon->color : glm::vec3(0.6f, 1.0f, 1.0f);
        const float size = std::max(p.radius * 2.5f, 0.25f);
        m_renderer.DrawMesh(m_cube, glm::scale(glm::translate(glm::mat4(1.0f), p.position), glm::vec3(size)),
                            glm::vec4(c, 1.0f), render::Material::UNLIT);
    }
    m_trailNozzles = std::move(nozzles);
    m_frameLights.clear();
    m_lightPool.Collect(m_frameLights);
    for (const render::PointLight& light : m_frameLights)
    {
        m_renderer.AddLight(light);
    }
    m_frameDecals.clear();
    m_decalPool.Collect(m_frameDecals);
    for (const render::Decal& decal : m_frameDecals)
    {
        m_renderer.AddDecal(decal);
    }
    m_explosions.Draw(m_renderer, {m_puff, m_cube, m_cylinder, m_shinyMetal});
    for (const Effect& fx : m_effects)
    {
        const float t = fx.age / fx.duration;
        switch (fx.kind)
        {
        case Effect::Kind::SPHERE:
        {
            const glm::mat4 m =
                glm::scale(glm::translate(glm::mat4(1.0f), fx.position), glm::vec3(fx.size * (0.3f + 0.7f * t)));
            m_renderer.DrawMesh(m_sphere, m, glm::vec4(glm::vec3(fx.color), fx.color.a * (1.0f - t)),
                                render::Material::UNLIT);
            break;
        }
        case Effect::Kind::BEAM:
        {
            // Full strength for a moment, then it thins and fades.
            const float fade = 1.0f - glm::smoothstep(0.3f, 1.0f, t);
            // Never thinner than a few pixels where it passes nearest the
            // camera, so a distant beam doesn't break up.
            const glm::vec3 seg = fx.end - fx.position;
            const float k =
                glm::clamp(glm::dot(camPos - fx.position, seg) / std::max(glm::dot(seg, seg), 1e-6f), 0.0f, 1.0f);
            const float nearest = glm::distance(camPos, fx.position + seg * k);
            const float pixel = 2.0f * std::tan(fov * 0.5f) / std::max(static_cast<float>(px.y), 1.0f);
            const float width = std::max(fx.size * (0.6f + 0.4f * fade), nearest * pixel * 4.0f);
            m_renderer.DrawMesh(m_beamTube, SegmentMatrix(fx.position, fx.end, width),
                                glm::vec4(glm::vec3(fx.color), fade), render::Material::BEAM,
                                glm::distance(fx.position, fx.end), render::DEFAULT_MATERIAL, 0.0f,
                                {m_time, static_cast<float>(fx.beam)});
            break;
        }
        case Effect::Kind::GLOW:
        {
            const float fade = 1.0f - t;
            const glm::vec3 hot = glm::vec3(fx.color) * 3.0f + glm::vec3(1.5f);
            m_renderer.DrawMesh(
                m_puff,
                glm::scale(glm::translate(glm::mat4(1.0f), fx.position), glm::vec3(fx.size * (0.7f + 0.3f * fade))),
                glm::vec4(hot, 0.6f * fade), render::Material::UNLIT);
            break;
        }
        }
    }

    // Where the barrel is actually pointing (may differ from screen centre).
    const glm::vec3 muzzle = player.Muzzle();
    const glm::vec3 aimDir = player.AimDirection();
    float aimDistance = w.RaycastStatic(muzzle, aimDir, 300.0f);
    for (const sim::Tank& t : view.tanks)
    {
        if (t.id == me || !t.alive || t.hidden || !t.chassis)
        {
            continue;
        }
        if (const auto hit = sim::SweepSphereBox(muzzle, muzzle + aimDir * aimDistance, 0.0f, t.Hitbox()))
        {
            aimDistance *= *hit;
        }
    }
    if (!m_options.reticleOnHit)
    {
        aimDistance = m_options.reticleDistance;
    }
    const float target = 1.0f / std::max(aimDistance, 0.5f);
    const float since = std::clamp(m_time - std::exchange(m_reticleTime, m_time), 0.0f, 0.25f);
    if (m_reticleInvDistance <= 0.0f || !player.alive || !m_options.reticleOnHit)
    {
        m_reticleInvDistance = target;
    }
    else // most of the way there in about a tenth of a second
    {
        m_reticleInvDistance += (target - m_reticleInvDistance) * (1.0f - std::exp(-since * 25.0f));
    }
    DrawHud(view, player, muzzle + aimDir / m_reticleInvDistance);
}

void Game::DrawHud(const game::ClientView& view, const sim::Tank& player, glm::vec3 aimPoint)
{
    const glm::vec2 size = glm::vec2(m_renderer.PixelSize());
    const float scale = std::max(1.0f, size.y / 720.0f);
    auto frameRect = [&](glm::vec2 c, float half, float thick, const glm::vec4& color)
    {
        m_renderer.DrawRect({c.x - half, c.y - half}, {c.x + half, c.y - half + thick}, color);
        m_renderer.DrawRect({c.x - half, c.y + half - thick}, {c.x + half, c.y + half}, color);
        m_renderer.DrawRect({c.x - half, c.y - half}, {c.x - half + thick, c.y + half}, color);
        m_renderer.DrawRect({c.x + half - thick, c.y - half}, {c.x + half, c.y + half}, color);
    };

    // Marks and sensor contacts, drawn through walls. Positions come from the
    // radar (the snapshot has none for enemies behind walls), or from the tank
    // as drawn when it is in sight.
    const game::RadarView radar = CurrentRadar();
    for (const game::RadarBlip& b : radar.blips)
    {
        if (!(b.flags & (sim::CONTACT_MARKED | sim::CONTACT_SENSED)))
        {
            continue;
        }
        const sim::Tank* t = FindById(view.tanks, b.id);
        if (!t || !t->chassis)
        {
            continue;
        }
        const glm::vec3 base = t->hidden || !t->alive ? b.position : t->position;
        const float height = t->chassis->hitbox.y;
        if (b.flags & sim::CONTACT_MARKED)
        {
            if (const auto p = Project(base + glm::vec3(0, 1.5f * height, 0)))
            {
                const float s = 7.0f * scale;
                m_renderer.DrawRect(*p - glm::vec2(s), *p + glm::vec2(s), {1.0f, 0.55f, 0.1f, 0.9f});
            }
        }
        if (b.flags & sim::CONTACT_SENSED)
        {
            if (const auto p = Project(base + glm::vec3(0, 0.5f * height, 0)))
            {
                frameRect(*p, 14.0f * scale, 2.0f * scale, {1.0f, 0.25f, 0.2f, 0.9f});
            }
        }
    }
    if (radar.valid)
    {
        DrawRadar(view, radar, player, scale);
    }

    // Lobbed weapons (grenades, mortars): a second crosshair where the shot
    // would come down, its arc as a dotted line and its blast as a dotted
    // ring on the ground, in the weapon's colour. Dimmer if the fuse runs out
    // in the air first (it bursts there).
    for (std::size_t slot = 0; slot < sim::WEAPON_SLOTS && player.alive; ++slot)
    {
        const sim::WeaponDef* w = player.weapons[slot];
        if (!w || w->type != sim::WeaponType::PROJECTILE || w->gravity <= 0.0f)
        {
            continue;
        }
        const sim::World::LobPrediction lob = GetWorld().PredictLob(player, *w);
        const glm::vec4 color{w->color, lob.burst ? 0.5f : 0.9f};
        const float dot = 1.5f * scale;
        for (std::size_t i = 6; i + 3 < lob.path.size(); i += 5)
        {
            if (const auto p = Project(lob.path[i]))
            {
                m_renderer.DrawRect(*p - glm::vec2(dot), *p + glm::vec2(dot), glm::vec4(w->color, color.a * 0.6f));
            }
        }
        if (w->splashRadius > 0.0f)
        {
            for (int i = 0; i < 24; ++i)
            {
                const float a = glm::two_pi<float>() * static_cast<float>(i) / 24.0f;
                const glm::vec3 at =
                    lob.end + glm::vec3(std::cos(a), 0.0f, std::sin(a)) * w->splashRadius + glm::vec3(0.0f, 0.1f, 0.0f);
                if (const auto p = Project(at))
                {
                    m_renderer.DrawRect(*p - glm::vec2(dot), *p + glm::vec2(dot), glm::vec4(w->color, color.a * 0.5f));
                }
            }
        }
        if (const auto c = Project(lob.end))
        {
            // Corner brackets round a centre dot: unlike the main crosshair.
            const float half = 9.0f * scale, len = 5.0f * scale, t = 2.0f * scale;
            for (const glm::vec2 s : {glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(-1, 1), glm::vec2(1, 1)})
            {
                const glm::vec2 corner = *c + s * half;
                m_renderer.DrawRect(glm::min(corner, corner - glm::vec2(s.x * len, s.y * t)),
                                    glm::max(corner, corner - glm::vec2(s.x * len, s.y * t)), color);
                m_renderer.DrawRect(glm::min(corner, corner - glm::vec2(s.x * t, s.y * len)),
                                    glm::max(corner, corner - glm::vec2(s.x * t, s.y * len)), color);
            }
            m_renderer.DrawRect(*c - glm::vec2(t * 0.75f), *c + glm::vec2(t * 0.75f), color);
        }
    }

    // Crosshair at the projected aim point.
    if (const auto c = Project(aimPoint); c && player.alive)
    {
        const glm::vec4 color =
            m_hitMarker > 0.0f ? glm::vec4(1.0f, 0.25f, 0.2f, 1.0f) : glm::vec4(1.0f, 1.0f, 1.0f, 0.9f);
        const float gap = 5.0f * scale, len = 9.0f * scale, w = 1.5f * scale;
        m_renderer.DrawRect({c->x - gap - len, c->y - w}, {c->x - gap, c->y + w}, color);
        m_renderer.DrawRect({c->x + gap, c->y - w}, {c->x + gap + len, c->y + w}, color);
        m_renderer.DrawRect({c->x - w, c->y - gap - len}, {c->x + w, c->y - gap}, color);
        m_renderer.DrawRect({c->x - w, c->y + gap}, {c->x + w, c->y + gap + len}, color);
    }

    // Bottom-left panel, drawn by the UI layer.
    m_hud = {};
    m_hud.visible = true;
    m_hud.hitPoints = player.hitPoints;
    m_hud.maxHitPoints = player.stats.maxHitPoints;
    m_hud.charge = player.charge;
    m_hud.capacitor = player.stats.capacitor;
    const auto withKey = [this](game::ControlAction action, const std::string& name)
    {
        const std::string key = KeyFor(action);
        return key.empty() ? name : key + " " + name;
    };
    for (std::size_t slot = 0; slot < sim::WEAPON_SLOTS; ++slot)
    {
        const sim::WeaponDef* w = player.weapons[slot];
        if (!w)
        {
            continue;
        }
        ui::HudWeapon hw;
        hw.name = withKey(slot == 0 ? game::ControlAction::FIRE : game::ControlAction::FIRE_ALT, w->name);
        hw.color = w->color;
        hw.ready = w->cooldown > 0.0f ? 1.0f - player.cooldown[slot] / w->cooldown : 1.0f;
        hw.usable = player.charge >= w->chargeCost && (!w->UsesAmmo() || player.ammo[slot] > 0);
        hw.held = w->type == sim::WeaponType::SHIELD && player.shieldUp;
        if (w->UsesAmmo())
        {
            hw.ammo = player.ammo[slot];
            hw.maxAmmo = player.stats.maxAmmo[slot];
        }
        m_hud.weapons.push_back(std::move(hw));
    }
    if (const sim::AccessoryDef* a = player.active)
    {
        m_hud.activeName = withKey(game::ControlAction::ACTIVE, a->name);
        m_hud.activeOn = player.activeOn;
        if (a->effect == sim::AccessoryEffect::DRONE && player.activeCooldown > 0.0f)
        {
            m_hud.activeState = std::format("{:.0f} s", std::ceil(player.activeCooldown));
        }
        else if (player.activeOn)
        {
            m_hud.activeState = "on";
        }
        else
        {
            m_hud.activeState = player.charge >= std::max(a->activationCost, 1.0f) ? "ready" : "no charge";
        }
    }
    m_hud.hint = HudHint();
    FillMatchHud(view, player);
    if (player.waiting && MatchPlaying())
    {
        FillSpawnPrompt(player);
    }
    else if (!player.alive && MatchPlaying())
    {
        m_hud.notice = std::format("Destroyed. Respawning in {:.1f} s", std::max(0.0f, player.respawnTimer));
    }
    const float barH = 12.0f * scale;

    // Warnings along the top edge: marked (orange), jammed (purple).
    const float stripH = 6.0f * scale;
    if (player.markedTimer > 0.0f)
    {
        m_renderer.DrawRect({0, 0}, {size.x, stripH}, {1.0f, 0.55f, 0.1f, 0.8f});
    }
    if (player.jammed)
    {
        m_renderer.DrawRect({0, stripH}, {size.x, stripH * 2.0f},
                            {0.75f, 0.3f, 1.0f, 0.5f + 0.4f * std::sin(m_time * 10.0f)});
    }
    if (m_damageFlash > 0.0f)
    {
        m_renderer.DrawRect({0, 0}, size, {0.8f, 0.1f, 0.05f, m_damageFlash * 0.6f});
    }

    // Respawn countdown while destroyed.
    if (!player.alive && !player.waiting && MatchPlaying())
    {
        m_renderer.DrawRect({0, 0}, size, {0.15f, 0.0f, 0.0f, 0.45f});
        const float fraction = 1.0f - player.respawnTimer / player.chassis->respawnTime;
        const glm::vec2 lo{size.x * 0.35f, size.y * 0.5f};
        m_renderer.DrawRect(lo, {size.x * 0.65f, lo.y + barH}, {0.0f, 0.0f, 0.0f, 0.6f});
        m_renderer.DrawRect(lo, {lo.x + size.x * 0.3f * fraction, lo.y + barH}, {1.0f, 1.0f, 1.0f, 0.9f});
    }
    if (!m_mouseCaptured && !m_options.autopilot && !m_ui.OverlayOpen())
    {
        m_renderer.DrawRect({0, 0}, size, {0.0f, 0.0f, 0.0f, 0.35f}); // mouse released: click to resume
    }
}

void Game::DrawFlags(const game::ClientView& view)
{
    const float radius = m_defs.match.flagRadius;
    const render::Model* flagModel = VisualModel(m_defs.visuals.flag);
    for (const sim::Flag& f : view.flags)
    {
        const glm::vec3 color = TeamColor(f.team);
        // Base pad: where the flag lives and where its team captures.
        glm::mat4 pad = glm::translate(glm::mat4(1.0f), f.home + glm::vec3(0, 0.04f, 0));
        m_renderer.DrawMesh(m_cube, glm::scale(pad, glm::vec3(radius * 2.0f, 0.08f, radius * 2.0f)),
                            glm::vec4(color, 0.35f), render::Material::UNLIT);

        // Pole and cloth; a carried flag rides on top of its carrier.
        glm::vec3 base = f.position;
        float pole = 4.0f;
        if (f.state == sim::Flag::State::CARRIED)
        {
            const sim::Tank* carrier = FindById(view.tanks, f.carrier);
            if (carrier && !carrier->hidden && carrier->chassis)
            {
                base.y += carrier->chassis->hitbox.y;
            }
            pole = 2.6f;
        }
        const float blink = f.state == sim::Flag::State::DROPPED ? 0.6f + 0.4f * std::sin(m_time * 8.0f) : 1.0f;
        if (flagModel)
        {
            // Its model (defs/visuals.json), turning slowly about the pole, the
            // "cloth" node swaying; smaller on a carrier, like the boxes' pole.
            glm::mat4 root = glm::translate(glm::mat4(1.0f), base);
            root = glm::rotate(root, m_time * 1.5f + static_cast<float>(f.team), glm::vec3(0, 1, 0));
            root = glm::scale(root, glm::vec3(m_defs.visuals.flag.scale * pole / 4.0f));
            std::vector<render::NodePose> poses;
            if (const int cloth = flagModel->FindNode("cloth"); cloth >= 0)
            {
                poses.push_back(
                    {cloth, glm::rotate(glm::mat4(1.0f), 0.15f * std::sin(m_time * 6.0f), glm::vec3(0, 0, 1))});
            }
            render::DrawModel(m_renderer, *flagModel, root, poses, glm::vec4(color * blink, 1.0f), 1.0f);
            continue;
        }
        m_renderer.DrawMesh(m_cube,
                            glm::scale(glm::translate(glm::mat4(1.0f), base + glm::vec3(0, pole * 0.5f, 0)),
                                       glm::vec3(0.12f, pole, 0.12f)),
                            {0.75f, 0.75f, 0.78f, 1.0f});
        glm::mat4 cloth = glm::translate(glm::mat4(1.0f), base + glm::vec3(0, pole - 0.5f, 0));
        cloth = glm::rotate(cloth, m_time * 1.5f + static_cast<float>(f.team), glm::vec3(0, 1, 0));
        cloth = glm::rotate(cloth, 0.15f * std::sin(m_time * 6.0f), glm::vec3(0, 0, 1));
        cloth = glm::translate(cloth, glm::vec3(0.75f, 0, 0));
        m_renderer.DrawMesh(m_cube, glm::scale(cloth, glm::vec3(1.5f, 0.9f, 0.06f)), glm::vec4(color * blink, 1.0f),
                            render::Material::UNLIT);
    }
}

void Game::FillMatchHud(const game::ClientView& view, const sim::Tank& player)
{
    ui::HudMatch& h = m_hud.match;
    const sim::WorldRules& rules = GetWorld().Rules();
    const sim::MatchState& match = view.match;
    const bool ffa = rules.teams <= 1;
    const bool ctf = rules.mode == sim::GameMode::CAPTURE_THE_FLAG;
    auto carrying = [&](std::uint32_t id)
    {
        return std::any_of(view.flags.begin(), view.flags.end(),
                           [&](const sim::Flag& f)
                           {
                               return f.state == sim::Flag::State::CARRIED && f.carrier == id;
                           });
    };

    if (!Practice())
    {
        h.mode = sim::ModeName(rules.mode);
        const char* unit = ctf ? "captures" : ffa ? "points" : "kills";
        h.goal = rules.scoreLimit > 0 ? std::format("first to {} {}", rules.scoreLimit, unit) : "no score limit";
        if (rules.timeLimit > 0.0f && match.phase == sim::MatchPhase::PLAYING)
        {
            h.clock = ClockText(rules.timeLimit - match.elapsed);
        }
        if (!ffa)
        {
            for (int team = 0; team < rules.teams; ++team)
            {
                ui::HudTeam t;
                t.name = sim::TeamName(team);
                t.color = TeamColor(team);
                t.score = match.teamScores[static_cast<std::size_t>(team)];
                t.mine = team == player.team;
                for (const sim::Flag& f : view.flags)
                {
                    if (f.team != team)
                    {
                        continue;
                    }
                    if (f.state == sim::Flag::State::CARRIED)
                    {
                        t.flag = "flag taken";
                    }
                    else if (f.state == sim::Flag::State::DROPPED)
                    {
                        t.flag = std::format("flag dropped ({:.0f} s)", std::ceil(f.returnTimer));
                    }
                }
                h.teams.push_back(std::move(t));
            }
        }
        else
        {
            int rank = 1;
            for (const sim::Tank& t : view.tanks)
            {
                if (t.id != player.id && t.score > player.score)
                {
                    ++rank;
                }
            }
            h.standing = std::format("{} of {} - {} point{}", Ordinal(rank), view.tanks.size(), player.score,
                                     player.score == 1 ? "" : "s");
        }
        if (ctf && carrying(player.id))
        {
            h.standing = "You have the flag: bring it home!";
        }
    }

    // Scoreboard: while its key is held, or between matches.
    const bool intermission = match.phase == sim::MatchPhase::INTERMISSION;
    h.scoreboard = intermission || (Held(game::ControlAction::SCOREBOARD) && !m_ui.OverlayOpen());
    h.showCaptures = ctf;
    h.sideList = m_sideList;
    {
        std::vector<const sim::Tank*> sorted;
        for (const sim::Tank& t : view.tanks)
        {
            sorted.push_back(&t);
        }
        std::sort(sorted.begin(), sorted.end(),
                  [&](const sim::Tank* a, const sim::Tank* b)
                  {
                      if (!ffa && a->team != b->team)
                      {
                          const int sa =
                              match.teamScores[static_cast<std::size_t>(std::clamp(a->team, 0, sim::MAX_TEAMS - 1))];
                          const int sb =
                              match.teamScores[static_cast<std::size_t>(std::clamp(b->team, 0, sim::MAX_TEAMS - 1))];
                          return sa != sb ? sa > sb : a->team < b->team; // keep each team together
                      }
                      return a->score != b->score ? a->score > b->score : a->id < b->id;
                  });
        for (const sim::Tank* t : sorted)
        {
            ui::HudScoreRow row;
            row.name = t->name.empty() ? std::format("tank {}", t->id) : t->name;
            if (!ffa)
            {
                row.team = sim::TeamName(t->team);
                row.color = TeamColor(t->team);
            }
            row.score = t->score;
            row.kills = t->kills;
            row.deaths = t->deaths;
            row.captures = t->captures;
            row.me = t->id == player.id;
            row.carrier = carrying(t->id);
            row.alive = t->alive;
            row.rankTier = t->rankTier;
            h.rows.push_back(std::move(row));
        }
        // The compact list: the leaders, and always your own row.
        constexpr std::size_t SIDE_ROWS = 12;
        if (h.rows.size() <= SIDE_ROWS)
        {
            h.side = h.rows;
        }
        else
        {
            h.side.assign(h.rows.begin(), h.rows.begin() + SIDE_ROWS - 1);
            const auto mine = std::find_if(h.rows.begin(), h.rows.end(),
                                           [](const ui::HudScoreRow& r)
                                           {
                                               return r.me;
                                           });
            const auto last =
                mine != h.rows.end() && mine - h.rows.begin() >= static_cast<std::ptrdiff_t>(SIDE_ROWS - 1)
                    ? mine
                    : h.rows.begin() + SIDE_ROWS - 1;
            h.side.push_back(*last);
        }
    }

    if (intermission)
    {
        if (ffa)
        {
            h.banner = match.winnerTank == 0           ? std::string("Draw")
                       : match.winnerTank == player.id ? std::string("You win!")
                                                       : TankName(match.winnerTank) + " wins";
        }
        else
        {
            h.banner = match.winnerTeam < 0              ? std::string("Draw")
                       : match.winnerTeam == player.team ? std::string("Your team wins!")
                                                         : std::string(sim::TeamName(match.winnerTeam)) + " team wins";
        }
        h.bannerSub = std::format("Next match in {:.0f} s", std::ceil(std::max(0.0f, match.intermissionLeft)));
    }
}

} // namespace tg::client
