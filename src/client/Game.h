#pragma once

// A game session in the client: either offline (a local World) or online
// (a ClientSession predicting against an authoritative server). Both produce a
// ClientView that is drawn the same way.

#include "audio/Audio.h"
#include "core/FixedTimestep.h"
#include "game/ClientSession.h"
#include "game/ClientSettings.h"
#include "game/Content.h"
#include "game/ControlsHelp.h"
#include "game/LocalServer.h"
#include "net/Transport.h"
#include "online/CentralClient.h"
#include "render/Explosions.h"
#include "render/MapDraw.h"
#include "render/Model.h"
#include "render/Renderer.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/MapBinary.h"
#include "sim/Visibility.h"
#include "sim/World.h"
#include "ui/Ui.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

union SDL_Event;
struct SDL_Window;

namespace tg::client
{

struct GameOptions
{
    // Build: a role preset, or a chassis' starter build with optional overrides.
    std::string preset;
    std::string chassis = "medium";
    std::optional<std::string> mainWeapon;
    std::optional<std::string> altWeapon; // "none" removes it
    std::optional<std::string> active;    // "none" removes it
    std::optional<std::vector<std::string>> passives;

    std::string map = "proving_ground"; // offline only; online the server picks
    int bots = 0;                       // > 0: a match against them on map, in mode (default tdm)
    std::string botSkill = "easy";      // easy, normal or hard
    std::string mode;                   // offline: ffa, tdm or ctf; empty = practice (no match rules)
    bool sound = true;
    bool autopilot = false;         // drives and fires on its own (smoke tests, demos)
    bool perfOverlay = false;       // start with the performance overlay (P) showing
    bool openLoadoutScreen = false; // show the loadout screen once spawned (UI work)
    bool startInMenu = false;       // no --connect, --map or --mode: start at the main menu
    bool nameSet = false;           // --name given (else the settings file's name)
    bool reticleSet = false;        // --reticle given (else the settings file's choice)
    // The crosshair: on what the barrel's line hits (eased between near and
    // far hits), or at a fixed distance along it, so it only moves with the aim.
    bool reticleOnHit = true;
    float reticleDistance = 50.0f; // metres, for the fixed reticle

    std::string connectHost; // empty = offline
    std::uint16_t port = 0;
    std::string playerName = "player";
    std::string room;               // online: the room to join by name; empty = where the server puts newcomers
    std::string centralUrl;         // --central: the account service (kept in the settings); empty = the settings'
    bool noAuth = false;            // join connectHost directly, without a ticket (a local no-auth server)
    std::int64_t serverId = 0;      // join this listed server (from the account service) instead of connectHost
    std::string claimServer;        // --claim-server CODE: claim a game server for the signed-in account
    bool noRemember = false;        // --no-remember: start signed out, keep no sign-in (a second test account)
    std::filesystem::path cacheDir; // downloaded maps and models; empty = the user's app data folder
    net::LinkSimulation link;
};

class Game
{
public:
    Game();
    ~Game();

    bool Init(SDL_Window* window, const GameOptions& options, std::string* error);
    void HandleEvent(const SDL_Event& event);
    // Advances by real elapsed seconds and renders. Returns false on a fatal error.
    bool Frame(double elapsedSeconds);
    [[nodiscard]] bool WantsQuit() const
    {
        return m_quit;
    }
    [[nodiscard]] const char* BackendName() const
    {
        return m_renderer.BackendName();
    }
    // Short status for the window title (build, network stats when online).
    [[nodiscard]] std::string StatusText() const;

private:
    struct Effect
    {
        enum class Kind
        {
            SPHERE,
            BEAM,
            GLOW
        } kind = Kind::SPHERE;
        glm::vec3 position{0.0f};
        glm::vec3 end{0.0f}; // beams
        glm::vec4 color{1.0f};
        float size = 1.0f; // sphere diameter, beam thickness, glow size
        float age = 0.0f;
        float duration = 0.2f;
        render::BeamStyle beam = render::BeamStyle::LASER;
    };

