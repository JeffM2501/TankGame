#include "client/Game.h"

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
#include <cmath>
#include <format>
#include <limits>
#include <fstream>
#include <iterator>

namespace tg::client {

namespace {

constexpr float kMouseSensitivity = 0.0025f; // radians per pixel
constexpr float kMinPitch = glm::radians(-10.0f);
constexpr float kMaxPitch = glm::radians(30.0f);
constexpr float kFovY = glm::radians(70.0f);
constexpr double kConnectTimeoutSeconds = 5.0;

// F1-F4 pick role presets, F5-F7 the chassis starter builds.
constexpr const char* kPresetKeys[] = {"scout", "support", "sniper", "tank"};
constexpr const char* kChassisKeys[] = {"light", "medium", "heavy"};

float wrapAngle(float a)
{
    a = std::fmod(a + glm::pi<float>(), glm::two_pi<float>());
    if (a < 0.0f)
        a += glm::two_pi<float>();
    return a - glm::pi<float>();
}

float lerpAngle(float a, float b, float t)
{
    return a + wrapAngle(b - a) * t;
}

// Shared with the editor (render/MapDraw.h).
using render::boxMatrix;
using render::teamColor;

// Tints applied to tank models in team modes (free-for-all keeps the model's colours).
glm::vec4 teamTint(int team, int teams)
{
    if (teams <= 1)
        return {1.0f, 1.0f, 1.0f, 1.0f};
    switch (team) {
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
std::pair<audio::Sound, float> weaponSound(const sim::WeaponDef* w)
{
    if (!w)
        return {audio::Sound::Cannon, 1.0f};
    switch (w->type) {
    case sim::WeaponType::Hitscan:
        if (w->heal > 0.0f)
            return {audio::Sound::Heal, 1.3f};
        return {audio::Sound::Laser, w->damage > 0.0f ? std::clamp(1.4f - w->damage / 100.0f, 0.7f, 1.4f) : 1.6f};
    case sim::WeaponType::Area:
        return {audio::Sound::Heal, 1.0f};
    case sim::WeaponType::Shield:
        return {audio::Sound::Deflect, 1.0f};
    case sim::WeaponType::Projectile:
        break;
    }
    if (w->homing > 0.0f || w->lock != sim::LockMode::None)
        return {audio::Sound::Missile, 1.0f};
    if (w->gravity > 0.0f)
        return {audio::Sound::Mortar, 1.0f};
    if (w->pellets > 1)
        return {audio::Sound::Shotgun, 1.0f};
    return {audio::Sound::Cannon, std::clamp(1.35f - w->damage / 100.0f, 0.75f, 1.4f)};
}

std::string ordinal(int n)
{
    const int mod100 = n % 100;
    const char* suffix = (mod100 >= 11 && mod100 <= 13) ? "th"
                         : n % 10 == 1                  ? "st"
                         : n % 10 == 2                  ? "nd"
                         : n % 10 == 3                  ? "rd"
                                                        : "th";
    return std::to_string(n) + suffix;
}

std::string clockText(float seconds)
{
    const int s = static_cast<int>(std::ceil(std::max(0.0f, seconds)));
    return std::format("{}:{:02}", s / 60, s % 60);
}

// A box stretched between two points (beams), `thickness` across.
glm::mat4 segmentMatrix(const glm::vec3& a, const glm::vec3& b, float thickness)
{
    const glm::vec3 d = b - a;
    const float length = glm::length(d);
    if (length < 1e-4f)
        return glm::scale(glm::translate(glm::mat4(1.0f), a), glm::vec3(thickness));
    const float yaw = std::atan2(d.x, d.z);
    const float pitch = std::asin(std::clamp(d.y / length, -1.0f, 1.0f));
    glm::mat4 m = glm::translate(glm::mat4(1.0f), (a + b) * 0.5f);
    m = glm::rotate(m, yaw, glm::vec3(0, 1, 0));
    m = glm::rotate(m, -pitch, glm::vec3(1, 0, 0));
    return glm::scale(m, glm::vec3(thickness, thickness, length));
}

template <class T>
const T* findById(const std::vector<T>& items, std::uint32_t id)
{
    for (const T& item : items)
        if (item.id == id)
            return &item;
    return nullptr;
}

std::string describe(const sim::Tank& t)
{
    std::string s = t.chassis ? t.chassis->id : "?";
    for (const sim::WeaponDef* w : t.weapons)
        if (w)
            s += " | " + w->name;
    for (const sim::AccessoryDef* a : t.passives)
        s += " | " + a->name;
    if (t.active)
        s += " | " + t.active->name + " (Space)";
    return s;
}

} // namespace

Game::Game() = default;
Game::~Game()
{
    if (m_transport)
        m_transport->disconnect();
    m_central.reset(); // joins its thread
}

bool Game::loadMap(const std::string& name, std::optional<sim::CompiledMap>& map, std::string* error)
{
    map = sim::loadMap(sim::resolveMapPath(m_dataDir, name), error);
    if (!map)
        return false;
    // The props are drawn from our own model files; say if they aren't the ones the map was compiled with.
    for (const sim::AssetRef& asset : map->map.assets) {
        const auto model = sim::modelFile(m_dataDir / "models", asset.name);
        const bool setup = asset.kind == sim::AssetKind::ModelSetup;
        const auto hash = hashFile(setup ? sim::modelSetupFile(model) : model);
        if (!hash || *hash != asset.hash)
            TG_WARN("{} '{}' is missing or differs from the one map '{}' was compiled with",
                    setup ? "model setup" : "model", asset.name, name);
    }
    return true;
}

std::optional<sim::Loadout> Game::buildLoadout(std::string* error) const
{
    sim::Loadout l;
    if (!m_options.preset.empty()) {
        const auto it = m_defs.presets.find(m_options.preset);
        if (it == m_defs.presets.end()) {
            *error = "unknown preset '" + m_options.preset + "'";
            return std::nullopt;
        }
        l = it->second.loadout;
    } else {
        l = m_defs.defaultLoadout(m_options.chassis);
        l.chassis = m_options.chassis;
    }
    auto pick = [](const std::optional<std::string>& value, std::string& out) {
        if (value)
            out = *value == "none" ? std::string() : *value;
    };
    pick(m_options.mainWeapon, l.main);
    pick(m_options.altWeapon, l.alt);
    pick(m_options.active, l.active);
    if (m_options.passives)
        l.passives = *m_options.passives;
    if (std::string why = sim::validateLoadout(m_defs, l); !why.empty()) {
        *error = "invalid loadout: " + why;
        return std::nullopt;
    }
    return l;
}

bool Game::init(SDL_Window* window, const GameOptions& options, std::string* error)
{
    m_window = window;
    m_options = options;

    const auto dataDir = findDataDir();
    if (!dataDir) {
        *error = "data/ directory not found (set TANKGAME_DATA)";
        return false;
    }
    m_dataDir = *dataDir;
    auto defs = sim::loadDefs(m_dataDir, error);
    if (!defs)
        return false;
    m_defs = std::move(*defs);
    const auto loadout = buildLoadout(error);
    if (!loadout)
        return false;

    if (options.sound) {
        std::string audioError;
        if (!m_audio.init(m_dataDir / "sounds", &audioError))
            TG_WARN("no sound: {}", audioError);
    }

    const std::filesystem::path shaderDir = std::filesystem::path(SDL_GetBasePath()) / "shaders";
    if (!m_renderer.init(window, shaderDir, error))
        return false;
    if (!m_ui.init(m_renderer, m_dataDir, m_defs, error))
        return false;
    m_cube = m_renderer.createMesh(render::makeCube());
    {
        std::vector<std::string> warnings;
        m_looks.create(m_renderer, m_defs.materials, m_dataDir, &warnings);
        for (const std::string& w : warnings)
            TG_WARN("materials: {}", w);
    }
    m_wedge = m_renderer.createMesh(render::makeWedge());
    m_cylinder = m_renderer.createMesh(render::makeCylinder());
    m_sphere = m_renderer.createMesh(render::makeSphere());
    m_puff = m_renderer.createMesh(render::makePuff());
    {
        render::PbrMaterial shiny; // polished metal, tinted by each draw's colour (shell casings)
        shiny.metallic = 1.0f;
        shiny.roughness = 0.22f;
        m_shinyMetal = m_renderer.createMaterial(shiny);
    }
    m_shieldSphere = m_renderer.createMesh(render::makeSphere(48, 32));
    m_beamTube = m_renderer.createMesh(render::makeBeamTube());
    for (const auto& [id, w] : m_defs.weapons)
        if (w.type == sim::WeaponType::Shield) {
            const int arc = static_cast<int>(std::lround(w.arc));
            if (!m_shieldArcs.contains(arc))
                m_shieldArcs[arc] = m_renderer.createMesh(render::makeShieldArc(static_cast<float>(arc)));
        }
    // The tank kit, from our own data (a server's differing models replace them online).
    for (const std::string& name : m_defs.visuals.modelNames())
        if (propModel(name).nodes.empty()) {
            *error = "tank model '" + name + "' failed to load";
            return false;
        }

    // Settings: the name, recent servers, crosshair and last offline game.
    {
        char* pref = SDL_GetPrefPath(kGameName, kGameName);
        m_settingsFile = (pref ? std::filesystem::path(pref) : m_dataDir.parent_path()) / "settings.json";
        SDL_free(pref);
        std::string why;
        m_settings = game::loadClientSettings(m_settingsFile, &why);
        if (!why.empty())
            TG_WARN("settings: {}", why);
        if (!m_options.nameSet && !m_settings.playerName.empty())
            m_options.playerName = m_settings.playerName;
        if (!m_options.reticleSet) {
            m_options.reticleOnHit = m_settings.reticleOnHit;
            m_options.reticleDistance = m_settings.reticleDistance;
        }
        applyGraphicsQuality(render::parseQuality(m_settings.graphicsQuality).value_or(render::Quality::High));
    }
    applyVolumes();
    m_renderer.setProfile(&m_profile);
    m_perfVisible = options.perfOverlay;

    startCentral();

    if (!options.connectHost.empty())
        return startOnline(error);
    if (options.startInMenu) {
        openMainMenu("", false);
        return true;
    }
    return startOffline(error);
}

bool Game::startOffline(std::string* error)
{
    const auto loadout = buildLoadout(error);
    if (!loadout)
        return false;
    std::optional<sim::CompiledMap> compiled;
    if (!loadMap(m_options.map, compiled, error))
        return false;
    const sim::Map* map = &compiled->map;
    sim::WorldRules rules; // practice: no match rules
    if (!m_options.mode.empty()) {
        const auto mode = sim::parseMode(m_options.mode);
        if (!mode) {
            *error = "unknown mode '" + m_options.mode + "' (ffa, tdm or ctf)";
            return false;
        }
        rules.mode = *mode;
        rules.teams = *mode == sim::GameMode::FreeForAll || *mode == sim::GameMode::Lobby ? 1 : 2;
        rules.scoreLimit = m_defs.match.defaultsFor(*mode).scoreLimit;
        rules.timeLimit = m_defs.match.defaultsFor(*mode).timeLimit;
        if (std::string why = game::checkMapForMode(*map, *mode, rules.teams); !why.empty()) {
            *error = why;
            return false;
        }
    }
    auto world = std::make_unique<sim::World>(m_defs, *map, rules);
    if (!m_options.mode.empty()) {
        // The map's script, as a server would run it (over the mode's rules, which every World runs).
        const auto scripts = sim::loadRoomScripts(m_dataDir, *map, std::filesystem::path(m_options.map).stem().string(),
                                                  {}, error);
        if (!scripts)
            return false;
        for (const sim::RoomScript& s : *scripts)
            TG_INFO("script '{}' ({}): {}", s.name, sim::layerName(s.layer), s.file.generic_string());
        world->setScripts(sim::programsOf(*scripts));
    }
    m_world = std::move(world);
    m_offlineTankId = m_world->addTank(*loadout);
    m_world->setTankName(m_offlineTankId, m_options.playerName);
    m_prevTanks = m_world->tanks();
    m_prevProjectiles = m_world->projectiles();
    enterPlay();
    return true;
}

bool Game::startOnline(std::string* error)
{
    if (!connect(error))
        return false;
    enterPlay();
    return true;
}

void Game::enterPlay()
{
    m_clock = FixedTimestep(60.0);
    resetRoomView();
    const sim::Map& map = world().map();
    TG_INFO("map '{}' by {}: {} solids, {} targets", map.name, map.author, world().solids().size(),
            world().targets().size());
    TG_INFO("controls: WASD drive, mouse aim, left/right click main/alternate weapon, space active accessory, "
            "Tab loadout screen, hold Q scoreboard, B score list, R crosshair mode, F1-F4 presets (scout, support, sniper, tank), "
            "F5-F7 light/medium/heavy, Esc menu");
    if (m_session)
        TG_INFO("rooms: F8 room browser, F10 back to the lobby; Enter chat (/help lists the commands)");
    if (!practice())
        TG_INFO("{} on '{}', {} team{}", sim::modeName(world().rules().mode), map.name, world().rules().teams,
                world().rules().teams == 1 ? "" : "s");
    // Autopilot leaves the mouse alone so it can run while you use other windows.
    if (!m_options.autopilot)
        setMouseCaptured(true);
}

void Game::dropGame()
{
    if (m_transport)
        m_transport->disconnect();
    m_session.reset();
    m_transport.reset();
    m_content.reset();
    m_modelKeys.clear();
    m_world.reset();
    m_offlineTankId = 0;
    m_prevTanks.clear();
    m_prevProjectiles.clear();
    m_offlineVisibility.clear();
    m_roomChangesSeen = 0;
    m_roomListsSeen = 0;
    m_hud = {};
    m_ui.closeLoadout();
    m_ui.hideGameMenu();
    m_ui.hideRooms();
}

void Game::openMainMenu(const std::string& status, bool bad)
{
    dropGame();
    setMouseCaptured(false);
    ui::MainMenuState state;
    state.name = m_options.playerName;
    state.address = m_settings.recentServers.empty() ? std::string("127.0.0.1") : m_settings.recentServers.front();
    state.recent = m_settings.recentServers;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(m_dataDir / "maps", ec))
        if (entry.path().extension() == ".json")
            state.maps.push_back(entry.path().stem().string());
    std::sort(state.maps.begin(), state.maps.end());
    state.offlineMap = m_settings.offlineMap;
    state.offlineMode = m_settings.offlineMode;
    state.status = status;
    state.statusBad = bad;
    state.noAuth = m_options.noAuth;
    m_ui.showMainMenu(state);
    m_serversAt = -1e9; // a fresh server list
}

void Game::startCentral()
{
    if (!m_options.centralUrl.empty() && m_options.centralUrl != m_settings.centralUrl) {
        m_settings.centralUrl = m_options.centralUrl;
        saveSettings();
    }
    if (m_settings.centralUrl.empty())
        return;
    std::string why;
    const auto url = online::checkServiceUrl(m_settings.centralUrl, &why);
    if (!url) {
        TG_WARN("account service {}: {}", m_settings.centralUrl, why);
        return;
    }
    online::CentralClient::Config config;
    config.serviceUrl = *url;
    config.rememberSession = !m_options.noRemember;
    // The browser is opened from this thread (SDL wants the main thread).
    config.openUrl = [this](const std::string& address) {
        const std::lock_guard lock(m_openUrlMutex);
        m_openUrls.push_back(address);
        return true;
    };
    m_central = std::make_unique<online::CentralClient>(std::move(config));
    m_central->start();
    m_ui.setStatsAvailable(true);
    if (!m_options.claimServer.empty())
        m_central->claimServer(m_options.claimServer); // after the saved sign-in is resumed
    m_account.enabled = true;
    m_account.note = "Connecting to " + *url + "...";
    m_ui.setAccount(m_account);
    TG_INFO("account service: {}", *url);
}

void Game::pollCentral()
{
    if (!m_central)
        return;
    std::vector<std::string> urls;
    {
        const std::lock_guard lock(m_openUrlMutex);
        urls.swap(m_openUrls);
    }
    for (const std::string& url : urls) {
        if (!SDL_OpenURL(url.c_str())) {
            TG_WARN("cannot open the browser: {}", SDL_GetError());
            m_central->cancelSignIn();
        }
    }
    bool changed = false;
    for (online::CentralEvent& e : m_central->poll()) {
        changed = true;
        switch (e.kind) {
        case online::CentralEvent::Kind::Providers: {
            static const std::map<std::string, std::string> kLabels = {
                {"github", "GitHub"}, {"google", "Google"}, {"fake", "Test sign-in"}};
            m_account.providers.clear();
            m_providerIds.clear();
            for (const std::string& id : e.providers) {
                const auto label = kLabels.contains(id) ? kLabels.at(id) : id;
                m_account.providers.push_back(label);
                m_providerIds[label] = id;
            }
            if (!m_central->signedIn())
                m_account.note = m_account.providers.empty() ? "This account service offers no sign-in" : "";
            m_account.noteBad = false;
            break;
        }
        case online::CentralEvent::Kind::Waiting:
            m_account.waiting = true;
            m_account.note = e.text;
            m_account.noteBad = false;
            break;
        case online::CentralEvent::Kind::SignedIn:
            m_account.waiting = false;
            m_account.name = e.account.displayName;
            m_account.note.clear();
            m_account.noteBad = false;
            m_accountId = e.account.id;
            m_accountName = e.account.displayName;
            m_ui.setFriendsAvailable(true);
            m_presenceAt = -1e9;
            TG_INFO("signed in as {} (account {})", e.account.displayName, e.account.id);
            break;
        case online::CentralEvent::Kind::SignedOut:
            forgetFriends();
            m_account.waiting = false;
            m_account.name.clear();
            m_account.note = e.text;
            m_account.noteBad = false;
            TG_INFO("signed out{}", e.text.empty() ? "" : ": " + e.text);
            break;
        case online::CentralEvent::Kind::Failed:
            m_account.waiting = false;
            m_account.note = e.text;
            m_account.noteBad = true;
            TG_WARN("account service: {}", e.text);
            break;
        case online::CentralEvent::Kind::Servers:
            m_servers = std::move(e.servers);
            m_account.servers.clear();
            for (const online::ListedServer& s : m_servers) {
                ui::ServerRow row;
                row.name = s.name;
                row.official = s.official;
                row.detail = std::format("{} of {} players - {} room{} - {}:{}", s.players, s.maxPlayers,
                                         s.rooms.size(), s.rooms.size() == 1 ? "" : "s", s.address, s.port);
                m_account.servers.push_back(std::move(row));
            }
            m_account.serversNote = m_servers.empty() ? "No servers are listed right now" : "";
            break;
        case online::CentralEvent::Kind::Ticket:
            m_ticket = std::move(e.ticket);
            break;
        case online::CentralEvent::Kind::JoinFailed:
            m_joinFailure = e.text.empty() ? std::string("the account service gave no ticket") : e.text;
            break;
        case online::CentralEvent::Kind::Claimed:
            m_account.note = e.text;
            m_account.noteBad = false;
            TG_INFO("account service: {}", e.text);
            break;
        case online::CentralEvent::Kind::Friends:
        case online::CentralEvent::Kind::Presence:
        case online::CentralEvent::Kind::FriendChat:
        case online::CentralEvent::Kind::FriendChatRefused:
        case online::CentralEvent::Kind::FriendNotice:
        case online::CentralEvent::Kind::Social:
            onFriendsEvent(e);
            break;
        case online::CentralEvent::Kind::Stats:
        case online::CentralEvent::Kind::StatsFailed:
            onStatsEvent(e);
            break;
        }
    }
    updatePresence();
    // The server list, while the main menu is up.
    if (!inGame() && monotonicSeconds() - m_serversAt > 30.0) {
        m_serversAt = monotonicSeconds();
        m_central->listServers();
    }
    if (changed)
        m_ui.setAccount(m_account);
}

bool Game::fetchTicket(const net::PublicKey& connectionKey, std::string* error)
{
    if (!m_central) {
        *error = "no account service is set (--central URL); to join a local server, choose \"Local server, no "
                 "auth\" (or --no-auth)";
        return false;
    }
    m_ticket.reset();
    m_joinFailure.clear();
    m_serverId = 0;
    if (m_options.serverId != 0)
        m_central->join(m_options.serverId, connectionKey);
    else
        m_central->join(std::format("{}:{}", m_options.connectHost,
                                    m_options.port ? m_options.port : net::kDefaultPort),
                        connectionKey);
    const double deadline = monotonicSeconds() + kConnectTimeoutSeconds;
    while (!m_ticket && m_joinFailure.empty()) {
        if (monotonicSeconds() > deadline) {
            *error = "the account service didn't answer in time";
            return false;
        }
        SDL_PumpEvents();
        pollCentral();
        drawLoading("Asking the account service to let you in...", -1.0f);
        SDL_Delay(10);
    }
    if (!m_ticket) {
        *error = m_joinFailure;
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

void Game::applyGraphicsQuality(render::Quality quality)
{
    m_renderer.setQuality(quality);
    std::string label = render::qualityName(quality);
    label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
    m_ui.setGraphicsQuality(label);
    applyEffects();
}

void Game::applyVolumes()
{
    m_audio.setVolumes(m_settings.masterVolume, m_settings.effectsVolume, m_settings.enginesVolume,
                       m_settings.interfaceVolume);
    const auto percent = [](float v) { return static_cast<int>(std::lround(v * 100.0f)); };
    m_ui.setVolumes(percent(m_settings.masterVolume), percent(m_settings.effectsVolume),
                    percent(m_settings.enginesVolume), percent(m_settings.interfaceVolume));
}

void Game::applyEffects()
{
    render::EffectSettings effects = render::effectsFor(m_renderer.quality());
    for (const auto& [name, on] : m_settings.effectOverrides)
        if (bool* flag = render::effectSwitch(effects, name))
            *flag = on;
    m_renderer.setEffects(effects);
    m_ui.setEffectSwitches(effects.bloom, effects.fxaa, effects.ssao, effects.lights, effects.decals);
}

void Game::saveSettings()
{
    m_settings.playerName = m_options.playerName;
    m_settings.reticleOnHit = m_options.reticleOnHit;
    m_settings.reticleDistance = m_options.reticleDistance;
    if (!game::saveClientSettings(m_settingsFile, m_settings))
        TG_WARN("could not save {}", m_settingsFile.generic_string());
}

bool Game::connect(std::string* error)
{
    m_transport = std::make_unique<net::EnetClientTransport>();
    if (m_options.link.enabled()) {
        m_transport->setLinkSimulation(m_options.link);
        TG_WARN("link simulation: {} ms latency, {} ms jitter, {}% loss", m_options.link.latencyMs,
                m_options.link.jitterMs, m_options.link.lossPercent);
    }
    // Through the account service, the server must prove the key it gave,
    // and the ticket (bound to this connection's key) says who we are. A
    // local no-auth server takes us on our word.
    std::optional<net::PublicKey> expected;
    std::vector<std::uint8_t> ticket;
    m_serverId = 0;
    if (!m_options.noAuth) {
        if (!fetchTicket(m_transport->prepareKey(), error))
            return false;
        expected = m_ticket->key;
        ticket = std::move(m_ticket->ticket);
    }
    const std::uint16_t port = m_options.port ? m_options.port : net::kDefaultPort;
    if (!m_transport->connect(m_options.connectHost, port, expected)) {
        *error = "cannot connect to " + m_options.connectHost;
        return false;
    }
    TG_INFO("connecting to {}:{}", m_options.connectHost, port);
    m_serverAddress = m_options.port ? std::format("{}:{}", m_options.connectHost, port) : m_options.connectHost;
    drawLoading("Connecting to " + m_serverAddress + "...", -1.0f);

    net::Hello hello;
    hello.protocolVersion = net::kProtocolVersion;
    hello.playerName = m_options.playerName;
    hello.room = m_options.room;
    hello.ticket = std::move(ticket);
    hello.loadout = game::toWire(*buildLoadout(error));
    m_session = std::make_unique<game::ClientSession>(m_defs, hello);

    // Wait for the handshake (keeping the window responsive).
    const double deadline = monotonicSeconds() + kConnectTimeoutSeconds;
    while (m_session->state() == game::ClientSession::State::Connecting) {
        if (monotonicSeconds() > deadline) {
            *error = "timed out connecting to " + m_options.connectHost;
            return false;
        }
        SDL_PumpEvents();
        if (!pumpNetwork(10, error))
            return false;
    }
    if (m_session->state() == game::ClientSession::State::Rejected) {
        *error = "server rejected us: " + m_session->rejectReason();
        return false;
    }
    m_roomChangesSeen = m_session->roomChanges();
    if (!enterRoom(error))
        return false;
    if (!m_keyWarning.empty())
        notify(ui::MessageKind::Bad, "Server key changed: " + m_keyWarning);
    return true;
}

bool Game::enterRoom(std::string* error)
{
    // Fetch what the manifest lists, then join.
    m_content.reset();
    m_modelKeys.clear();
    if (!fetchContent(error))
        return false;
    m_modelKeys.clear(); // anything drawn while it downloaded
    const net::Welcome& welcome = m_session->welcome();
    std::optional<sim::CompiledMap> map;
    if (m_content) {
        map = sim::loadCompiledMap(m_content->file(0), error);
        if (!map) {
            *error = "the server's map: " + *error;
            return false;
        }
    } else if (!loadMap(welcome.mapName, map, error)) { // a server without a manifest: we need the map ourselves
        return false;
    }
    const auto hash = game::hashGameContent(m_dataDir, m_defs, *map);
    if (!hash || *hash != welcome.contentHash) {
        *error = m_content ? "game rules (data/defs) differ from the server's"
                           : "game data differs from the server's (map '" + welcome.mapName + "')";
        return false;
    }
    m_transport->send(m_session->start(map->map), true);
    const double joinDeadline = monotonicSeconds() + kConnectTimeoutSeconds;
    while (m_session->state() == game::ClientSession::State::Joining) {
        if (monotonicSeconds() > joinDeadline) {
            *error = "timed out joining";
            return false;
        }
        drawLoading("Joining " + map->map.name + "...", -1.0f);
        if (!pumpNetwork(10, error))
            return false;
    }
    if (m_session->state() != game::ClientSession::State::Playing) {
        *error = "server rejected us: " + m_session->rejectReason();
        return false;
    }
    m_clock = FixedTimestep(static_cast<double>(welcome.tickRate));
    TG_INFO("joined as client {}, tank {} ({} teams{})", welcome.clientId, m_session->localTankId(),
            int{welcome.teams}, welcome.friendlyFire ? ", friendly fire" : "");
    if (m_central && m_central->signedIn() && m_serverId != 0) {
        sendBlockList();
        if (!m_ui.roomsOpen()) // the room's name, for friends to see
            m_transport->send(m_session->roomListRequest(false), true);
        m_presenceAt = -1e9;
    }
    return true;
}

bool Game::pumpNetwork(std::uint32_t waitMs, std::string* error)
{
    m_netEvents.clear();
    m_transport->poll(m_netEvents, waitMs);
    for (const auto& ev : m_netEvents) {
        if (ev.type == net::TransportEvent::Type::Connected) {
            checkServerKey();
            m_transport->send(m_session->helloPacket(), true);
        } else if (ev.type == net::TransportEvent::Type::Disconnected) {
            if (m_session->state() == game::ClientSession::State::Rejected)
                return true; // the caller reports the reason
            *error = ev.reason.empty() ? std::string("server closed the connection") : ev.reason;
            return false;
        } else if (!m_content || !m_content->onPacket(ev.bytes)) {
            m_session->onPacket(ev.bytes);
        }
    }
    return true;
}

void Game::checkServerKey()
{
    const auto& key = m_transport->serverIdentity();
    if (!key)
        return;
    const std::string where =
        std::format("{}:{}", m_options.connectHost, m_options.port ? m_options.port : net::kDefaultPort);
    const std::string hex = net::toHex(*key);
    m_serverFingerprint = net::fingerprint(*key);
    std::string& known = m_settings.knownServers[where];
    m_keyWarning.clear();
    if (known.empty()) {
        TG_INFO("{}: first visit, server key {}", where, m_serverFingerprint);
    } else if (known != hex) {
        const auto before = net::publicKeyFromHex(known);
        m_keyWarning = std::format("{} has a different key than last time ({} -> {}). It may have been reinstalled, "
                                   "or this may not be the same server.",
                                   where, before ? net::fingerprint(*before) : std::string("?"), m_serverFingerprint);
        TG_WARN("{}", m_keyWarning);
    } else {
        TG_INFO("{}: server key {} (as before)", where, m_serverFingerprint);
    }
    if (known != hex) {
        known = hex;
        saveSettings();
    }
}

bool Game::fetchContent(std::string* error)
{
    const net::Welcome& welcome = m_session->welcome();
    if (welcome.manifest.empty())
        return true;

    if (!m_cache) {
        std::filesystem::path dir = m_options.cacheDir;
        if (dir.empty()) {
            char* pref = SDL_GetPrefPath(kGameName, kGameName);
            dir = pref ? std::filesystem::path(pref) / "cache" : m_dataDir.parent_path() / "cache";
            SDL_free(pref);
        }
        m_cache = std::make_unique<game::ContentCache>(dir);
    }
    // Our own data counts when it is exactly the server's: stock maps and models need no download.
    const auto local = [this](const net::ManifestEntry& e) -> std::optional<std::vector<std::uint8_t>> {
        if (e.kind == net::ManifestEntry::Kind::Map) {
            const auto file = m_dataDir / "maps" / (e.name + ".json");
            std::error_code ec;
            if (!std::filesystem::exists(file, ec))
                return std::nullopt;
            auto compiled = sim::compileMapFile(file);
            return compiled ? std::optional(std::move(compiled->bytes)) : std::nullopt;
        }
        std::ifstream in(sim::modelFile(m_dataDir / "models", e.name), std::ios::binary);
        if (!in)
            return std::nullopt;
        return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    m_content = std::make_unique<game::ContentDownload>(welcome.manifest, local, m_cache.get());
    m_modelKeys.clear(); // models by name now come from this manifest
    const auto request = m_content->begin();
    if (!request) {
        *error = "bad content from the server: " + m_content->error();
        return false;
    }
    if (request->empty())
        return true;
    TG_INFO("downloading {} file{} ({} KB) from the server into {}", m_content->filesToDownload(),
            m_content->filesToDownload() == 1 ? "" : "s", (m_content->bytesToDownload() + 1023) / 1024,
            m_cache->dir().string());
    m_transport->send(*request, true);

    // Give up only when nothing arrives for a while, not on a slow but steady download.
    constexpr double kStallSeconds = 15.0;
    double lastProgressAt = monotonicSeconds();
    std::uint64_t lastBytes = 0;
    while (!m_content->done()) {
        if (m_content->failed()) {
            *error = "download failed: " + m_content->error();
            return false;
        }
        if (m_session->state() == game::ClientSession::State::Rejected) {
            *error = "server rejected us: " + m_session->rejectReason();
            return false;
        }
        if (m_content->bytesDownloaded() != lastBytes) {
            lastBytes = m_content->bytesDownloaded();
            lastProgressAt = monotonicSeconds();
        } else if (monotonicSeconds() - lastProgressAt > kStallSeconds) {
            *error = "download stalled";
            return false;
        }
        drawLoading(std::format("Downloading {}: {} / {} KB", welcome.mapName, (m_content->bytesDownloaded() + 1023) / 1024,
                                (m_content->bytesToDownload() + 1023) / 1024),
                    m_content->progress());
        if (!pumpNetwork(5, error))
            return false;
    }
    if (!m_content->warning().empty())
        TG_WARN("content cache: {}", m_content->warning());
    TG_INFO("download complete");
    return true;
}

void Game::drawLoading(const std::string& text, float progress)
{
    SDL_PumpEvents();
    ui::HudState hud;
    hud.notice = text;
    m_ui.update(1.0f / 60.0f, hud);
    if (progress >= 0.0f) {
        const glm::vec2 size = glm::vec2(m_renderer.pixelSize());
        const glm::vec2 barMin{size.x * 0.3f, size.y * 0.6f};
        const glm::vec2 barMax{size.x * 0.7f, size.y * 0.6f + 14.0f};
        m_renderer.drawRect(barMin - 2.0f, barMax + 2.0f, {0.0f, 0.0f, 0.0f, 0.6f});
        m_renderer.drawRect(barMin, {barMin.x + (barMax.x - barMin.x) * std::clamp(progress, 0.0f, 1.0f), barMax.y},
                            {0.35f, 0.75f, 1.0f, 0.9f});
    }
    m_renderer.render(glm::mat4(1.0f), glm::vec3(0.0f));
}

const sim::World& Game::world() const
{
    return m_session ? *m_session->world() : *m_world;
}

std::uint32_t Game::localTankId() const
{
    return m_session ? m_session->localTankId() : m_offlineTankId;
}

int Game::teamCount() const
{
    return world().rules().teams;
}

bool Game::isEnemy(const sim::Tank& me, std::uint32_t otherId, int otherTeam) const
{
    return world().isEnemy(me.team, me.id, otherTeam, otherId);
}

bool Game::matchPlaying() const
{
    return m_session ? m_match.phase == sim::MatchPhase::Playing : m_world->playing();
}

std::string Game::tankName(std::uint32_t id) const
{
    for (const sim::Tank& t : m_viewTanks)
        if (t.id == id && !t.name.empty())
            return t.name;
    if (const sim::Tank* t = world().findTank(id); t && !t->name.empty())
        return t->name;
    return std::format("tank {}", id);
}

void Game::notify(ui::MessageKind kind, const std::string& text)
{
    if (kind == ui::MessageKind::Bad)
        TG_WARN("{}", text);
    else
        TG_INFO("{}", text);
    m_ui.pushMessage(text, kind);
}

const sim::Tank* Game::localTank() const
{
    return m_session ? m_session->predictedTank() : m_world->findTank(m_offlineTankId);
}

void Game::requestLoadout(const sim::Loadout& loadout, const std::string& label)
{
    if (std::string why = sim::validateLoadout(m_defs, loadout); !why.empty()) {
        notify(ui::MessageKind::Bad, label + ": " + why);
        return;
    }
    if (m_session) {
        m_transport->send(m_session->loadoutRequest(loadout), true);
        TG_INFO("requested loadout: {}", label);
        return;
    }
    switch (m_world->requestLoadout(m_offlineTankId, loadout)) {
    case sim::LoadoutChange::Applied:
        break; // reported by the LoadoutChanged event
    case sim::LoadoutChange::Pending:
        notify(ui::MessageKind::Info, label + " will be fitted when you respawn, or in your spawn zone once you are out of combat");
        break;
    case sim::LoadoutChange::Invalid:
        notify(ui::MessageKind::Bad, label + " refused");
        break;
    case sim::LoadoutChange::Refused:
        notify(ui::MessageKind::Bad, label + ": not allowed by this room's rules");
        break;
    }
}

void Game::toggleLoadoutScreen()
{
    if (m_ui.loadoutOpen()) {
        m_ui.closeLoadout();
        return;
    }
    const sim::Tank* me = localTank();
    if (!me || !me->chassis)
        return;
    const bool now = me->alive && world().inSpawnZone(*me);
    m_ui.openLoadout(me->loadout, now ? "You are in your spawn zone: changes apply as soon as you deploy."
                                      : "Changes apply when you respawn or return to your spawn zone.");
    setMouseCaptured(false);
}

void Game::setMouseCaptured(bool captured)
{
    m_mouseCaptured = captured;
    SDL_SetWindowRelativeMouseMode(m_window, captured);
}

void Game::handleEvent(const SDL_Event& event)
{
    if (event.type == SDL_EVENT_QUIT) {
        m_quit = true;
        return;
    }
    SDL_Event copy = event;
    const bool wasOpen = m_ui.overlayOpen();
    const bool tab = event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_TAB && !event.key.repeat;
    if (tab && inGame() && (m_ui.loadoutOpen() || !m_ui.overlayOpen())) {
        toggleLoadoutScreen();
    } else if (m_ui.handleEvent(copy)) {
        // Closed with Esc, Cancel or Deploy: back to driving.
        if (wasOpen && !m_ui.overlayOpen() && inGame() && !m_options.autopilot)
            setMouseCaptured(true);
        return;
    }
    if (m_ui.overlayOpen() || !inGame())
        return;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
        if (event.key.key == SDLK_ESCAPE && !event.key.repeat) {
            setMouseCaptured(false);
            const std::string where = m_session ? std::format("{} on {}, {}", sim::modeName(world().rules().mode),
                                                              world().map().name, m_serverAddress)
                                                : std::format("Offline: {} on {}", practice() ? "practice"
                                                                                              : sim::modeName(world().rules().mode),
                                                              world().map().name);
            m_ui.showGameMenu(where, m_session != nullptr, inLobby());
        } else if (!event.key.repeat && (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER)) {
            if (m_session)
                m_ui.openChat();
            else
                notify(ui::MessageKind::Info, "Chat needs a server");
        } else if (!event.key.repeat && event.key.key == SDLK_B) {
            m_sideList = !m_sideList;
        } else if (!event.key.repeat && event.key.key == SDLK_P) {
            m_perfVisible = !m_perfVisible;
            m_nextGpuTiming = m_time;
        } else if (!event.key.repeat && event.key.key == SDLK_R) {
            m_options.reticleOnHit = !m_options.reticleOnHit;
            notify(ui::MessageKind::Info, m_options.reticleOnHit
                                              ? "Crosshair: on what the barrel hits"
                                              : std::format("Crosshair: fixed at {:.0f} m", m_options.reticleDistance));
            saveSettings();
        } else if (!event.key.repeat && event.key.key >= SDLK_F1 && event.key.key <= SDLK_F4) {
            const auto it = m_defs.presets.find(kPresetKeys[event.key.key - SDLK_F1]);
            if (it != m_defs.presets.end())
                requestLoadout(it->second.loadout, it->second.name);
        } else if (!event.key.repeat && event.key.key >= SDLK_F5 && event.key.key <= SDLK_F7) {
            const char* chassis = kChassisKeys[event.key.key - SDLK_F5];
            requestLoadout(m_defs.defaultLoadout(chassis), std::string(chassis) + " starter");
        } else if (!event.key.repeat && m_session && event.key.key == SDLK_F8) {
            openRooms();
        } else if (!event.key.repeat && event.key.key == SDLK_F9) {
            openFriends();
        } else if (!event.key.repeat && m_session && event.key.key == SDLK_F10) {
            m_transport->send(m_session->leaveRoom(), true);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (!m_mouseCaptured && !m_options.autopilot && !wasOpen)
            setMouseCaptured(true);
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (m_mouseCaptured)
            setMouseCaptured(false);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (m_mouseCaptured) {
            m_aimYaw = wrapAngle(m_aimYaw - event.motion.xrel * kMouseSensitivity);
            m_aimPitch = std::clamp(m_aimPitch - event.motion.yrel * kMouseSensitivity, kMinPitch, kMaxPitch);
        }
        break;
    default:
        break;
    }
}

sim::TankInput Game::sampleInput()
{
    sim::TankInput input;
    input.aimYaw = m_aimYaw;
    input.aimPitch = m_aimPitch;

    if (m_options.autopilot && matchPlaying()) {
        input.forward = 0.6f;
        input.turn = 0.25f;
        m_aimYaw = wrapAngle(m_aimYaw + 0.004f);
        input.fire = true;
        input.fireAlt = std::fmod(m_time, 3.0f) < 0.5f;
        input.active = std::fmod(m_time, 5.0f) < 1.0f;
        return input;
    }
    if (!m_mouseCaptured || m_ui.overlayOpen() || !matchPlaying())
        return input; // also frozen between matches (the server ignores input then)

    const bool* keys = SDL_GetKeyboardState(nullptr);
    input.forward = (keys[SDL_SCANCODE_W] || keys[SDL_SCANCODE_UP] ? 1.0f : 0.0f) -
                    (keys[SDL_SCANCODE_S] || keys[SDL_SCANCODE_DOWN] ? 1.0f : 0.0f);
    input.turn = (keys[SDL_SCANCODE_A] || keys[SDL_SCANCODE_LEFT] ? 1.0f : 0.0f) -
                 (keys[SDL_SCANCODE_D] || keys[SDL_SCANCODE_RIGHT] ? 1.0f : 0.0f);
    input.active = keys[SDL_SCANCODE_SPACE];
    const SDL_MouseButtonFlags buttons = SDL_GetMouseState(nullptr, nullptr);
    input.fire = (buttons & SDL_BUTTON_LMASK) != 0;
    input.fireAlt = (buttons & SDL_BUTTON_RMASK) != 0;
    return input;
}

void Game::emitThrust(const glm::vec3& at, const glm::vec3& dir, render::Thrust style, float scale)
{
    const float reach = 4.0f * scale + 0.5f;
    const float ground = std::min(world().raycastStatic(at, dir, reach), reach);
    m_explosions.thrust(at, dir, style, m_frameDt, ground >= reach ? std::numeric_limits<float>::infinity() : ground,
                        scale);
    render::Explosions::drawFlame(m_renderer, {m_puff, m_cube}, at, dir, style, m_time, scale);
}

void Game::shakeFrom(const glm::vec3& position, float strength, float range)
{
    const float distance = glm::distance(position, m_lastCameraPos);
    m_shake = std::max(m_shake, strength * std::clamp(1.0f - distance / range, 0.0f, 1.0f));
}

glm::vec3 Game::shakeOffset() const
{
    // A jitter that dies away with the square of the shake, so small ones are slight.
    const float amplitude = 0.35f * m_shake * m_shake;
    const float t = m_time;
    return amplitude * glm::vec3(std::sin(t * 37.0f), 0.7f * std::sin(t * 43.0f + 1.0f), std::sin(t * 31.0f + 2.0f));
}

glm::vec3 Game::weaponColor(std::uint16_t weaponIndex) const
{
    const sim::WeaponDef* w = m_defs.weaponByIndex(weaponIndex);
    return w ? w->color : glm::vec3(1.0f, 0.8f, 0.4f);
}

void Game::consumeEvents(const std::vector<sim::SimEvent>& events)
{
    using Type = sim::SimEvent::Type;
    const std::uint32_t me = localTankId();
    for (const sim::SimEvent& e : events) {
        playSound(e);
        const glm::vec3 wc = weaponColor(e.weapon);
        switch (e.type) {
        case Type::ShotFired: {
            m_explosions.burst(e.position, wc, render::Burst::Muzzle);
            m_lightPool.add(e.position, glm::mix(wc, glm::vec3(1.0f, 0.75f, 0.45f), 0.5f) * 30.0f, 7.0f, 0.09f);
            // Spent casings flick out of the breech, a little behind the
            // muzzle, to the gun's right and up.
            const sim::WeaponDef* w = m_defs.weaponByIndex(e.weapon);
            if (w && w->casingSize > 0.0f) {
                const sim::Tank* t = e.a != 0 ? world().findTank(e.a) : nullptr;
                const float yaw = t ? t->aimYaw : 0.0f;
                const glm::vec3 forward{std::sin(yaw), 0.0f, std::cos(yaw)};
                const glm::vec3 right{-std::cos(yaw), 0.0f, std::sin(yaw)};
                m_explosions.casing(e.position - forward * 1.2f + right * 0.4f,
                                    right + glm::vec3(0.0f, 0.6f, 0.0f) - forward * 0.2f,
                                    t ? t->velocity : glm::vec3(0.0f), w->casingSize, w->casingColor,
                                    w->casingMetal);
            }
            break;
        }
        case Type::ProjectileHit:
            m_explosions.impact(e.position, wc);
            m_lightPool.add(e.position, wc * 14.0f, 4.0f, 0.18f);
            m_decalPool.add(e.position, 0.8f);
            break;
        case Type::Explosion: {
            // A ring along the ground only if there is ground just below.
            const bool onGround =
                world().raycastStatic(e.position + glm::vec3(0, 0.3f, 0), glm::vec3(0, -1, 0), 1.5f) < 1.5f;
            m_explosions.blast(e.position, e.amount, onGround);
            shakeFrom(e.position, std::clamp(e.amount / 6.0f, 0.25f, 1.0f), 10.0f + e.amount * 4.0f);
            m_lightPool.add(e.position + glm::vec3(0, 0.5f, 0), glm::vec3(1.0f, 0.55f, 0.22f) * 90.0f,
                            std::max(e.amount * 3.0f, 6.0f), 0.5f);
            m_decalPool.add(e.position, std::clamp(e.amount * 0.7f, 1.0f, 4.0f));
            break;
        }
        case Type::Beam: {
            // The look follows what the beam does: it hurts (laser), marks
            // (designator) or mends (repair).
            const sim::WeaponDef* w = m_defs.weaponByIndex(e.weapon);
            Effect fx{Effect::Kind::Beam, e.position, e.end, glm::vec4(wc, 1.0f), 0.5f, 0.0f, 0.25f};
            if (w && w->damage <= 0.0f && w->heal > 0.0f) {
                fx.beam = render::BeamStyle::Repair;
                fx.size = 1.0f;
                fx.duration = 0.35f;
            } else if (w && w->damage <= 0.0f) {
                fx.beam = render::BeamStyle::Designator;
                fx.size = 0.12f;
                fx.duration = 0.3f;
            }
            m_effects.push_back(fx);
            // A glow at the muzzle and where it lands; a laser that strikes
            // something throws sparks and leaves a scorch.
            const float glow = fx.beam == render::BeamStyle::Repair ? 0.8f : fx.size * 2.5f + 0.2f;
            m_effects.push_back({Effect::Kind::Glow, e.end, {}, glm::vec4(wc, 1.0f), glow, 0.0f, fx.duration});
            m_effects.push_back(
                {Effect::Kind::Glow, e.position, {}, glm::vec4(wc, 1.0f), glow * 0.6f, 0.0f, fx.duration * 0.6f});
            if (fx.beam == render::BeamStyle::Laser && w && glm::distance(e.position, e.end) < w->range - 0.5f) {
                m_explosions.impact(e.end, wc);
                m_decalPool.add(e.end, 0.5f);
            }
            break;
        }
        case Type::ShieldBlocked:
            m_shieldHits[e.a] = m_time; // the tank's shield flashes
            break;
        case Type::Healed:
            m_explosions.burst(e.position + glm::vec3(0, 0.5f, 0), {0.3f, 1.0f, 0.5f}, render::Burst::Heal);
            if (e.a == me && e.b != me)
                notify(ui::MessageKind::Good, std::format("Repaired {:.0f} HP", e.amount));
            break;
        case Type::AreaEffect:
            m_effects.push_back({Effect::Kind::Sphere, e.position, {}, glm::vec4(wc, 0.3f), e.amount * 2.0f, 0.0f, 0.6f});
            break;
        case Type::TankMarked:
            if (e.a == me)
                notify(ui::MessageKind::Bad, "You have been marked by a target designator");
            break;
        case Type::PickupCollected:
            m_explosions.burst(e.position, e.index == 0 ? glm::vec3(0.3f, 1.0f, 0.4f) : glm::vec3(1.0f, 0.85f, 0.2f),
                               render::Burst::Pickup);
            if (e.a == me)
                notify(ui::MessageKind::Good, e.index == 0 ? "Picked up armor" : "Picked up ammo");
            break;
        case Type::DroneDeployed:
            m_explosions.burst(e.position + glm::vec3(0, 0.6f, 0), {0.7f, 0.8f, 1.0f}, render::Burst::Drone);
            break;
        case Type::DroneDestroyed:
            m_explosions.targetDestroyed(e.position + glm::vec3(0, 0.6f, 0), {0.45f, 0.47f, 0.5f});
            break;
        case Type::LoadoutChanged:
            if (e.a == me)
                if (const sim::Tank* t = world().findTank(me))
                    notify(ui::MessageKind::Good, "Refitted: " + describe(*t));
            break;
        case Type::TargetDamaged:
            if (e.index < m_targetFlash.size())
                m_targetFlash[e.index] = 0.12f;
            if (e.b == me)
                m_hitMarker = 0.15f;
            break;
        case Type::TargetDestroyed:
            m_explosions.targetDestroyed(e.position, glm::vec3(m_looks.look("target").color));
            shakeFrom(e.position, 0.35f, 18.0f);
            break;
        case Type::TankDamaged:
            if (e.b == me)
                m_hitMarker = 0.15f;
            if (e.a == me)
                m_damageFlash = 0.25f;
            break;
        case Type::TankDestroyed:
            if (e.index != sim::SimEvent::kUnseen) { // out of sight: the kill list only
                // Bits of it in its team's paint (free-for-all: the hull's plain grey).
                const sim::Tank* dead = findById(m_viewTanks, e.a);
                if (!dead)
                    dead = world().findTank(e.a);
                const glm::vec3 paint =
                    dead && teamCount() > 1 ? teamColor(dead->team) : glm::vec3(0.42f, 0.44f, 0.4f);
                m_explosions.tankDestroyed(e.position, paint, 6.0f);
                shakeFrom(e.position, 1.0f, 40.0f);
                m_lightPool.add(e.position + glm::vec3(0, 1, 0), glm::vec3(1.0f, 0.5f, 0.2f) * 120.0f, 14.0f, 0.6f);
                // The wreck burns on a while.
                m_lightPool.add(e.position + glm::vec3(0, 1.6f, 0), glm::vec3(1.0f, 0.42f, 0.12f) * 22.0f, 8.0f, 6.0f,
                                true);
                m_decalPool.add(e.position, 3.2f);
            }
            if (e.b == me && e.a != me)
                notify(ui::MessageKind::Good, "You destroyed " + tankName(e.a));
            else if (e.a == me)
                notify(ui::MessageKind::Bad, e.b == me || e.b == 0 ? std::string("You were destroyed")
                                                                   : "Destroyed by " + tankName(e.b));
            else if (e.b != 0)
                notify(ui::MessageKind::Info, tankName(e.b) + " destroyed " + tankName(e.a));
            break;
        case Type::FlagTaken:
        case Type::FlagDropped:
        case Type::FlagReturned:
        case Type::FlagCaptured: {
            const int flagTeam = static_cast<int>(e.index);
            const sim::Tank* self = localTank();
            const bool ours = self && self->team == flagTeam;
            const std::string flag = std::string("the ") + sim::teamName(flagTeam) + " flag";
            const std::string who = e.a == me ? std::string("You") : tankName(e.a);
            if (e.type == Type::FlagTaken)
                notify(ours ? ui::MessageKind::Bad : ui::MessageKind::Good, who + " took " + flag);
            else if (e.type == Type::FlagDropped)
                notify(ours ? ui::MessageKind::Good : ui::MessageKind::Info, who + " dropped " + flag);
            else if (e.type == Type::FlagReturned)
                notify(ours ? ui::MessageKind::Good : ui::MessageKind::Info,
                       e.a == 0 ? "The " + flag.substr(4) + " went home" : who + " returned " + flag);
            else
                notify(ours ? ui::MessageKind::Bad : ui::MessageKind::Good, who + " captured " + flag + "!");
            m_explosions.burst(e.position, teamColor(flagTeam), render::Burst::Flag);
            break;
        }
        case Type::MatchEnded: {
            const sim::Tank* self = localTank();
            if (world().rules().teams <= 1)
                notify(e.a == me ? ui::MessageKind::Good : ui::MessageKind::Info,
                       e.a == 0 ? std::string("The match is a draw") : e.a == me ? std::string("You win the match!")
                                                                             : tankName(e.a) + " wins the match");
            else if (e.index == 0)
                notify(ui::MessageKind::Info, "The match is a draw");
            else
                notify(self && self->team == static_cast<int>(e.index) - 1 ? ui::MessageKind::Good : ui::MessageKind::Bad,
                       std::string(sim::teamName(static_cast<int>(e.index) - 1)) + " team wins the match");
            break;
        }
        case Type::MatchStarted:
            notify(ui::MessageKind::Info, std::format("Match {} - {}", e.index, sim::modeName(world().rules().mode)));
            break;
        default:
            break;
        }
    }
}

void Game::playSound(const sim::SimEvent& e)
{
    if (!m_audio.active())
        return;
    using Type = sim::SimEvent::Type;
    using audio::Sound;
    const std::uint32_t me = localTankId();
    switch (e.type) {
    case Type::ShotFired: {
        const auto [sound, pitch] = weaponSound(m_defs.weaponByIndex(e.weapon));
        // e.a == 0: a drone turret firing (quieter, a little higher).
        m_audio.play(sound, e.position, e.a == 0 ? 0.6f : 0.9f, e.a == 0 ? pitch * 1.15f : pitch);
        break;
    }
    case Type::ProjectileHit: {
        const sim::WeaponDef* w = m_defs.weaponByIndex(e.weapon);
        if (!w || w->splashRadius <= 0.0f) // splash weapons play an explosion instead
            m_audio.play(Sound::Impact, e.position, 0.6f);
        break;
    }
    case Type::Explosion:
        m_audio.play(Sound::Explosion, e.position, std::clamp(e.amount / 6.0f, 0.35f, 1.1f),
                     std::clamp(1.4f - e.amount / 12.0f, 0.8f, 1.3f));
        break;
    case Type::TankDamaged:
        if (e.b == me && e.a != me)
            m_audio.play2D(Sound::Hit, 0.35f, 1.2f); // hit confirmation
        else
            m_audio.play(Sound::Hit, e.position, e.a == me ? 0.9f : 0.6f);
        break;
    case Type::TankDestroyed:
        if (e.index != sim::SimEvent::kUnseen)
            m_audio.play(Sound::Explosion, e.position, 1.3f, 0.75f);
        break;
    case Type::TargetDestroyed:
    case Type::DroneDestroyed:
        m_audio.play(Sound::Explosion, e.position, 0.7f, 1.2f);
        break;
    case Type::ShieldBlocked:
        m_audio.play(Sound::Deflect, e.position, 0.8f);
        break;
    case Type::PickupCollected:
        if (e.a == me)
            m_audio.play2D(Sound::Pickup, 0.6f, e.index == 0 ? 1.0f : 1.2f);
        else
            m_audio.play(Sound::Pickup, e.position, 0.5f);
        break;
    case Type::DroneDeployed:
        m_audio.play(Sound::Deploy, e.position, 0.7f);
        break;
    case Type::LoadoutChanged:
        if (e.a == me)
            m_audio.play2D(Sound::Deploy, 0.6f, 1.3f);
        break;
    case Type::FlagTaken:
        m_audio.play2D(Sound::FlagTaken, 0.7f);
        break;
    case Type::FlagDropped:
        m_audio.play2D(Sound::FlagReturned, 0.5f, 0.8f);
        break;
    case Type::FlagReturned:
        m_audio.play2D(Sound::FlagReturned, 0.7f);
        break;
    case Type::FlagCaptured:
    case Type::MatchEnded:
        m_audio.play2D(Sound::FlagCaptured, 0.8f);
        break;
    case Type::MatchStarted:
        m_audio.play2D(Sound::MatchStart, 0.7f);
        break;
    default:
        break;
    }
}

void Game::stepOffline(double elapsedSeconds)
{
    const int ticks = m_clock.advance(elapsedSeconds);
    const float step = static_cast<float>(m_clock.stepSeconds());
    for (int i = 0; i < ticks; ++i) {
        m_prevTanks = m_world->tanks();
        m_prevProjectiles = m_world->projectiles();
        m_world->setInput(m_offlineTankId, sampleInput());
        m_world->step(step);
        m_offlineVisibility.update(*m_world, m_world->events(), step);
        consumeEvents(m_world->events());
        const sim::Tank* self = m_world->findTank(m_offlineTankId);
        for (const sim::ScriptMessage& m : m_world->takeScriptMessages())
            if (m.to == sim::ScriptMessage::To::All || (m.to == sim::ScriptMessage::To::Tank && m.tank == m_offlineTankId) ||
                (m.to == sim::ScriptMessage::To::Team && self && self->team == m.team))
                notify(ui::MessageKind::Info, m.text);
    }
}

game::RadarView Game::currentRadar() const
{
    if (m_session)
        return m_session->radar();
    return game::toRadarView(game::buildRadar(*m_world, m_offlineVisibility, m_offlineTankId));
}

void Game::drawRadar(const game::ClientView& view, const game::RadarView& radar, const sim::Tank& player, float scale)
{
    // Bottom-right, above the key hints. Heading-up: where the turret points is up.
    constexpr float kRange = 100.0f; // metres from the centre to the edge
    const glm::vec2 screen = glm::vec2(m_renderer.pixelSize());
    const float half = 100.0f * scale;
    const glm::vec2 centre{screen.x - half - 16.0f * scale, screen.y - half - 40.0f * scale};
    const glm::vec2 lo = centre - glm::vec2(half), hi = centre + glm::vec2(half);
    const float ppm = half / kRange;

    const glm::vec3 forward = sim::forwardFromYaw(player.aimYaw);
    const glm::vec3 right{-forward.z, 0.0f, forward.x}; // screen-right when looking along forward
    auto toPixel = [&](const glm::vec3& world) {
        const glm::vec3 rel = world - player.position;
        return centre + glm::vec2(glm::dot(rel, right), -glm::dot(rel, forward)) * ppm;
    };
    auto toPixelVec = [&](const glm::vec3& w) { return glm::vec2(glm::dot(w, right), -glm::dot(w, forward)) * ppm; };
    // A heading-aligned square of `size` pixels centred on `p`.
    auto marker = [&](glm::vec2 p, float yaw, float size, const glm::vec4& color) {
        const glm::vec2 u = glm::normalize(toPixelVec(sim::rotateY({1, 0, 0}, yaw))) * size;
        const glm::vec2 v = glm::normalize(toPixelVec(sim::rotateY({0, 0, 1}, yaw))) * size;
        m_renderer.drawQuad(p - 0.5f * (u + v), u, v, color);
    };
    auto nose = [&](glm::vec2 p, float yaw, float size, const glm::vec4& color) {
        const glm::vec2 dir = glm::normalize(toPixelVec(sim::forwardFromYaw(yaw)));
        marker(p + dir * size, yaw, size * 0.5f, color);
    };

    // A filled disc of `radius` pixels, as horizontal strips that don't overlap
    // (so a see-through one is even).
    auto disc = [&](glm::vec2 p, float radius, const glm::vec4& color) {
        const int strips = std::clamp(static_cast<int>(radius), 3, 40);
        const float h = 2.0f * radius / static_cast<float>(strips);
        for (int i = 0; i < strips; ++i) {
            const float y = -radius + (static_cast<float>(i) + 0.5f) * h;
            const float w = std::sqrt(std::max(radius * radius - y * y, 0.0f));
            m_renderer.drawRect({p.x - w, p.y + y - 0.5f * h}, {p.x + w, p.y + y + 0.5f * h}, color);
        }
    };
    // A pickup: a diamond, with a dark edge so it reads over floors and walls.
    auto diamond = [&](glm::vec2 p, float size, const glm::vec4& color) {
        const glm::vec2 u = glm::vec2(0.7071f, 0.7071f) * size, v{-u.y, u.x};
        const float edge = 1.4f;
        m_renderer.drawQuad(p - 0.5f * edge * (u + v), u * edge, v * edge, {0.0f, 0.0f, 0.0f, 0.7f});
        m_renderer.drawQuad(p - 0.5f * (u + v), u, v, color);
    };

    m_renderer.drawRect(lo, hi, {0.05f, 0.07f, 0.09f, 0.88f});
    m_renderer.setClip(lo, hi);
    // Spawn zones underneath everything: faint discs in their team's colour
    // (white in free-for-all), with a brighter dot where tanks appear.
    const bool teams = teamCount() > 1;
    for (const sim::SpawnPoint& sp : world().spawnPoints()) {
        const glm::vec3 rgb = teams ? teamColor(sp.team) : glm::vec3(0.85f);
        const glm::vec2 p = toPixel(sp.position);
        disc(p, std::max(sp.radius * ppm, 4.0f * scale), glm::vec4(rgb, 0.2f));
        disc(p, 2.0f * scale, glm::vec4(rgb, 0.7f));
    }
    for (const sim::Solid& s : world().solids()) {
        const sim::CollisionShape& b = s.shape;
        // Footprints: boxes and ramps as their rectangles (ramps a little
        // dimmer, since you can drive over them), cylinders as octagons;
        // movers tinted, so lifts and doors stand out.
        const bool cylinder = b.kind == sim::ShapeKind::Cylinder;
        const glm::vec4 color = s.mover >= 0                         ? glm::vec4(0.62f, 0.55f, 0.36f, 0.85f)
                                : b.kind == sim::ShapeKind::Ramp ? glm::vec4(0.42f, 0.45f, 0.48f, 0.8f)
                                                                 : glm::vec4(0.55f, 0.58f, 0.62f, 0.8f);
        const float extent = cylinder ? 0.8284f : 1.0f; // an octagon's square sides
        const float turns[] = {0.0f, glm::quarter_pi<float>()};
        for (int i = 0; i < (cylinder ? 2 : 1); ++i) {
            const float turn = turns[i];
            const glm::vec3 ax = sim::rotateY({1, 0, 0}, b.yaw + turn) * (2.0f * b.half.x * extent);
            const glm::vec3 az = sim::rotateY({0, 0, 1}, b.yaw + turn) * (2.0f * b.half.z * extent);
            const glm::vec3 corner = glm::vec3(b.base.x, 0.0f, b.base.z) - 0.5f * (ax + az);
            m_renderer.drawQuad(toPixel(corner), toPixelVec(ax), toPixelVec(az), color);
        }
    }
    // Pickups on the ground now (the same colours as the fallback cubes:
    // green armor, yellow ammo); a taken one is gone until it comes back.
    for (const sim::Pickup& p : view.pickups)
        diamond(toPixel(p.position), 5.0f * scale,
                p.type == sim::PickupType::Armor ? glm::vec4(0.25f, 0.9f, 0.35f, 1.0f) : glm::vec4(1.0f, 0.8f, 0.2f, 1.0f));
    for (const sim::Flag& f : view.flags)
        marker(toPixel(f.position), 0.0f, 5.0f * scale, glm::vec4(teamColor(f.team), 1.0f));

    const bool ffa = !teams;
    for (const game::RadarBlip& b : radar.blips) {
        const sim::Tank* t = findById(view.tanks, b.id);
        const int team = t ? t->team : 0;
        const bool enemy = !(b.flags & sim::kContactTeammate);
        glm::vec3 rgb = ffa ? glm::vec3(1.0f, 0.3f, 0.25f) : teamColor(team);
        // Only reported (not in your own sight): dimmer.
        const float alpha = (b.flags & (sim::kContactSeen | sim::kContactTeammate)) ? 1.0f : 0.55f;
        const glm::vec2 p = toPixel(b.position);
        if (b.flags & sim::kContactCarrier)
            marker(p, b.heading, 13.0f * scale, {1.0f, 0.9f, 0.2f, 0.9f});
        if (enemy && (b.flags & sim::kContactMarked))
            marker(p, b.heading, 11.0f * scale, {1.0f, 0.55f, 0.1f, 0.9f});
        if (enemy && (b.flags & sim::kContactFired) && std::fmod(m_time, 0.4f) < 0.2f)
            rgb = glm::vec3(1.0f);
        marker(p, b.heading, 7.0f * scale, glm::vec4(rgb, alpha));
        nose(p, b.heading, 4.0f * scale, glm::vec4(rgb, alpha));
    }
    // You, in the middle.
    marker(centre, player.hullYaw, 8.0f * scale, {1.0f, 1.0f, 1.0f, 1.0f});
    nose(centre, player.hullYaw, 4.5f * scale, {1.0f, 1.0f, 1.0f, 1.0f});

    if (radar.jammed) { // static
        std::uint32_t seed = static_cast<std::uint32_t>(m_time * 30.0f) * 2654435761u;
        for (int i = 0; i < 90; ++i) {
            seed = seed * 1664525u + 1013904223u;
            const float x = static_cast<float>((seed >> 8) % 1000) / 1000.0f;
            seed = seed * 1664525u + 1013904223u;
            const float y = static_cast<float>((seed >> 8) % 1000) / 1000.0f;
            const glm::vec2 q = lo + glm::vec2(x, y) * (hi - lo);
            m_renderer.drawRect(q, q + glm::vec2(6.0f, 2.0f) * scale, {0.8f, 0.8f, 0.8f, 0.5f});
        }
    }
    m_renderer.clearClip();

    const glm::vec4 frame{0.8f, 0.85f, 0.9f, 0.7f};
    const float w = 1.5f * scale;
    m_renderer.drawRect(lo, {hi.x, lo.y + w}, frame);
    m_renderer.drawRect({lo.x, hi.y - w}, hi, frame);
    m_renderer.drawRect(lo, {lo.x + w, hi.y}, frame);
    m_renderer.drawRect({hi.x - w, lo.y}, hi, frame);
}

void Game::resetRoomView()
{
    const sim::Map& map = world().map();
    const int size = static_cast<int>(std::ceil(std::max(map.size.x, map.size.y) * 2.0f));
    auto ground = m_groundMeshes.find(size);
    if (ground == m_groundMeshes.end())
        ground = m_groundMeshes.emplace(size, m_renderer.createMesh(render::makeGroundPlane(static_cast<float>(size))))
                     .first;
    m_ground = ground->second;
    m_targetFlash.assign(world().targets().size(), 0.0f);
    m_match = {};
    m_flags.clear();
    m_viewTanks.clear();
    m_effects.clear();
    m_explosions.clear();
    m_shieldHits.clear();
    m_trailNozzles.clear();
    m_shake = 0.0f;
    m_lightPool.clear();
    m_decalPool.clear();
    m_hitMarker = 0.0f;
    m_damageFlash = 0.0f;
    m_aimInitialized = false;
    m_reticleInvDistance = 0.0f;
}

namespace {

std::string cssHex(const glm::vec3& c)
{
    const auto byte = [](float v) { return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return std::format("#{:02x}{:02x}{:02x}", byte(c.r), byte(c.g), byte(c.b));
}

// The first word of a chat command's arguments ("quoted names" kept whole), and the rest.
std::pair<std::string, std::string> splitName(std::string_view args)
{
    while (!args.empty() && args.front() == ' ')
        args.remove_prefix(1);
    std::string name;
    if (!args.empty() && args.front() == '"') {
        const auto close = args.find('"', 1);
        name = std::string(args.substr(1, close == std::string_view::npos ? std::string_view::npos : close - 1));
        args = close == std::string_view::npos ? std::string_view{} : args.substr(close + 1);
    } else {
        const auto space = args.find(' ');
        name = std::string(args.substr(0, space));
        args = space == std::string_view::npos ? std::string_view{} : args.substr(space + 1);
    }
    while (!args.empty() && args.front() == ' ')
        args.remove_prefix(1);
    return {name, std::string(args)};
}

} // namespace

bool Game::blocked(const std::string& name) const
{
    return std::any_of(m_settings.blockedNames.begin(), m_settings.blockedNames.end(),
                       [&](const std::string& b) { return game::sameName(b, name); });
}

void Game::chatNote(const std::string& text)
{
    m_ui.pushChat("", "", text, "#93a0aa");
}

void Game::showChat(const net::ChatMessage& line)
{
    const bool mine = m_session && line.fromClient == m_session->welcome().clientId && line.fromClient != 0;
    if (line.channel != net::ChatChannel::System && !mine) {
        if (blocked(line.from) || accountBlocked(line.from))
            return;
        if (line.filtered && m_settings.hideFiltered)
            return;
    }
    const bool teams = inGame() && world().rules().teams > 1;
    const std::string whoColor =
        teams && line.team != 255 ? cssHex(glm::mix(teamColor(line.team), glm::vec3(1.0f), 0.25f)) : std::string("#ffffff");
    switch (line.channel) {
    case net::ChatChannel::Room:
        m_ui.pushChat(line.from + ":", whoColor, line.text, "#e8eef2");
        break;
    case net::ChatChannel::Team:
        m_ui.pushChat("[Team] " + line.from + ":", whoColor, line.text, "#cfe6ff");
        break;
    case net::ChatChannel::Direct:
        if (mine) {
            m_ui.pushChat("To " + line.to + ":", "#d9a6ff", line.text, "#efdcff");
            m_lastDirect = line.to;
        } else {
            m_ui.pushChat("From " + line.from + ":", "#d9a6ff", line.text, "#efdcff");
            m_lastDirect = line.from;
        }
        break;
    case net::ChatChannel::System:
        if (line.from.empty())
            m_ui.pushChat("", "", line.text, "#ffd98a");
        else
            m_ui.pushChat("[" + line.from + "]", "#ffcf5a", line.text, "#ffe7a8");
        break;
    }
}

void Game::submitChat(const std::string& typed)
{
    const std::string text = game::cleanText(typed, net::kMaxChatLength, net::kMaxChatBytes);
    if (text.empty() || !m_session)
        return;
    const auto send = [&](net::ChatChannel channel, const std::string& body, const std::string& to = {}) {
        if (body.empty())
            return chatNote("Nothing to send");
        m_transport->send(m_session->chatSend(channel, body, to), true);
    };
    if (text.front() != '/')
        return send(net::ChatChannel::Room, text);
    const auto space = text.find(' ');
    std::string verb = text.substr(1, space == std::string::npos ? std::string::npos : space - 1);
    std::transform(verb.begin(), verb.end(), verb.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::string args = space == std::string::npos ? std::string() : text.substr(space + 1);

    if (verb == "t" || verb == "team")
        return send(net::ChatChannel::Team, args);
    if (verb == "r" || verb == "reply") {
        if (m_lastDirect.empty())
            return chatNote("No one to reply to yet");
        return send(net::ChatChannel::Direct, args, m_lastDirect);
    }
    if (verb == "msg" || verb == "m" || verb == "w" || verb == "tell") {
        const auto [name, body] = splitName(args);
        if (name.empty())
            return chatNote("/msg NAME text (names with spaces in quotes)");
        return send(net::ChatChannel::Direct, body, name);
    }
    if (verb == "friend") {
        const std::string name = splitName(args).first;
        if (name.empty())
            return chatNote("/friend NAME (F9 opens your friends)");
        if (!m_central || !m_central->signedIn())
            return chatNote("Sign in to have friends");
        m_central->requestFriend(name);
        return;
    }
    if (verb == "friends") {
        openFriends();
        return;
    }
    if (verb == "report") {
        const auto [name, rest] = splitName(args);
        const auto space2 = rest.find(' ');
        std::string category = rest.substr(0, space2);
        std::transform(category.begin(), category.end(), category.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const auto parsed = net::parseReportCategory(category);
        if (name.empty() || !parsed)
            return chatNote("/report NAME cheating|chat|name|griefing|other [what happened] (names with spaces in "
                            "quotes)");
        net::ReportPlayer report;
        report.name = name;
        report.category = *parsed;
        report.details = space2 == std::string::npos ? std::string() : rest.substr(space2 + 1);
        m_transport->send(net::encode(report), true);
        return;
    }
    if (verb == "block" || verb == "unblock") {
        const std::string name = splitName(args).first;
        if (name.empty())
            return chatNote("/" + verb + " NAME");
        // Signed in on a server with accounts: the block is the account's,
        // everywhere (the server enforces it too).
        if (m_central && m_central->signedIn() && m_serverId != 0) {
            if (verb == "block") {
                m_central->block(name);
                return chatNote("Blocking " + name + " on your account...");
            }
            const auto it = std::find_if(m_friends.blocked.begin(), m_friends.blocked.end(),
                                         [&](const online::Person& p) { return game::sameName(p.name, name); });
            if (it == m_friends.blocked.end())
                return chatNote(name + " isn't blocked on your account (F9 lists your blocks)");
            m_central->unblock(it->id);
            return chatNote("Unblocking " + name + "...");
        }
        auto& list = m_settings.blockedNames;
        if (verb == "block") {
            if (!blocked(name))
                list.push_back(name);
            chatNote("Blocked " + name + ": their chat and messages are hidden (/unblock " + name + " to undo)");
        } else {
            const auto before = list.size();
            std::erase_if(list, [&](const std::string& b) { return game::sameName(b, name); });
            chatNote(list.size() < before ? "Unblocked " + name : name + " wasn't blocked");
        }
        saveSettings();
        return;
    }
    if (verb == "blocks" || verb == "blocked") {
        if (m_settings.blockedNames.empty())
            return chatNote("You haven't blocked anyone");
        std::string names;
        for (const std::string& n : m_settings.blockedNames)
            names += (names.empty() ? "" : ", ") + n;
        return chatNote("Blocked: " + names);
    }
    if (verb == "filter") {
        m_settings.hideFiltered = !m_settings.hideFiltered;
        saveSettings();
        return chatNote(m_settings.hideFiltered ? "Lines with filtered words are now hidden"
                                                : "Filtered words now show as ***");
    }
    if (verb == "help" || verb == "?") {
        chatNote("Enter: chat to the room. /t team, /msg NAME private message, /r reply,");
        chatNote("/block NAME, /unblock NAME, /blocks, /filter (hide or show filtered lines),");
        chatNote("/friend NAME asks someone to be friends; F9 or /friends opens your friends");
        chatNote("/report NAME cheating|chat|name|griefing|other [what happened] tells the moderators");
        return;
    }
    chatNote("Unknown command /" + verb + " (/help lists them)");
}

bool Game::inLobby() const
{
    return inGame() && world().rules().mode == sim::GameMode::Lobby;
}

void Game::openRooms()
{
    if (!m_session)
        return;
    m_transport->send(m_session->roomListRequest(true), true); // and again whenever it changes, while open
    refreshRoomBrowser();
    m_ui.showRooms();
    setMouseCaptured(false);
}

void Game::refreshRoomBrowser()
{
    ui::RoomBrowserState state;
    state.server = m_serverFingerprint.empty() ? m_serverAddress
                                               : m_serverAddress + "   key " + m_serverFingerprint;
    state.inLobby = inLobby();
    state.suggestedName = (m_options.playerName + "'s room").substr(0, net::kMaxRoomNameLength);
    if (const auto& list = m_session ? m_session->roomList() : std::nullopt) {
        for (const net::RoomInfo& r : list->rooms) {
            const auto mode = static_cast<sim::GameMode>(std::min<int>(r.mode, sim::kGameModeCount - 1));
            ui::RoomRow row;
            row.id = r.id;
            row.name = r.name;
            row.mine = r.id == list->yourRoom;
            row.permanent = r.permanent;
            row.full = r.players + r.bots >= r.maxPlayers;
            row.detail = std::format("{} on {}", sim::modeName(mode), r.mapName);
            if (r.scores.size() > 1) {
                std::string scores;
                for (std::size_t t = 0; t < r.scores.size(); ++t)
                    scores += std::format("{}{} {}", t ? ", " : "", sim::teamName(static_cast<int>(t)), r.scores[t]);
                row.detail += " - " + scores;
            } else if (r.scores.size() == 1 && r.scores[0] > 0) {
                row.detail += std::format(" - leader on {}", r.scores[0]);
            }
            if (r.intermission) {
                row.detail += " - between matches";
            } else if (r.timeLimit > 0.0f) {
                const int left = static_cast<int>(std::max(0.0f, r.timeLimit - r.elapsed));
                row.detail += std::format(" - {}:{:02} left", left / 60, left % 60);
            }
            row.players = std::format("{} player{}", r.players, r.players == 1 ? "" : "s");
            if (r.bots > 0)
                row.players += std::format(" + {} bot{}", r.bots, r.bots == 1 ? "" : "s");
            state.rooms.push_back(std::move(row));
        }
        const net::PlayerRoomOffer& offer = list->offer;
        state.canCreate = offer.enabled && !offer.maps.empty() && !offer.modes.empty();
        state.maps = offer.maps;
        for (const std::uint8_t mode : offer.modes)
            if (mode < sim::kGameModeCount)
                state.modes.push_back({mode, sim::modeName(static_cast<sim::GameMode>(mode))});
        state.scripts = offer.scripts;
        state.maxBots = offer.maxBots;
    }
    m_ui.setRooms(state);
}

void Game::sendCreateRoom(const ui::CreateRoomForm& form)
{
    // Numbers as typed: blank means the usual. The server checks the rest.
    const auto number = [](const std::string& text, int& out) {
        std::string t = text;
        std::erase_if(t, [](char c) { return c == ' '; });
        if (t.empty())
            return true;
        const auto [ptr, ec] = std::from_chars(t.data(), t.data() + t.size(), out);
        return ec == std::errc{} && ptr == t.data() + t.size() && out >= 0;
    };
    int bots = 0, score = -1, minutes = -1;
    if (!number(form.bots, bots) || bots > 255)
        return m_ui.setRoomProblem("Bots: a whole number");
    if (!number(form.scoreLimit, score))
        return m_ui.setRoomProblem("Score limit: a whole number, or blank");
    if (!number(form.minutes, minutes))
        return m_ui.setRoomProblem("Minutes: a whole number, or blank");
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
    m_ui.setRoomProblem("Opening " + room.name + "...");
    m_transport->send(m_session->createRoom(room), true);
}

void Game::handleUiActions()
{
    for (const ui::UiAction& a : m_ui.takeActions()) {
        m_audio.play2D(audio::Sound::UiClick);
        switch (a.kind) {
        case ui::UiAction::Kind::Connect: {
            std::string address = a.address;
            std::erase_if(address, [](char c) { return c == ' '; });
            std::string host = address;
            std::uint16_t port = 0;
            if (const auto colon = address.rfind(':'); colon != std::string::npos) {
                host = address.substr(0, colon);
                const auto [ptr, ec] = std::from_chars(address.data() + colon + 1, address.data() + address.size(), port);
                if (ec != std::errc{} || ptr != address.data() + address.size() || host.empty()) {
                    m_ui.setMainMenuStatus("A server is host or host:port", true, false);
                    break;
                }
            }
            if (!a.name.empty())
                m_options.playerName = a.name.substr(0, net::kMaxPlayerNameLength);
            m_options.connectHost = host;
            m_options.port = port;
            m_options.room.clear();
            m_options.noAuth = a.noAuth;
            m_options.serverId = 0;
            m_ui.hideMainMenu();
            std::string error;
            if (!startOnline(&error)) {
                TG_WARN("{}", error);
                openMainMenu(error, true);
                break;
            }
            m_serverAddress = address;
            game::rememberServer(m_settings, address);
            saveSettings();
            break;
        }
        case ui::UiAction::Kind::JoinListed: {
            if (a.serverIndex >= m_servers.size())
                break;
            const online::ListedServer& server = m_servers[a.serverIndex];
            if (!a.name.empty())
                m_options.playerName = a.name.substr(0, net::kMaxPlayerNameLength);
            m_options.connectHost = server.address;
            m_options.port = server.port;
            m_options.room.clear();
            m_options.noAuth = false;
            m_options.serverId = server.id;
            m_ui.hideMainMenu();
            std::string error;
            if (!startOnline(&error)) {
                TG_WARN("{}", error);
                openMainMenu(error, true);
                break;
            }
            m_serverAddress = server.name;
            break;
        }
        case ui::UiAction::Kind::RefreshServers:
            m_serversAt = -1e9; // asked again at the next frame
            break;
        case ui::UiAction::Kind::SignIn:
            if (m_central && m_providerIds.contains(a.provider)) {
                m_account.note = "Opening your web browser...";
                m_account.noteBad = false;
                m_account.waiting = true;
                m_ui.setAccount(m_account);
                m_central->signIn(m_providerIds.at(a.provider));
            }
            break;
        case ui::UiAction::Kind::SignOut:
            if (m_central)
                m_central->signOut();
            break;
        case ui::UiAction::Kind::CancelSignIn:
            if (m_central)
                m_central->cancelSignIn();
            break;
        case ui::UiAction::Kind::PlayOffline: {
            if (!a.name.empty())
                m_options.playerName = a.name.substr(0, net::kMaxPlayerNameLength);
            m_options.map = a.map.empty() ? std::string("proving_ground") : a.map;
            m_options.mode = a.mode;
            m_ui.hideMainMenu();
            std::string error;
            if (!startOffline(&error)) {
                TG_WARN("{}", error);
                openMainMenu(error, true);
                break;
            }
            m_settings.offlineMap = m_options.map;
            m_settings.offlineMode = m_options.mode;
            saveSettings();
            break;
        }
        case ui::UiAction::Kind::Quit:
            m_quit = true;
            break;
        case ui::UiAction::Kind::Resume:
        case ui::UiAction::Kind::RoomsClosed:
            if (a.kind == ui::UiAction::Kind::RoomsClosed && m_session)
                m_transport->send(m_session->roomListRequest(false), true); // stop the updates
            if (!m_ui.overlayOpen() && inGame() && !m_options.autopilot)
                setMouseCaptured(true);
            break;
        case ui::UiAction::Kind::OpenRooms:
            openRooms();
            break;
        case ui::UiAction::Kind::OpenFriends:
        case ui::UiAction::Kind::FriendsClosed:
        case ui::UiAction::Kind::FriendAdd:
        case ui::UiAction::Kind::FriendAccept:
        case ui::UiAction::Kind::FriendDecline:
        case ui::UiAction::Kind::FriendSelect:
        case ui::UiAction::Kind::FriendRemove:
        case ui::UiAction::Kind::FriendBlock:
        case ui::UiAction::Kind::FriendUnblock:
        case ui::UiAction::Kind::FriendSend:
        case ui::UiAction::Kind::FriendAppearOffline:
            handleFriendAction(a);
            break;
        case ui::UiAction::Kind::OpenStats:
        case ui::UiAction::Kind::StatsClosed:
        case ui::UiAction::Kind::StatsSeason:
            handleStatsAction(a);
            break;
        case ui::UiAction::Kind::OpenLoadout:
            toggleLoadoutScreen();
            break;
        case ui::UiAction::Kind::CycleGraphics: {
            const render::Quality next = m_renderer.quality() == render::Quality::Low      ? render::Quality::Medium
                                         : m_renderer.quality() == render::Quality::Medium ? render::Quality::High
                                                                                           : render::Quality::Low;
            m_settings.effectOverrides.clear(); // a preset sets every switch
            applyGraphicsQuality(next);
            m_settings.graphicsQuality = render::qualityName(next);
            saveSettings();
            break;
        }
        case ui::UiAction::Kind::AdjustVolume: {
            float* volume = a.text == "master"    ? &m_settings.masterVolume
                            : a.text == "effects" ? &m_settings.effectsVolume
                            : a.text == "engines" ? &m_settings.enginesVolume
                            : a.text == "interface" ? &m_settings.interfaceVolume
                                                    : nullptr;
            if (volume) {
                *volume = std::clamp(std::round(*volume * 10.0f + (a.flag ? 1.0f : -1.0f)) / 10.0f, 0.0f, 1.0f);
                applyVolumes();
                saveSettings();
            }
            break;
        }
        case ui::UiAction::Kind::ToggleEffect: {
            render::EffectSettings effects = m_renderer.effects();
            if (bool* flag = render::effectSwitch(effects, a.text)) {
                const bool on = !*flag;
                // An override only where it differs from the preset.
                render::EffectSettings preset = render::effectsFor(m_renderer.quality());
                if (*render::effectSwitch(preset, a.text) == on)
                    m_settings.effectOverrides.erase(a.text);
                else
                    m_settings.effectOverrides[a.text] = on;
                applyEffects();
                saveSettings();
            }
            break;
        }
        case ui::UiAction::Kind::LeaveRoom:
            if (m_session)
                m_transport->send(m_session->leaveRoom(), true);
            break;
        case ui::UiAction::Kind::MainMenu:
            openMainMenu("", false);
            break;
        case ui::UiAction::Kind::JoinRoom:
            if (m_session) {
                m_ui.setRoomProblem("");
                m_transport->send(m_session->joinRoom(a.roomId), true);
            }
            break;
        case ui::UiAction::Kind::CreateRoom:
            if (m_session)
                sendCreateRoom(a.form);
            break;
        }
    }
}

bool Game::stepOnline(double elapsedSeconds)
{
    m_netEvents.clear();
    m_transport->poll(m_netEvents);
    for (const auto& ev : m_netEvents) {
        if (ev.type == net::TransportEvent::Type::Disconnected) {
            TG_ERROR("lost connection to the server{}", ev.reason.empty() ? "" : ": " + ev.reason);
            m_dropReason = "Lost the connection to " + m_serverAddress;
            if (!ev.reason.empty())
                m_dropReason += " (" + ev.reason + ")";
            return false;
        }
        if (ev.type == net::TransportEvent::Type::Packet)
            m_session->onPacket(ev.bytes);
    }
    for (const std::string& text : m_session->takeHudMessages())
        notify(ui::MessageKind::Info, text);
    for (const net::ChatMessage& line : m_session->takeChat())
        showChat(line);
    if (const auto typed = m_ui.takeChatLine())
        submitChat(*typed);
    if (m_session->roomChanges() != m_roomChangesSeen) {
        // A new room's Welcome: load it as we loaded the first one.
        m_roomChangesSeen = m_session->roomChanges();
        const bool browsing = m_ui.roomsOpen();
        m_ui.hideRooms();
        m_ui.hideGameMenu();
        m_ui.closeLoadout();
        std::string error;
        if (!enterRoom(&error)) {
            TG_ERROR("{}", error);
            m_dropReason = error;
            return false;
        }
        resetRoomView();
        TG_INFO("{} on '{}'", sim::modeName(world().rules().mode), world().map().name);
        notify(ui::MessageKind::Good, std::format("{} on {}", sim::modeName(world().rules().mode), world().map().name));
        if (browsing)
            m_transport->send(m_session->roomListRequest(false), true);
        if (!m_options.autopilot)
            setMouseCaptured(true);
        return true;
    }
    if (const auto result = m_session->takeRoomResult()) {
        if (result->status == net::RoomResult::Status::Refused) {
            if (m_ui.roomsOpen())
                m_ui.setRoomProblem(result->reason);
            else
                notify(ui::MessageKind::Bad, "Can't change rooms: " + result->reason);
        }
    }
    if (m_session->roomListsReceived() != m_roomListsSeen && m_session->roomList()) {
        m_roomListsSeen = m_session->roomListsReceived();
        if (m_ui.roomsOpen())
            refreshRoomBrowser();
    }
    if (const auto result = m_session->takeLoadoutResult()) {
        switch (result->status) {
        case net::LoadoutResult::Status::Applied:
            break; // reported by the LoadoutChanged event
        case net::LoadoutResult::Status::PendingRespawn:
            notify(ui::MessageKind::Info, "Your new loadout will be fitted when you respawn, or in your spawn zone once you are out of combat");
            break;
        case net::LoadoutResult::Status::Refused:
            notify(ui::MessageKind::Bad, "Loadout refused: " + result->reason);
            break;
        }
    }

    const int ticks = m_clock.advance(elapsedSeconds);
    for (int i = 0; i < ticks; ++i)
        m_transport->send(m_session->tick(sampleInput()), false);
    m_session->advanceTime(elapsedSeconds);
    consumeEvents(m_session->takeEvents());
    return true;
}

game::ClientView Game::offlineView(float alpha) const
{
    game::ClientView view;
    for (const sim::Tank& tank : m_world->tanks()) {
        sim::Tank t = tank;
        if (const sim::Tank* prev = findById(m_prevTanks, tank.id)) {
            t.position = glm::mix(prev->position, tank.position, alpha);
            t.hullYaw = lerpAngle(prev->hullYaw, tank.hullYaw, alpha);
            t.aimYaw = lerpAngle(prev->aimYaw, tank.aimYaw, alpha);
            t.aimPitch = glm::mix(prev->aimPitch, tank.aimPitch, alpha);
        }
        view.tanks.push_back(t);
    }
    for (const sim::Projectile& p : m_world->projectiles()) {
        sim::Projectile q = p;
        if (const sim::Projectile* prev = findById(m_prevProjectiles, p.id))
            q.position = glm::mix(prev->position, p.position, alpha);
        view.projectiles.push_back(q);
    }
    view.drones = m_world->drones();
    view.pickups = m_world->pickups();
    view.match = m_world->match();
    view.flags = m_world->flags();
    for (sim::Flag& f : view.flags) // ride on the interpolated carrier
        if (f.state == sim::Flag::State::Carried)
            if (const sim::Tank* carrier = findById(view.tanks, f.carrier))
                f.position = carrier->position;
    return view;
}

bool Game::frame(double elapsedSeconds)
{
    const float dt = static_cast<float>(elapsedSeconds);
    m_frameDt = dt;
    m_time += dt;
    // The last frame's figures, then this frame's timings. A GPU-timing
    // frame is slow on purpose: its length isn't counted.
    if (m_renderer.takeGpuTimes(m_gpuTimes)) {
        for (const auto& [name, ms] : m_gpuTimes)
            m_profile.add(name, ms);
    } else {
        m_profile.add("frame", elapsedSeconds * 1000.0);
    }
    m_profile.endFrame(elapsedSeconds);
    if (m_perfVisible && m_time >= m_nextGpuTiming) {
        m_renderer.requestGpuTiming(); // the GPU's share, once a second (that frame runs slower)
        m_nextGpuTiming = m_time + 1.0f;
    }
    {
        const ProfileScope scope(&m_profile, "game: menus and accounts");
        handleUiActions();
        pollCentral();
    }
    if (m_session) {
        const ProfileScope scope(&m_profile, "game: network");
        if (!stepOnline(elapsedSeconds))
            openMainMenu(m_dropReason, true); // the server went away: back to the menu, saying why
    }
    if (!inGame()) {
        // The main menu: the UI over an empty scene.
        m_ui.update(dt, {});
        return m_renderer.render(glm::mat4(1.0f), glm::vec3(0.0f));
    }
    if (!m_session) {
        const ProfileScope scope(&m_profile, "game: simulation");
        stepOffline(elapsedSeconds);
    }

    m_hitMarker = std::max(0.0f, m_hitMarker - dt);
    m_damageFlash = std::max(0.0f, m_damageFlash - dt);
    for (float& f : m_targetFlash)
        f = std::max(0.0f, f - dt);
    for (Effect& fx : m_effects)
        fx.age += dt;
    std::erase_if(m_effects, [](const Effect& fx) { return fx.age >= fx.duration; });
    m_explosions.update(dt, [this](const glm::vec3& origin, const glm::vec3& dir, float maxDistance) {
        return world().raycastStatic(origin, dir, maxDistance);
    });
    m_shake = std::max(0.0f, m_shake - dt * 2.2f);
    m_lightPool.update(dt);
    m_decalPool.update(dt);

    const float alpha = static_cast<float>(m_clock.alpha());
    // Movers are drawn between the last two ticks, like the tank they carry.
    m_moverTick = m_session ? m_session->moverTick(alpha)
                            : std::max(0.0, static_cast<double>(m_world->tickCount()) - 1.0 + alpha);
    {
        const ProfileScope scope(&m_profile, "game: scene");
        draw(m_session ? m_session->view(alpha) : offlineView(alpha));
    }
    if (m_options.openLoadoutScreen && localTank() && localTank()->chassis) {
        m_options.openLoadoutScreen = false;
        toggleLoadoutScreen();
    }
    if (auto choice = m_ui.takeLoadoutChoice())
        requestLoadout(*choice, "Custom loadout");
    fillPerfOverlay();
    {
        const ProfileScope scope(&m_profile, "ui: layout");
        m_ui.update(dt, m_hud);
    }
    return m_renderer.render(m_lastViewProj, m_lastCameraPos);
}

void Game::fillPerfOverlay()
{
    ui::HudPerf& perf = m_hud.perf;
    perf = {};
    perf.visible = m_perfVisible;
    if (!m_perfVisible)
        return;
    const FrameProfile::Stat* frame = m_profile.find("frame");
    perf.summary = std::format("{:.0f} fps, {:.2f} ms a frame (worst {:.1f}; budget {:.1f})", m_profile.fps(),
                               frame ? frame->averageMs : 0.0, frame ? frame->worstMs : 0.0, perf.budgetMs);
    perf.notes.push_back(std::format("{}, {} quality, {} tanks known", backendName(),
                                     render::qualityName(m_renderer.quality()), m_lastViewTanks));
    perf.notes.push_back(std::format("{} draw calls ({} shadow), {} out of view", m_renderer.lastDrawCalls(),
                                     m_renderer.lastShadowDrawCalls(), m_renderer.lastCulled()));
    perf.notes.push_back(std::format("{} lights, {} decals; GPU timed once a second", m_renderer.lastLightCount(),
                                     m_renderer.lastDecalCount()));
    for (const FrameProfile::Stat& s : m_profile.stats())
        if (s.name != "frame")
            perf.rows.push_back({s.name, s.averageMs, s.worstMs, s.name.starts_with("gpu:")});
}

std::string Game::statusText() const
{
    if (!inGame())
        return "main menu";
    const sim::Tank* me = m_session ? m_session->predictedTank() : m_world->findTank(m_offlineTankId);
    std::string build = me && me->chassis ? describe(*me) : std::string("waiting");
    if (!m_session)
        return "offline - " + build;
    const game::ClientStats s = m_session->stats();
    return std::format("{} - rtt {} ms, snapshots {} ok / {} dropped, correction {:.2f} m", build,
                       m_transport->roundTripMs(), s.snapshotsReceived, s.snapshotsDropped, s.lastCorrection);
}

std::optional<glm::vec2> Game::project(const glm::vec3& p) const
{
    const glm::vec4 clip = m_lastViewProj * glm::vec4(p, 1.0f);
    if (clip.w <= 0.01f)
        return std::nullopt;
    const glm::vec2 ndc = glm::vec2(clip) / clip.w;
    const glm::vec2 size = glm::vec2(m_renderer.pixelSize());
    return glm::vec2{(ndc.x * 0.5f + 0.5f) * size.x, (0.5f - ndc.y * 0.5f) * size.y};
}

const render::Model* Game::visualModel(const sim::PartVisual& visual)
{
    if (visual.model.empty())
        return nullptr;
    const render::Model& model = propModel(visual.model);
    return model.nodes.empty() ? nullptr : &model;
}

const render::Model& Game::propModel(const std::string& name)
{
    if (const auto key = m_modelKeys.find(name); key != m_modelKeys.end())
        return m_propModels[key->second];
    // Online, models come from the server's manifest (our data or a download); offline from our data.
    const std::vector<std::uint8_t>* bytes = m_content ? m_content->model(name) : nullptr;
    std::vector<std::uint8_t> local;
    if (!bytes) {
        std::ifstream in(sim::modelFile(m_dataDir / "models", name), std::ios::binary);
        local.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        bytes = &local;
    }
    const std::string key = bytes->empty() ? "missing:" + name : hashBytes(*bytes).toHex();
    m_modelKeys[name] = key;
    if (const auto it = m_propModels.find(key); it != m_propModels.end())
        return it->second;
    std::string error = "no such file";
    auto model = bytes->empty() ? std::nullopt : render::loadModel(m_renderer, *bytes, "model '" + name + "'", &error);
    if (!model)
        TG_WARN("model '{}': {}", name, error);
    return m_propModels.emplace(key, model ? std::move(*model) : render::Model{}).first->second;
}

void Game::drawTank(const sim::Tank& t)
{
    // Assembled from the loadout (sim/Visuals.h): the hull, its turret turned
    // to the aim, and each part on its mount, riding the hull, turret or barrel.
    const sim::TankLook look = sim::assembleTank(m_defs.visuals, t.loadout);
    if (!look.chassis)
        return;
    const sim::ChassisVisual& kit = *look.chassis;
    const render::Model& hull = propModel(kit.hull);
    const bool teams = teamCount() > 1;
    const glm::vec4 color = teams ? glm::vec4(teamColor(t.team), 1.0f) : glm::vec4(1.0f);
    const float teamMask = teams ? 1.0f : 0.0f;
    const glm::vec3 up(0, 1, 0), right(1, 0, 0);

    glm::mat4 root = glm::translate(glm::mat4(1.0f), t.position);
    root = glm::rotate(root, t.hullYaw + glm::radians(kit.yaw), up);
    root = glm::scale(root, glm::vec3(kit.scale));
    // Kit space faces -Z, so raising the barrel is a positive turn about +X.
    const float turn = t.aimYaw - t.hullYaw;
    const glm::mat4 turret = glm::rotate(glm::translate(glm::mat4(1.0f), kit.turretPivot), turn, up);
    const glm::mat4 barrel =
        glm::rotate(glm::translate(turret, kit.barrelPivot - kit.turretPivot), t.aimPitch, right);

    // The hull's own turret is drawn straight ahead whatever way it was modelled.
    std::vector<render::NodePose> poses;
    if (const int node = hull.findNode("turret"); node >= 0) {
        const glm::mat4& local = hull.nodes[static_cast<std::size_t>(node)].local;
        const float rest = std::atan2(local[2][0], local[2][2]);
        poses.push_back({node, glm::rotate(glm::mat4(1.0f), turn - rest, up)});
    }
    if (const int node = hull.findNode("barrel"); node >= 0) {
        const glm::vec3 axis = glm::transpose(glm::mat3(hull.nodes[static_cast<std::size_t>(node)].local)) * right;
        poses.push_back({node, glm::rotate(glm::mat4(1.0f), t.aimPitch, axis), look.hideBarrel});
    }
    // Treads slide and wheels turn as far as their side of the tank has rolled.
    if (const auto motion = m_trackMotion.find(t.id); motion != m_trackMotion.end()) {
        const float kitToTank = std::max(kit.scale, 1e-4f);
        const auto sideways = [&](const glm::vec3& kitPoint) { return kit.toTank(kitPoint).x; };
        for (const sim::ModelTread& tread : kit.treads) {
            const int node = hull.findNode(tread.node);
            if (node < 0 || hull.nodes[static_cast<std::size_t>(node)].parts.empty())
                continue;
            const glm::vec3 centre = m_renderer.meshBounds(hull.nodes[static_cast<std::size_t>(node)].parts[0].mesh).first;
            const glm::vec3 kitCentre = glm::vec3(hull.restTransform(node) * glm::vec4(centre, 1.0f));
            const double travel = motion->second.travelAt(sideways(kitCentre)) / kitToTank; // kit metres
            render::NodePose pose{node};
            pose.uvOffset = {static_cast<float>(std::remainder(travel * tread.scroll.x, 1.0)),
                             static_cast<float>(std::remainder(travel * tread.scroll.y, 1.0))};
            poses.push_back(pose);
        }
        for (const sim::ModelWheel& wheel : kit.wheels) {
            const int node = hull.findNode(wheel.node);
            if (node < 0)
                continue;
            const glm::mat4 rest = hull.restTransform(node);
            const glm::vec3 pivot = wheel.pivot ? *wheel.pivot : glm::vec3(rest[3]);
            const double travel = motion->second.travelAt(sideways(pivot)) / kitToTank;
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
    render::drawModel(m_renderer, hull, root, poses, color, teamMask);
    // Turbo Boost and Jump Jets fire from their part's nozzles (visuals.json "exhausts").
    const bool jets = t.effectOn(sim::AccessoryEffect::JumpJets);
    const bool thrusting = jets || t.effectOn(sim::AccessoryEffect::Turbo);
    const render::Thrust style = jets ? render::Thrust::Jets : render::Thrust::Turbo;
    bool flamed = false;
    glm::vec3 flameCentre(0.0f);
    int flames = 0;
    for (const sim::TankPart& part : look.parts) {
        const glm::mat4& frame = part.node == sim::MountNode::Turret   ? turret
                                 : part.node == sim::MountNode::Barrel ? barrel
                                                                       : glm::mat4(1.0f);
        const glm::mat4 m = glm::scale(glm::translate(root * frame, part.offset), glm::vec3(part.scale));
        render::drawModel(m_renderer, propModel(part.model), m, {}, color, teamMask);
        if (!thrusting || !part.visual || part.item != t.loadout.active)
            continue;
        const float scale = glm::length(glm::vec3(m[0]));
        for (const sim::PartExhaust& ex : part.visual->exhausts) {
            glm::vec3 at, dir;
            float size = scale;
            if (ex.mount.empty()) { // on the part
                at = glm::vec3(m * glm::vec4(ex.at, 1.0f));
                dir = glm::normalize(glm::mat3(m) * ex.dir);
            } else { // on the hull, from one of its mount points
                const auto point = kit.points.find(ex.mount);
                if (point == kit.points.end())
                    continue;
                at = glm::vec3(root * glm::vec4(point->second + ex.at, 1.0f));
                dir = glm::normalize(glm::mat3(root) * ex.dir);
                size = kit.scale;
            }
            emitThrust(at, dir, style, size);
            flameCentre += at;
            ++flames;
            flamed = true;
        }
    }
    if (thrusting && !flamed) {
        // A part with no exhausts given: two flames from the back of the hull (down, for jets).
        const glm::vec3 size = t.chassis->hitbox;
        for (int side = -1; side <= 1; side += 2) {
            const glm::vec3 local{side * size.x * 0.25f, size.y * 0.4f, -size.z * 0.5f};
            const glm::vec3 at = t.position + sim::rotateY(local, t.hullYaw);
            const glm::vec3 dir = jets ? glm::vec3(0, -1, 0) : sim::rotateY({0, 0, -1}, t.hullYaw);
            emitThrust(at, dir, style, 1.0f);
            flameCentre += at;
            ++flames;
        }
    }
    if (flames > 0) // one light for the lot, renewed every frame while they burn
        m_lightPool.add(flameCentre / static_cast<float>(flames),
                        jets ? glm::vec3(1.0f, 0.55f, 0.2f) * 30.0f : glm::vec3(0.45f, 0.65f, 1.0f) * 20.0f,
                        jets ? 6.0f : 4.5f, std::max(m_frameDt * 1.5f, 0.02f));

    const glm::vec3 size = t.chassis->hitbox;
    const glm::vec3 center = t.hitbox().center();
    // Team modes: a marker in the team's colour above the tank, readable at any
    // distance: its model (defs/visuals.json) spinning slowly, else a diamond.
    if (const render::Model* marker = teamCount() > 1 ? visualModel(m_defs.visuals.marker) : nullptr) {
        glm::mat4 m = glm::translate(glm::mat4(1.0f), t.position + glm::vec3(0.0f, size.y + 0.75f, 0.0f));
        m = glm::rotate(m, m_time * 1.5f, glm::vec3(0, 1, 0));
        render::drawModel(m_renderer, *marker, glm::scale(m, glm::vec3(m_defs.visuals.marker.scale)), {},
                          glm::vec4(teamColor(t.team), 1.0f), 1.0f);
    } else if (teamCount() > 1) {
        glm::mat4 m = glm::translate(glm::mat4(1.0f), t.position + glm::vec3(0.0f, size.y + 1.1f, 0.0f));
        m = glm::rotate(m, glm::quarter_pi<float>(), glm::vec3(0, 0, 1));
        m = glm::rotate(m, glm::quarter_pi<float>(), glm::vec3(1, 0, 0));
        m_renderer.drawMesh(m_cube, glm::scale(m, glm::vec3(0.45f)), glm::vec4(teamColor(t.team), 1.0f),
                            render::Material::Unlit);
    }
    // Accessory and shield visuals. Shields are hexagon forcefields that flash
    // when they stop a shot.
    float flash = 0.0f;
    if (const auto hit = m_shieldHits.find(t.id); hit != m_shieldHits.end())
        flash = std::max(0.0f, 1.0f - (m_time - hit->second) * 3.0f);
    const glm::vec4 shieldColor{0.4f, 0.75f, 1.0f, 0.3f};
    if (t.effectOn(sim::AccessoryEffect::Shield)) {
        const float d = std::max({size.x, size.y, size.z}) * 1.35f * (1.0f + 0.012f * std::sin(m_time * 5.0f));
        m_renderer.drawMesh(m_shieldSphere, glm::scale(glm::translate(glm::mat4(1.0f), center), glm::vec3(d)),
                            shieldColor, render::Material::Shield, d / 0.6f, render::kDefaultMaterial, flash,
                            {m_time, 0.0f});
    }
    if (t.shieldUp) {
        // A curved panel around the turret, as wide as the arc it guards.
        float arc = 120.0f;
        for (const sim::WeaponDef* w : t.weapons)
            if (w && w->type == sim::WeaponType::Shield)
                arc = w->arc;
        if (const auto mesh = m_shieldArcs.find(static_cast<int>(std::lround(arc))); mesh != m_shieldArcs.end()) {
            const float r = size.z * 0.5f + 0.6f;
            glm::mat4 m = glm::translate(glm::mat4(1.0f), t.turretPivot());
            m = glm::rotate(m, t.aimYaw, glm::vec3(0, 1, 0));
            m_renderer.drawMesh(mesh->second, glm::scale(m, glm::vec3(r)), shieldColor + glm::vec4(0, 0, 0, 0.15f),
                                render::Material::Shield, r / 0.45f, render::kDefaultMaterial, flash, {m_time, 1.0f});
        }
    }
    if (t.effectOn(sim::AccessoryEffect::Jamming) || t.effectOn(sim::AccessoryEffect::Sensors)) {
        const bool jam = t.effectOn(sim::AccessoryEffect::Jamming);
        const float pulse = std::fmod(m_time, 1.0f);
        const float d = 2.0f + pulse * 6.0f;
        m_renderer.drawMesh(m_sphere, glm::scale(glm::translate(glm::mat4(1.0f), t.turretPivot()), glm::vec3(d)),
                            jam ? glm::vec4(0.8f, 0.3f, 1.0f, 0.25f * (1.0f - pulse))
                                : glm::vec4(0.3f, 1.0f, 0.6f, 0.2f * (1.0f - pulse)),
                            render::Material::Unlit);
    }
}

void Game::draw(const game::ClientView& view)
{
    m_match = view.match;
    m_flags = view.flags;
    m_viewTanks = view.tanks;
    const std::uint32_t me = localTankId();
    const sim::Tank* found = findById(view.tanks, me);
    if (!found || !found->chassis) {
        m_hud = {};
        m_audio.setEngines({});
        return; // not spawned yet (waiting for the first snapshot)
    }

    // The local tank uses the latest mouse aim for responsiveness.
    sim::Tank player = *found;
    if (!m_aimInitialized) {
        m_aimYaw = player.aimYaw;
        m_aimInitialized = true;
    }
    player.aimYaw = m_aimYaw;
    player.aimPitch = std::clamp(m_aimPitch, kMinPitch, kMaxPitch);

    const sim::World& w = world();

    // Third-person camera behind the turret, pulled in if a wall is in the way.
    // The server checks line of sight from the same place (sim/Visibility).
    const sim::CameraPose camera = sim::thirdPersonCamera(w, player);
    const glm::vec3 camPos = camera.position + shakeOffset();
    const glm::vec3 camDir = camera.direction;

    const glm::ivec2 px = m_renderer.pixelSize();
    const float aspect = px.y > 0 ? static_cast<float>(px.x) / static_cast<float>(px.y) : 16.0f / 9.0f;
    const float fov = player.effectOn(sim::AccessoryEffect::Zoom) ? kFovY * player.active->fovMultiplier : kFovY;
    const glm::mat4 proj = glm::perspectiveRH_ZO(fov, aspect, 0.1f, 800.0f);
    const glm::mat4 viewMat = glm::lookAtRH(camPos, camPos + camDir, glm::vec3(0, 1, 0));
    m_lastViewProj = proj * viewMat;
    m_lastCameraPos = camPos;
    m_audio.setListener(camPos, camDir);
    // Engines: ours while we drive, and the tanks we can see.
    m_engineSources.clear();
    for (const sim::Tank& tank : view.tanks) {
        const sim::Tank& t = tank.id == me ? player : tank;
        if (!t.alive || t.hidden || !t.chassis || (t.id == me && !matchPlaying()))
            continue;
        const float topSpeed = t.chassis->topSpeed * t.stats.speedMultiplier;
        const float speed = topSpeed > 0.0f ? glm::length(glm::vec2(t.velocity.x, t.velocity.z)) / topSpeed : 0.0f;
        m_engineSources.push_back({t.id, t.chassis->id, t.position, speed, t.id == me});
    }
    m_audio.setEngines(m_engineSources);

    // Ground and map geometry, each in its material's look (defs/materials.json).
    {
        const render::ShapeLook& ground = m_looks.look("ground");
        m_renderer.drawMesh(m_ground, glm::mat4(1.0f), ground.color, ground.shading, ground.cell, ground.surface);
    }
    for (std::size_t i = 0; i < w.solids().size(); ++i) {
        const sim::Solid& s = w.solids()[i];
        if (!s.visible)
            continue; // a prop's collider: the model is drawn below
        const sim::CollisionShape shape = s.mover >= 0 ? w.solidShapeAt(i, m_moverTick) : s.shape;
        const render::MeshId mesh = shape.kind == sim::ShapeKind::Ramp       ? m_wedge
                                    : shape.kind == sim::ShapeKind::Cylinder ? m_cylinder
                                                                             : m_cube;
        const render::ShapeLook& look = m_looks.look(s.material);
        m_renderer.drawMesh(mesh, boxMatrix(shape.bounds()), look.color, look.shading, look.cell, look.surface);
    }
    // Props: every copy of a model shares its meshes, so the renderer draws
    // each mesh of a kind of prop in one instanced call.
    for (std::size_t i = 0; i < w.map().entities.size(); ++i) {
        const sim::MapEntity& e = w.map().entities[i];
        if (!e.model)
            continue;
        glm::vec3 position = e.transform.position;
        float yaw = glm::radians(e.transform.yawDegrees);
        if (const int m = e.mover ? w.moverOfEntity(i) : -1; m >= 0) {
            const sim::Mover& mover = w.movers()[static_cast<std::size_t>(m)];
            const sim::MoverPose pose = mover.poseAt(m_moverTick);
            position = mover.apply(pose, position);
            yaw += pose.yaw;
        }
        const glm::mat4 root =
            glm::rotate(glm::translate(glm::mat4(1.0f), position), yaw, glm::vec3(0, 1, 0));
        render::drawModel(m_renderer, propModel(e.model->name), root, {}, glm::vec4(e.model->tint, 1.0f));
    }
    const auto& targets = w.targets();
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const sim::Target& t = targets[i];
        if (!t.alive)
            continue;
        const float health = t.hitPoints / t.maxHitPoints;
        const render::ShapeLook& look = m_looks.look("target");
        glm::vec4 color = look.color * glm::vec4(glm::vec3(0.5f + 0.5f * health), 1.0f);
        if (i < m_targetFlash.size() && m_targetFlash[i] > 0.0f)
            color = {1.0f, 1.0f, 1.0f, 1.0f};
        m_renderer.drawMesh(m_cube, boxMatrix(t.box), color, look.shading, look.cell, look.surface);
    }

    // Tanks.
    m_lastViewTanks = view.tanks.size();
    // Treads and wheels roll with the tank as drawn; tanks gone, or dead, start over.
    std::erase_if(m_trackMotion, [&](const auto& entry) {
        return std::none_of(view.tanks.begin(), view.tanks.end(),
                            [&](const sim::Tank& t) { return t.id == entry.first && t.alive; });
    });
    for (const sim::Tank& tank : view.tanks)
        if (tank.alive && !tank.hidden && tank.chassis) {
            const sim::Tank& drawn = tank.id == me ? player : tank;
            m_trackMotion[tank.id].update(drawn.position, drawn.hullYaw);
            drawTank(drawn);
        }

    // Drones: their model (defs/visuals.json), the "turret" node turned to aim,
    // in team colours; without one, a base and a small turret of boxes.
    const render::Model* droneModel = visualModel(m_defs.visuals.drone);
    for (const sim::Drone& d : view.drones) {
        if (droneModel) {
            const int teams = teamCount();
            const glm::vec4 color = teams > 1 ? glm::vec4(teamColor(d.team), 1.0f) : glm::vec4(1.0f);
            std::vector<render::NodePose> poses;
            if (const int turret = droneModel->findNode("turret"); turret >= 0)
                poses.push_back({turret, glm::rotate(glm::mat4(1.0f), d.aimYaw, glm::vec3(0, 1, 0))});
            const glm::mat4 root =
                glm::scale(glm::translate(glm::mat4(1.0f), d.position), glm::vec3(m_defs.visuals.drone.scale));
            render::drawModel(m_renderer, *droneModel, root, poses, color, teams > 1 ? 1.0f : 0.0f);
            continue;
        }
        const glm::vec4 tint = teamTint(d.team, teamCount());
        m_renderer.drawMesh(m_cube, boxMatrix(d.hitbox()), glm::vec4(0.45f, 0.47f, 0.5f, 1.0f) * tint);
        glm::mat4 head = glm::translate(glm::mat4(1.0f), d.position + glm::vec3(0, 1.0f, 0));
        head = glm::rotate(head, d.aimYaw, glm::vec3(0, 1, 0));
        m_renderer.drawMesh(m_cube, glm::scale(head, glm::vec3(0.6f, 0.4f, 0.6f)), glm::vec4(0.6f, 0.6f, 0.65f, 1.0f) * tint);
        m_renderer.drawMesh(m_cube, glm::scale(glm::translate(head, glm::vec3(0, 0, 0.5f)), glm::vec3(0.15f, 0.15f, 0.8f)),
                            {0.2f, 0.2f, 0.22f, 1.0f});
    }

    // Pickups: their models (defs/visuals.json), spinning and bobbing; a type
    // without one is a cube (green armor, yellow ammo).
    for (const sim::Pickup& p : view.pickups) {
        const float bob = 0.6f + 0.2f * std::sin(m_time * 3.0f + static_cast<float>(p.id));
        const auto visual = m_defs.visuals.pickups.find(p.type == sim::PickupType::Armor ? "armor" : "ammo");
        const render::Model* model = visual != m_defs.visuals.pickups.end() ? &propModel(visual->second.model) : nullptr;
        if (model && !model->nodes.empty()) {
            // Its bottom where the cube's would be: 0.4 m below the bob height.
            glm::mat4 m = glm::translate(glm::mat4(1.0f), p.position + glm::vec3(0, bob - 0.4f, 0));
            m = glm::rotate(m, m_time * 2.0f, glm::vec3(0, 1, 0));
            render::drawModel(m_renderer, *model, glm::scale(m, glm::vec3(visual->second.scale)));
            continue;
        }
        glm::mat4 m = glm::translate(glm::mat4(1.0f), p.position + glm::vec3(0, bob, 0));
        m = glm::rotate(m, m_time * 2.0f, glm::vec3(0, 1, 0));
        m = glm::scale(m, glm::vec3(0.8f));
        const glm::vec4 c = p.type == sim::PickupType::Armor ? glm::vec4(0.25f, 0.9f, 0.35f, 1.0f)
                                                             : glm::vec4(1.0f, 0.8f, 0.2f, 1.0f);
        m_renderer.drawMesh(m_cube, m, c, render::Material::Unlit);
    }

    drawFlags(view);

    // Projectiles: their weapon's model (defs/visuals.json), nose along the way
    // it flies; a weapon without one shoots cubes of its colour (unlit).
    // Rockets and missiles lay a trail from where their nozzle was last frame.
    std::unordered_map<std::uint32_t, glm::vec3> nozzles;
    for (const sim::Projectile& p : view.projectiles) {
        if (p.weapon) {
            const auto visual = m_defs.visuals.projectiles.find(p.weapon->id);
            if (const render::Model* model =
                    visual != m_defs.visuals.projectiles.end() ? visualModel(visual->second) : nullptr) {
                const float speed = glm::length(p.velocity);
                const glm::vec3 forward = speed > 1e-3f ? p.velocity / speed : glm::vec3(0, 0, 1);
                const glm::vec3 up = std::abs(forward.y) > 0.99f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
                const glm::vec3 side = glm::normalize(glm::cross(up, forward));
                glm::mat4 m(glm::vec4(side, 0.0f), glm::vec4(glm::cross(forward, side), 0.0f), glm::vec4(forward, 0.0f),
                            glm::vec4(p.position, 1.0f));
                render::drawModel(m_renderer, *model, glm::scale(m, glm::vec3(visual->second.scale)));
                if (const sim::ProjectileTrail& trail = visual->second.trail; trail.on) {
                    const glm::vec3 nozzle = p.position + forward * (trail.at * visual->second.scale);
                    if (const auto last = m_trailNozzles.find(p.id); last != m_trailNozzles.end())
                        m_explosions.trail(last->second, nozzle, trail.color, trail.scale);
                    nozzles[p.id] = nozzle;
                }
                continue;
            }
        }
        const glm::vec3 c = p.weapon ? p.weapon->color : glm::vec3(0.6f, 1.0f, 1.0f);
        const float size = std::max(p.radius * 2.5f, 0.25f);
        m_renderer.drawMesh(m_cube, glm::scale(glm::translate(glm::mat4(1.0f), p.position), glm::vec3(size)),
                            glm::vec4(c, 1.0f), render::Material::Unlit);
    }
    m_trailNozzles = std::move(nozzles);
    m_frameLights.clear();
    m_lightPool.collect(m_frameLights);
    for (const render::PointLight& light : m_frameLights)
        m_renderer.addLight(light);
    m_frameDecals.clear();
    m_decalPool.collect(m_frameDecals);
    for (const render::Decal& decal : m_frameDecals)
        m_renderer.addDecal(decal);
    m_explosions.draw(m_renderer, {m_puff, m_cube, m_cylinder, m_shinyMetal});
    for (const Effect& fx : m_effects) {
        const float t = fx.age / fx.duration;
        switch (fx.kind) {
        case Effect::Kind::Sphere: {
            const glm::mat4 m =
                glm::scale(glm::translate(glm::mat4(1.0f), fx.position), glm::vec3(fx.size * (0.3f + 0.7f * t)));
            m_renderer.drawMesh(m_sphere, m, glm::vec4(glm::vec3(fx.color), fx.color.a * (1.0f - t)),
                                render::Material::Unlit);
            break;
        }
        case Effect::Kind::Beam: {
            // Full strength for a moment, then it thins and fades.
            const float fade = 1.0f - glm::smoothstep(0.3f, 1.0f, t);
            // Never thinner than a few pixels where it passes nearest the
            // camera, so a distant beam doesn't break up.
            const glm::vec3 seg = fx.end - fx.position;
            const float k = glm::clamp(glm::dot(camPos - fx.position, seg) / std::max(glm::dot(seg, seg), 1e-6f), 0.0f, 1.0f);
            const float nearest = glm::distance(camPos, fx.position + seg * k);
            const float pixel = 2.0f * std::tan(fov * 0.5f) / std::max(static_cast<float>(px.y), 1.0f);
            const float width = std::max(fx.size * (0.6f + 0.4f * fade), nearest * pixel * 4.0f);
            m_renderer.drawMesh(m_beamTube, segmentMatrix(fx.position, fx.end, width),
                                glm::vec4(glm::vec3(fx.color), fade), render::Material::Beam,
                                glm::distance(fx.position, fx.end), render::kDefaultMaterial, 0.0f,
                                {m_time, static_cast<float>(fx.beam)});
            break;
        }
        case Effect::Kind::Glow: {
            const float fade = 1.0f - t;
            const glm::vec3 hot = glm::vec3(fx.color) * 3.0f + glm::vec3(1.5f);
            m_renderer.drawMesh(m_puff, glm::scale(glm::translate(glm::mat4(1.0f), fx.position),
                                                   glm::vec3(fx.size * (0.7f + 0.3f * fade))),
                                glm::vec4(hot, 0.6f * fade), render::Material::Unlit);
            break;
        }
        }
    }

    // Where the barrel is actually pointing (may differ from screen centre).
    const glm::vec3 muzzle = player.muzzle();
    const glm::vec3 aimDir = player.aimDirection();
    float aimDistance = w.raycastStatic(muzzle, aimDir, 300.0f);
    for (const sim::Tank& t : view.tanks) {
        if (t.id == me || !t.alive || t.hidden || !t.chassis)
            continue;
        if (const auto hit = sim::sweepSphereBox(muzzle, muzzle + aimDir * aimDistance, 0.0f, t.hitbox()))
            aimDistance *= *hit;
    }
    if (!m_options.reticleOnHit)
        aimDistance = m_options.reticleDistance;
    const float target = 1.0f / std::max(aimDistance, 0.5f);
    const float since = std::clamp(m_time - std::exchange(m_reticleTime, m_time), 0.0f, 0.25f);
    if (m_reticleInvDistance <= 0.0f || !player.alive || !m_options.reticleOnHit)
        m_reticleInvDistance = target;
    else // most of the way there in about a tenth of a second
        m_reticleInvDistance += (target - m_reticleInvDistance) * (1.0f - std::exp(-since * 25.0f));
    drawHud(view, player, muzzle + aimDir / m_reticleInvDistance);
}

void Game::drawHud(const game::ClientView& view, const sim::Tank& player, glm::vec3 aimPoint)
{
    const glm::vec2 size = glm::vec2(m_renderer.pixelSize());
    const float scale = std::max(1.0f, size.y / 720.0f);
    auto frameRect = [&](glm::vec2 c, float half, float thick, const glm::vec4& color) {
        m_renderer.drawRect({c.x - half, c.y - half}, {c.x + half, c.y - half + thick}, color);
        m_renderer.drawRect({c.x - half, c.y + half - thick}, {c.x + half, c.y + half}, color);
        m_renderer.drawRect({c.x - half, c.y - half}, {c.x - half + thick, c.y + half}, color);
        m_renderer.drawRect({c.x + half - thick, c.y - half}, {c.x + half, c.y + half}, color);
    };

    // Marks and sensor contacts, drawn through walls. Positions come from the
    // radar (the snapshot has none for enemies behind walls), or from the tank
    // as drawn when it is in sight.
    const game::RadarView radar = currentRadar();
    for (const game::RadarBlip& b : radar.blips) {
        if (!(b.flags & (sim::kContactMarked | sim::kContactSensed)))
            continue;
        const sim::Tank* t = findById(view.tanks, b.id);
        if (!t || !t->chassis)
            continue;
        const glm::vec3 base = t->hidden || !t->alive ? b.position : t->position;
        const float height = t->chassis->hitbox.y;
        if (b.flags & sim::kContactMarked)
            if (const auto p = project(base + glm::vec3(0, 1.5f * height, 0))) {
                const float s = 7.0f * scale;
                m_renderer.drawRect(*p - glm::vec2(s), *p + glm::vec2(s), {1.0f, 0.55f, 0.1f, 0.9f});
            }
        if (b.flags & sim::kContactSensed)
            if (const auto p = project(base + glm::vec3(0, 0.5f * height, 0)))
                frameRect(*p, 14.0f * scale, 2.0f * scale, {1.0f, 0.25f, 0.2f, 0.9f});
    }
    if (radar.valid)
        drawRadar(view, radar, player, scale);

    // Lobbed weapons (grenades, mortars): a second crosshair where the shot
    // would come down, its arc as a dotted line and its blast as a dotted
    // ring on the ground, in the weapon's colour. Dimmer if the fuse runs out
    // in the air first (it bursts there).
    for (std::size_t slot = 0; slot < sim::kWeaponSlots && player.alive; ++slot) {
        const sim::WeaponDef* w = player.weapons[slot];
        if (!w || w->type != sim::WeaponType::Projectile || w->gravity <= 0.0f)
            continue;
        const sim::World::LobPrediction lob = world().predictLob(player, *w);
        const glm::vec4 color{w->color, lob.burst ? 0.5f : 0.9f};
        const float dot = 1.5f * scale;
        for (std::size_t i = 6; i + 3 < lob.path.size(); i += 5)
            if (const auto p = project(lob.path[i]))
                m_renderer.drawRect(*p - glm::vec2(dot), *p + glm::vec2(dot), glm::vec4(w->color, color.a * 0.6f));
        if (w->splashRadius > 0.0f)
            for (int i = 0; i < 24; ++i) {
                const float a = glm::two_pi<float>() * static_cast<float>(i) / 24.0f;
                const glm::vec3 at = lob.end + glm::vec3(std::cos(a), 0.0f, std::sin(a)) * w->splashRadius +
                                     glm::vec3(0.0f, 0.1f, 0.0f);
                if (const auto p = project(at))
                    m_renderer.drawRect(*p - glm::vec2(dot), *p + glm::vec2(dot), glm::vec4(w->color, color.a * 0.5f));
            }
        if (const auto c = project(lob.end)) {
            // Corner brackets round a centre dot: unlike the main crosshair.
            const float half = 9.0f * scale, len = 5.0f * scale, t = 2.0f * scale;
            for (const glm::vec2 s : {glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(-1, 1), glm::vec2(1, 1)}) {
                const glm::vec2 corner = *c + s * half;
                m_renderer.drawRect(glm::min(corner, corner - glm::vec2(s.x * len, s.y * t)),
                                    glm::max(corner, corner - glm::vec2(s.x * len, s.y * t)), color);
                m_renderer.drawRect(glm::min(corner, corner - glm::vec2(s.x * t, s.y * len)),
                                    glm::max(corner, corner - glm::vec2(s.x * t, s.y * len)), color);
            }
            m_renderer.drawRect(*c - glm::vec2(t * 0.75f), *c + glm::vec2(t * 0.75f), color);
        }
    }

    // Crosshair at the projected aim point.
    if (const auto c = project(aimPoint); c && player.alive) {
        const glm::vec4 color =
            m_hitMarker > 0.0f ? glm::vec4(1.0f, 0.25f, 0.2f, 1.0f) : glm::vec4(1.0f, 1.0f, 1.0f, 0.9f);
        const float gap = 5.0f * scale, len = 9.0f * scale, w = 1.5f * scale;
        m_renderer.drawRect({c->x - gap - len, c->y - w}, {c->x - gap, c->y + w}, color);
        m_renderer.drawRect({c->x + gap, c->y - w}, {c->x + gap + len, c->y + w}, color);
        m_renderer.drawRect({c->x - w, c->y - gap - len}, {c->x + w, c->y - gap}, color);
        m_renderer.drawRect({c->x - w, c->y + gap}, {c->x + w, c->y + gap + len}, color);
    }

    // Bottom-left panel, drawn by the UI layer.
    m_hud = {};
    m_hud.visible = true;
    m_hud.hitPoints = player.hitPoints;
    m_hud.maxHitPoints = player.stats.maxHitPoints;
    m_hud.charge = player.charge;
    m_hud.capacitor = player.stats.capacitor;
    for (std::size_t slot = 0; slot < sim::kWeaponSlots; ++slot) {
        const sim::WeaponDef* w = player.weapons[slot];
        if (!w)
            continue;
        ui::HudWeapon hw;
        hw.name = std::string(slot == 0 ? "LMB " : "RMB ") + w->name;
        hw.color = w->color;
        hw.ready = w->cooldown > 0.0f ? 1.0f - player.cooldown[slot] / w->cooldown : 1.0f;
        hw.usable = player.charge >= w->chargeCost && (!w->usesAmmo() || player.ammo[slot] > 0);
        hw.held = w->type == sim::WeaponType::Shield && player.shieldUp;
        if (w->usesAmmo()) {
            hw.ammo = player.ammo[slot];
            hw.maxAmmo = player.stats.maxAmmo[slot];
        }
        m_hud.weapons.push_back(std::move(hw));
    }
    if (const sim::AccessoryDef* a = player.active) {
        m_hud.activeName = "Space " + a->name;
        m_hud.activeOn = player.activeOn;
        if (a->effect == sim::AccessoryEffect::Drone && player.activeCooldown > 0.0f)
            m_hud.activeState = std::format("{:.0f} s", std::ceil(player.activeCooldown));
        else if (player.activeOn)
            m_hud.activeState = "on";
        else
            m_hud.activeState = player.charge >= std::max(a->activationCost, 1.0f) ? "ready" : "no charge";
    }
    m_hud.hint = practice() ? "Tab: loadout" : "Tab: loadout  |  Q: scores  |  B: score list";
    fillMatchHud(view, player);
    if (!player.alive && matchPlaying())
        m_hud.notice = std::format("Destroyed. Respawning in {:.1f} s", std::max(0.0f, player.respawnTimer));
    const float barH = 12.0f * scale;

    // Warnings along the top edge: marked (orange), jammed (purple).
    const float stripH = 6.0f * scale;
    if (player.markedTimer > 0.0f)
        m_renderer.drawRect({0, 0}, {size.x, stripH}, {1.0f, 0.55f, 0.1f, 0.8f});
    if (player.jammed)
        m_renderer.drawRect({0, stripH}, {size.x, stripH * 2.0f},
                            {0.75f, 0.3f, 1.0f, 0.5f + 0.4f * std::sin(m_time * 10.0f)});
    if (m_damageFlash > 0.0f)
        m_renderer.drawRect({0, 0}, size, {0.8f, 0.1f, 0.05f, m_damageFlash * 0.6f});

    // Respawn countdown while destroyed.
    if (!player.alive && matchPlaying()) {
        m_renderer.drawRect({0, 0}, size, {0.15f, 0.0f, 0.0f, 0.45f});
        const float fraction = 1.0f - player.respawnTimer / player.chassis->respawnTime;
        const glm::vec2 lo{size.x * 0.35f, size.y * 0.5f};
        m_renderer.drawRect(lo, {size.x * 0.65f, lo.y + barH}, {0.0f, 0.0f, 0.0f, 0.6f});
        m_renderer.drawRect(lo, {lo.x + size.x * 0.3f * fraction, lo.y + barH}, {1.0f, 1.0f, 1.0f, 0.9f});
    }
    if (!m_mouseCaptured && !m_options.autopilot && !m_ui.overlayOpen())
        m_renderer.drawRect({0, 0}, size, {0.0f, 0.0f, 0.0f, 0.35f}); // mouse released: click to resume
}

void Game::drawFlags(const game::ClientView& view)
{
    const float radius = m_defs.match.flagRadius;
    const render::Model* flagModel = visualModel(m_defs.visuals.flag);
    for (const sim::Flag& f : view.flags) {
        const glm::vec3 color = teamColor(f.team);
        // Base pad: where the flag lives and where its team captures.
        glm::mat4 pad = glm::translate(glm::mat4(1.0f), f.home + glm::vec3(0, 0.04f, 0));
        m_renderer.drawMesh(m_cube, glm::scale(pad, glm::vec3(radius * 2.0f, 0.08f, radius * 2.0f)),
                            glm::vec4(color, 0.35f), render::Material::Unlit);

        // Pole and cloth; a carried flag rides on top of its carrier.
        glm::vec3 base = f.position;
        float pole = 4.0f;
        if (f.state == sim::Flag::State::Carried) {
            const sim::Tank* carrier = findById(view.tanks, f.carrier);
            if (carrier && !carrier->hidden && carrier->chassis)
                base.y += carrier->chassis->hitbox.y;
            pole = 2.6f;
        }
        const float blink = f.state == sim::Flag::State::Dropped ? 0.6f + 0.4f * std::sin(m_time * 8.0f) : 1.0f;
        if (flagModel) {
            // Its model (defs/visuals.json), turning slowly about the pole, the
            // "cloth" node swaying; smaller on a carrier, like the boxes' pole.
            glm::mat4 root = glm::translate(glm::mat4(1.0f), base);
            root = glm::rotate(root, m_time * 1.5f + static_cast<float>(f.team), glm::vec3(0, 1, 0));
            root = glm::scale(root, glm::vec3(m_defs.visuals.flag.scale * pole / 4.0f));
            std::vector<render::NodePose> poses;
            if (const int cloth = flagModel->findNode("cloth"); cloth >= 0)
                poses.push_back({cloth, glm::rotate(glm::mat4(1.0f), 0.15f * std::sin(m_time * 6.0f), glm::vec3(0, 0, 1))});
            render::drawModel(m_renderer, *flagModel, root, poses, glm::vec4(color * blink, 1.0f), 1.0f);
            continue;
        }
        m_renderer.drawMesh(m_cube,
                            glm::scale(glm::translate(glm::mat4(1.0f), base + glm::vec3(0, pole * 0.5f, 0)),
                                       glm::vec3(0.12f, pole, 0.12f)),
                            {0.75f, 0.75f, 0.78f, 1.0f});
        glm::mat4 cloth = glm::translate(glm::mat4(1.0f), base + glm::vec3(0, pole - 0.5f, 0));
        cloth = glm::rotate(cloth, m_time * 1.5f + static_cast<float>(f.team), glm::vec3(0, 1, 0));
        cloth = glm::rotate(cloth, 0.15f * std::sin(m_time * 6.0f), glm::vec3(0, 0, 1));
        cloth = glm::translate(cloth, glm::vec3(0.75f, 0, 0));
        m_renderer.drawMesh(m_cube, glm::scale(cloth, glm::vec3(1.5f, 0.9f, 0.06f)), glm::vec4(color * blink, 1.0f),
                            render::Material::Unlit);
    }
}

void Game::fillMatchHud(const game::ClientView& view, const sim::Tank& player)
{
    ui::HudMatch& h = m_hud.match;
    const sim::WorldRules& rules = world().rules();
    const sim::MatchState& match = view.match;
    const bool ffa = rules.teams <= 1;
    const bool ctf = rules.mode == sim::GameMode::CaptureTheFlag;
    auto carrying = [&](std::uint32_t id) {
        return std::any_of(view.flags.begin(), view.flags.end(), [&](const sim::Flag& f) {
            return f.state == sim::Flag::State::Carried && f.carrier == id;
        });
    };

    if (!practice()) {
        h.mode = sim::modeName(rules.mode);
        const char* unit = ctf ? "captures" : ffa ? "points" : "kills";
        h.goal = rules.scoreLimit > 0 ? std::format("first to {} {}", rules.scoreLimit, unit) : "no score limit";
        if (rules.timeLimit > 0.0f && match.phase == sim::MatchPhase::Playing)
            h.clock = clockText(rules.timeLimit - match.elapsed);
        if (!ffa) {
            for (int team = 0; team < rules.teams; ++team) {
                ui::HudTeam t;
                t.name = sim::teamName(team);
                t.color = teamColor(team);
                t.score = match.teamScores[static_cast<std::size_t>(team)];
                t.mine = team == player.team;
                for (const sim::Flag& f : view.flags) {
                    if (f.team != team)
                        continue;
                    if (f.state == sim::Flag::State::Carried)
                        t.flag = "flag taken";
                    else if (f.state == sim::Flag::State::Dropped)
                        t.flag = std::format("flag dropped ({:.0f} s)", std::ceil(f.returnTimer));
                }
                h.teams.push_back(std::move(t));
            }
        } else {
            int rank = 1;
            for (const sim::Tank& t : view.tanks)
                if (t.id != player.id && t.score > player.score)
                    ++rank;
            h.standing = std::format("{} of {} - {} point{}", ordinal(rank), view.tanks.size(), player.score,
                                     player.score == 1 ? "" : "s");
        }
        if (ctf && carrying(player.id))
            h.standing = "You have the flag: bring it home!";
    }

    // Scoreboard: held Q, or between matches.
    const bool* keys = SDL_GetKeyboardState(nullptr);
    const bool intermission = match.phase == sim::MatchPhase::Intermission;
    h.scoreboard = intermission || (keys[SDL_SCANCODE_Q] && !m_ui.overlayOpen());
    h.showCaptures = ctf;
    h.sideList = m_sideList;
    {
        std::vector<const sim::Tank*> sorted;
        for (const sim::Tank& t : view.tanks)
            sorted.push_back(&t);
        std::sort(sorted.begin(), sorted.end(), [&](const sim::Tank* a, const sim::Tank* b) {
            if (!ffa && a->team != b->team) {
                const int sa = match.teamScores[static_cast<std::size_t>(std::clamp(a->team, 0, sim::kMaxTeams - 1))];
                const int sb = match.teamScores[static_cast<std::size_t>(std::clamp(b->team, 0, sim::kMaxTeams - 1))];
                return sa != sb ? sa > sb : a->team < b->team; // keep each team together
            }
            return a->score != b->score ? a->score > b->score : a->id < b->id;
        });
        for (const sim::Tank* t : sorted) {
            ui::HudScoreRow row;
            row.name = t->name.empty() ? std::format("tank {}", t->id) : t->name;
            if (!ffa) {
                row.team = sim::teamName(t->team);
                row.color = teamColor(t->team);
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
        constexpr std::size_t kSideRows = 12;
        if (h.rows.size() <= kSideRows) {
            h.side = h.rows;
        } else {
            h.side.assign(h.rows.begin(), h.rows.begin() + kSideRows - 1);
            const auto mine = std::find_if(h.rows.begin(), h.rows.end(), [](const ui::HudScoreRow& r) { return r.me; });
            const auto last = mine != h.rows.end() && mine - h.rows.begin() >= static_cast<std::ptrdiff_t>(kSideRows - 1)
                                  ? mine
                                  : h.rows.begin() + kSideRows - 1;
            h.side.push_back(*last);
        }
    }

    if (intermission) {
        if (ffa)
            h.banner = match.winnerTank == 0           ? std::string("Draw")
                       : match.winnerTank == player.id ? std::string("You win!")
                                                       : tankName(match.winnerTank) + " wins";
        else
            h.banner = match.winnerTeam < 0              ? std::string("Draw")
                       : match.winnerTeam == player.team ? std::string("Your team wins!")
                                                         : std::string(sim::teamName(match.winnerTeam)) + " team wins";
        h.bannerSub = std::format("Next match in {:.0f} s", std::ceil(std::max(0.0f, match.intermissionLeft)));
    }
}

} // namespace tg::client