    bool Connect(std::string* error);
    bool StartOnline(std::string* error); // connect, then play
    // A match against bots: joins a server of our own (game/LocalServer.h).
    bool StartBots(std::string* error);    // m_options.map, mode, bots and botSkill
    bool StartOffline(std::string* error); // m_options.map and mode
    void EnterPlay();                      // the world is ready: set up the view, take the mouse
    void DropGame();                       // forgets the session or offline world
    void OpenMainMenu(const std::string& status, bool bad);
    void SaveSettings();
    // The settings screen (GameSettings.cpp): the mouse, the keys and the display.
    void ApplyDisplay(); // full screen and vertical sync, from the settings
    void SetFullscreen(bool on);
    void RefreshSettings(const std::string& note = {}); // the window, from the settings
    void HandleSettingsAction(const ui::UiAction& a);
    [[nodiscard]] bool Held(game::ControlAction action) const; // a key or button of it is down
    // The first key for an action, short, as the HUD shows it ("Tab", "LMB"), or "" if it has none.
    [[nodiscard]] std::string KeyFor(game::ControlAction action) const;
    [[nodiscard]] std::string HudHint() const;
    void FillControlsHelp();                        // m_hud.help
    void FillSpawnPrompt(const sim::Tank& player);  // not in the world yet: how to get there
    void ControlsLearned();                         // the list of controls no longer comes up by itself
    void HandleControl(game::ControlAction action); // one that acts when pressed
    bool m_vsync = true;                            // as the window has it
    // Sets the renderer's shadow quality and what the in-game menu shows.
    void ApplyGraphicsQuality(render::Quality quality);
    void HandleUiActions();
    void JoinListed(online::ListedServer server, const std::string& name);
    void UpdateQuickplay(); // m_account's Quickplay fields
    // Signing in (Phase 9): the central client, its events, the account strip.
    void StartCentral();
    void PollCentral();
    [[nodiscard]] bool InGame() const
    {
        return m_session || m_world;
    }
    [[nodiscard]] bool InLobby() const;
    // The room browser: opens it (subscribing to the list), refreshes it.
    void OpenRooms();
    void RefreshRoomBrowser();
    void SendCreateRoom(const ui::CreateRoomForm& form);
    // Chat: a line from the server; a line typed in the chat box (text or a /command).
    void ShowChat(const net::ChatMessage& line);
    void SubmitChat(const std::string& typed);
    void ChatNote(const std::string& text); // a local line in the chat feed
    [[nodiscard]] bool Blocked(const std::string& name) const;
    // After a Welcome (the first, or a new room's): fetch the room's content,
    // check it, send Ready and wait for our tank.
    bool EnterRoom(std::string* error);
    // Forgets what was drawn of the last room and sets up for the current one.
    void ResetRoomView();
    // Polls the network: content chunks go to the download, the rest to the
    // session. Returns false (with *error) if the server went away.
    bool PumpNetwork(std::uint32_t waitMs, std::string* error);
    // Trust on first use: remembers the server's key, warns if it changed.
    void CheckServerKey();
    bool FetchContent(std::string* error);
    // A frame of the loading screen: text, and a progress bar unless progress < 0.
    void DrawLoading(const std::string& text, float progress);
    // Waits for data files the browser version downloads when needed, showing how far it is. Elsewhere they
    // are all here. False (with *error) if one can't be had, or the server went away meanwhile.
    bool FetchDataFiles(const std::vector<std::filesystem::path>& files, const std::string& what, std::string* error);
    // The models every match draws and the map materials' textures: at start, or in a browser before the first match.
    bool LoadKit(std::string* error);
    // A map of ours by name: the models it places, for FetchDataFiles.
    [[nodiscard]] std::vector<std::filesystem::path> ModelsOfMap(const std::string& name) const;
    bool LoadMap(const std::string& name, std::optional<sim::CompiledMap>& map, std::string* error);
    std::optional<sim::Loadout> BuildLoadout(std::string* error) const;
    void RequestLoadout(const sim::Loadout& loadout, const std::string& label);
    void ToggleLoadoutScreen();
    [[nodiscard]] const sim::Tank* LocalTank() const;
    void Notify(ui::MessageKind kind, const std::string& text);
    [[nodiscard]] const sim::World& GetWorld() const;
    [[nodiscard]] std::uint32_t LocalTankId() const;
    [[nodiscard]] int TeamCount() const;
    [[nodiscard]] bool IsEnemy(const sim::Tank& me, std::uint32_t otherId, int otherTeam) const;

    sim::TankInput SampleInput();
    void SetMouseCaptured(bool captured);
    void OpenGameMenu();
    // In a browser: follows what it did by itself with the mouse and full screen.
    void CheckBrowser();
    void ConsumeEvents(const std::vector<sim::SimEvent>& events);
    void PlaySound(const sim::SimEvent& e);
    bool StepOnline(double elapsedSeconds);
    void StepOffline(double elapsedSeconds);
    game::ClientView OfflineView(float alpha) const;
    void Draw(const game::ClientView& view);
    double m_moverTick = 0.0; // the (fractional) tick movers are drawn at this frame
    const render::Model& PropModel(const std::string& name);
    // A visuals.json entry's model, or nullptr if it names none or it didn't load.
    const render::Model* VisualModel(const sim::PartVisual& visual);
    void DrawTank(const sim::Tank& t);
    void DrawHud(const game::ClientView& view, const sim::Tank& player, glm::vec3 aimPoint);
    [[nodiscard]] game::RadarView CurrentRadar() const;
    void DrawRadar(const game::ClientView& view, const game::RadarView& radar, const sim::Tank& player, float scale);
    void DrawFlags(const game::ClientView& view);
    void FillMatchHud(const game::ClientView& view, const sim::Tank& player);
    [[nodiscard]] bool MatchPlaying() const;
    [[nodiscard]] bool Practice() const
    {
        return !m_session && m_options.mode.empty();
    }
    // Player or bot name for messages ("tank 7" if unknown).
    [[nodiscard]] std::string TankName(std::uint32_t id) const;
    [[nodiscard]] std::optional<glm::vec2> Project(const glm::vec3& world) const;
    // The rules in play: ours, with the weapon values the room we are in changes.
    [[nodiscard]] const sim::Defs& RoomDefs() const;
    void MakeShieldArcs(const sim::Defs& defs); // panels for its shields' arcs
    [[nodiscard]] glm::vec3 WeaponColor(std::uint16_t weaponIndex) const;

    SDL_Window* m_window = nullptr;
    GameOptions m_options;
    std::filesystem::path m_dataDir;
    render::Renderer m_renderer;
    ui::Ui m_ui; // after the renderer: shuts down first
    ui::HudState m_hud;
    audio::Audio m_audio;
    // Where each frame's time goes (the performance overlay, P).
    FrameProfile m_profile;
    bool m_perfVisible = false;
    game::ControlsHelp m_controlsHelp;
    bool m_spawnPressed = false; // fired while waiting to spawn: asked for until the tank is in
    bool m_holdFire = false;     // and that press isn't a shot
    std::size_t m_lastViewTanks = 0;
    // How far each tank's treads and wheels have rolled, by tank id.
    std::unordered_map<std::uint32_t, sim::TrackMotion> m_trackMotion;
    float m_nextGpuTiming = 0.0f;
    std::vector<std::pair<std::string_view, double>> m_gpuTimes;
    void FillPerfOverlay();
    std::vector<audio::EngineSource> m_engineSources; // this frame's
    void ApplyVolumes();
    render::MeshId m_cube = render::INVALID_MESH;
    render::MeshId m_wedge = render::INVALID_MESH;
    render::MeshId m_cylinder = render::INVALID_MESH;
    render::MeshId m_sphere = render::INVALID_MESH;
    render::MeshId m_puff = render::INVALID_MESH;               // explosions' low-poly ball
    render::MaterialId m_shinyMetal = render::DEFAULT_MATERIAL; // shell casings' polished brass
    render::MeshId m_beamTube = render::INVALID_MESH;
    render::MeshId m_shieldSphere = render::INVALID_MESH;  // a smooth ball for the Shield Projector's bubble
    std::map<int, render::MeshId> m_shieldArcs;            // Directional Shield panels, by arc (degrees)
    std::unordered_map<std::uint32_t, float> m_shieldHits; // tank -> when its shield last stopped a shot
    render::MeshId m_ground = render::INVALID_MESH;
    bool m_kitLoaded = false;
    render::MapLooks m_looks; // defs/materials.json: how map shapes and the ground look
    // Models (map props and the tank kit) by content hash, loaded the first
    // time they are drawn; an empty model if the file failed to load (logged
    // once). Online they come from the server's manifest, so two servers'
    // versions of a model don't mix; m_modelKeys maps names to hashes and is
    // cleared whenever the content changes.
    std::map<std::string, render::Model> m_propModels;
    std::map<std::string, std::string> m_modelKeys;

    sim::Defs m_defs;
    FixedTimestep m_clock{60.0};

    // Offline.
    std::unique_ptr<sim::World> m_world;
    std::uint32_t m_offlineTankId = 0;
    sim::Visibility m_offlineVisibility; // offline play builds its own radar
    std::vector<sim::Tank> m_prevTanks;
    std::vector<sim::Projectile> m_prevProjectiles;
    std::unordered_map<std::uint32_t, glm::vec3> m_trailNozzles; // by projectile id: where its trail left off

    // Online.
    std::unique_ptr<game::LocalServer> m_localServer; // in a match against bots; outlives the connection to it
    std::unique_ptr<net::ClientTransport> m_transport;
    std::unique_ptr<game::ClientSession> m_session;
    std::unique_ptr<game::ContentCache> m_cache;
    std::unique_ptr<game::ContentDownload> m_content; // what the server's manifest listed, online
    std::vector<net::TransportEvent> m_netEvents;
    std::uint32_t m_roomChangesSeen = 0;
    std::uint64_t m_roomListsSeen = 0;
    std::string m_serverAddress;     // as typed, for the menus and the recent list
    std::string m_serverFingerprint; // the server's identity key, readable
    std::string m_keyWarning;        // shown once the game is up
    std::string m_dropReason;        // why StepOnline() gave up
    std::string m_lastDirect;        // who /r replies to
    game::ClientSettings m_settings;
    std::unique_ptr<online::CentralClient> m_central;
    ui::AccountState m_account;
    std::map<std::string, std::string> m_providerIds; // button label -> provider
    std::vector<online::ListedServer> m_servers;      // the menu's server list
    bool m_serversListed = false;                     // it has come at least once
    double m_serversAt = -1e9;                        // when it was last asked for
    std::optional<online::JoinTicket> m_ticket;       // Join(): what the account service sent
    std::string m_joinFailure;                        // Join(): why it sent none
    bool m_joinWaiting = false;
    // Asks the account service for a ticket to the server named by
    // m_options (serverId, or connectHost:port), waiting for the answer.
    bool FetchTicket(const net::PublicKey& connectionKey, std::string* error);
    std::int64_t m_serverId = 0; // the listed server we're on (from the ticket), or 0

    // Friends (GameFriends.cpp): the lists and chats from the account
    // service, the friends window, presence, and account blocks on servers.
    void OnFriendsEvent(online::CentralEvent& e);
    void OpenFriends();
    void RefreshFriends(); // the window, from the state below
    void HandleFriendAction(const ui::UiAction& a);
    void UpdatePresence(); // tells friends where we are (throttled)
    void SendBlockList();  // to the game server, when signed in
    void ForgetFriends();  // signed out
    [[nodiscard]] std::string FriendStatus(const online::FriendInfo& f) const;
    [[nodiscard]] bool AccountBlocked(const std::string& name) const;
    std::int64_t m_accountId = 0;
    std::string m_accountName;
    online::FriendLists m_friends;
    std::map<std::int64_t, std::vector<ui::FriendChatRow>> m_friendChats;
    std::map<std::int64_t, int> m_friendUnread;
    std::int64_t m_selectedFriend = 0;
    std::string m_friendsNote;
    bool m_friendsNoteBad = false;
    bool m_socialOpen = false;
    double m_presenceAt = -1e9;

    // Stats and leaderboards (GameStats.cpp).
    void OnStatsEvent(const online::CentralEvent& e);
    void HandleStatsAction(const ui::UiAction& a);
    void RefreshStats();
    std::optional<online::StatsView> m_stats; // as last fetched
    std::string m_statsSeason;                // the season asked for (empty: the current one)
    bool m_statsLoading = false;
    std::string m_statsNote;
    std::mutex m_openUrlMutex;
    std::vector<std::string> m_openUrls; // from the central client's thread: opened on this one
    std::filesystem::path m_settingsFile;
    std::map<int, render::MeshId> m_groundMeshes; // by size, so revisiting a map reuses its ground

    // Match state as last drawn (online it comes from snapshots).
    sim::MatchState m_match;
    std::vector<sim::Flag> m_flags;
    std::vector<sim::Tank> m_viewTanks;

    glm::mat4 m_lastViewProj{1.0f};
    glm::vec3 m_lastCameraPos{0.0f};
    float m_time = 0.0f;
    float m_aimYaw = 0.0f;
    float m_aimPitch = 0.0f;
    bool m_aimInitialized = false;
    bool m_mouseCaptured = false;
    // In a browser (CheckBrowser): it has given the mouse, when the game
    // wanted it and last asked, and when the browser took it back.
    bool m_browserMouse = false;
    float m_mouseWantedAt = 0.0f;
    float m_mouseAskedAt = 0.0f;
    float m_mouseLostAt = -1.0f;
    bool m_quit = false;
    bool m_sideList = true; // B toggles the compact score list
    float m_hitMarker = 0.0f;
    // The crosshair's distance along the barrel's line, eased (as 1/distance,
    // which is roughly how it moves on screen) so it glides instead of
    // snapping when the line goes from a near hit to a far one. 0: not yet.
    float m_reticleInvDistance = 0.0f;
    float m_reticleTime = 0.0f;
    float m_damageFlash = 0.0f;
    std::vector<float> m_targetFlash; // per target, seconds remaining
    std::vector<Effect> m_effects;
    render::Explosions m_explosions;
    // Camera shake from nearby blasts, 0-1; it dies away.
    float m_shake = 0.0f;
    float m_frameDt = 0.0f; // this frame's seconds (effects that stream from tanks as they're drawn)
    // Shakes the camera by `strength` (0-1) at the blast, less with distance, none past `range` metres.
    void ShakeFrom(const glm::vec3& position, float strength, float range);
    // One nozzle of Turbo Boost or Jump Jets, this frame: its flame and what streams off it.
    void EmitThrust(const glm::vec3& at, const glm::vec3& dir, render::Thrust style, float scale);
    [[nodiscard]] glm::vec3 ShakeOffset() const;
    // Short-lived lights (muzzle flashes, explosions, burning wrecks) and
    // scorch marks, handed to the renderer each frame.
    render::LightPool m_lightPool{64};
    render::DecalPool m_decalPool{128};
    std::vector<render::PointLight> m_frameLights;
    std::vector<render::Decal> m_frameDecals;
    // The effects the preset and the menu's switches give.
    void ApplyEffects();
};

} // namespace tg::client
