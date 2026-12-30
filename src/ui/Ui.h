#pragma once

// RmlUi layer of the client: the combat HUD panel, a message feed, the
// loadout screen, the main menu, the in-game menu and the room browser.
// Documents and styles live in data/ui/. Drawn on top of the scene through
// Renderer::SetUiLayer. What the player picks in the menus comes back to the
// game as UiActions (TakeActions()); the game decides what each one does.

#include "game/Controls.h"
#include "game/LoadoutEditor.h"
#include "sim/Defs.h"

#include <glm/vec3.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

union SDL_Event;

namespace tg::render
{
class Renderer;
}

namespace tg::ui
{

// What the HUD panel shows, filled in by the game each frame.
struct HudWeapon
{
    std::string name;
    glm::vec3 color{1.0f};
    float ready = 1.0f; // 0..1 cooldown progress
    bool usable = true; // enough charge and ammo
    bool held = false;  // shield up
    int ammo = -1;      // -1 = unlimited
    int maxAmmo = 0;
};
// Match bar along the top (mode, team scores, clock) and the scoreboard.
struct HudTeam
{
    std::string name;
    glm::vec3 color{1.0f};
    int score = 0;
    bool mine = false;
    std::string flag; // capture the flag: "", "flag taken", "flag dropped"
};
struct HudScoreRow
{
    std::string name;
    std::string team; // empty in free-for-all
    glm::vec3 color{1.0f};
    int score = 0, kills = 0, deaths = 0, captures = 0;
    bool me = false;
    bool carrier = false; // carrying a flag
    bool alive = true;
    int rankTier = 0; // season rank tier: 0 none, 1 Bronze ... 5 Diamond
};
struct HudMatch
{
    std::string mode;     // "Capture the flag"; empty hides the bar
    std::string goal;     // "First to 3 captures"
    std::string clock;    // "8:41", or "" with no time limit
    std::string standing; // free-for-all: "2nd of 8 - 5 points"
    std::vector<HudTeam> teams;
    bool showCaptures = false;
    bool scoreboard = false;       // held key or intermission
    std::vector<HudScoreRow> rows; // sorted
    bool sideList = false;         // compact always-on list, top right
    std::vector<HudScoreRow> side; // its rows (the leaders, plus you)
    std::string banner;            // match result, during the intermission
    std::string bannerSub;         // "Next match in 7 s"
};

// One line of the performance overlay: a section of the frame.
struct HudPerfRow
{
    std::string name;
    double averageMs = 0.0;
    double worstMs = 0.0;
    bool gpu = false; // measured on the GPU (now and then)
};
struct HudPerf
{
    bool visible = false;
    std::string summary;            // fps, frame time and budget
    std::vector<std::string> notes; // draw calls, culled, lights...
    std::vector<HudPerfRow> rows;
    double budgetMs = 1000.0 / 60.0;
};

// The list of controls over a match.
struct HudHelpRow
{
    std::string keys, what;
    bool done = false; // ticked off
};
struct HudHelp
{
    std::vector<HudHelpRow> rows; // empty: not shown
    std::string note;
};

struct HudState
{
    bool visible = false;
    float hitPoints = 0.0f, maxHitPoints = 1.0f;
    float charge = 0.0f, capacitor = 1.0f;
    std::vector<HudWeapon> weapons;
    std::string activeName;  // empty = no active accessory
    std::string activeState; // "ready", "on", "12 s"...
    bool activeOn = false;
    std::string notice;       // centre of the screen (respawn countdown)
    std::string noticeDetail; // a smaller line under it
    std::string hint;         // bottom right
    HudMatch match;
    HudPerf perf;
    HudHelp help;
};

enum class MessageKind
{
    INFO,
    GOOD,
    BAD
};

// Main menu.
struct MainMenuState
{
    std::string name;
    std::string address;
    std::vector<std::string> recent; // servers, most recent first
    std::vector<std::string> maps;   // offline
    std::string offlineMap;
    std::string offlineMode; // "", ffa, tdm or ctf
    // Against bots.
    std::string botMap, botMode, botSkill;
    int botCount = 7;
    std::string status;
    bool statusBad = false;
    bool busy = false;   // connecting: the buttons wait
    bool noAuth = false; // join by address without the account service (a local server)
};

// A row of the main menu's server list (from the central service).
struct ServerRow
{
    std::string name;
    std::string detail; // "12 of 64 players - 3 rooms - 203.0.113.7:27650"
    bool official = false;
};

// The account strip on the main menu (only with a central service).
struct AccountState
{
    bool enabled = false;               // a central service is configured
    std::string name;                   // signed in as; empty = signed out
    std::vector<std::string> providers; // "Discord", "GitHub", "Google", "Test sign-in"
    std::string note;                   // "Finish signing in in your browser", errors
    bool noteBad = false;
    bool waiting = false;           // the browser is open: Cancel instead of the buttons
    std::vector<ServerRow> servers; // the server list
    std::string serversNote;        // "No servers are listed right now", errors
    bool quickplay = false;         // Quickplay has a server to join
    std::string quickplayNote;      // which one, or why it can't
};

// Room browser.
struct RoomRow
{
    std::uint32_t id = 0;
    std::string name;
    std::string detail;  // "Capture the flag on Twin Bases - Red 2, Blue 1 - 8:41 left"
    std::string players; // "5 + 4 bots"
    bool mine = false;
    bool permanent = true;
    bool full = false;
};
struct RoomModeChoice
{
    int id = 0; // sim::GameMode
    std::string name;
};
struct RoomBrowserState
{
    std::string server;
    bool inLobby = true;
    std::vector<RoomRow> rooms;
    bool canCreate = false;
    std::vector<std::string> maps;
    std::vector<RoomModeChoice> modes;
    std::vector<std::string> scripts;
    int maxBots = 0;
    std::string suggestedName; // the create form's name to start with
};
// The create-room form as filled in (numbers as typed; the game checks them).
struct CreateRoomForm
{
    std::string name;
    std::string map;
    int mode = 0;
    bool friendlyFire = false;
    std::string bots, scoreLimit, minutes;
    int botSkill = 1;
    std::vector<std::string> scripts;
};

struct UiAction
{
    enum class Kind
    {
        CONNECT,      // name, address
        PLAY_OFFLINE, // name, map, mode
        PLAY_BOTS,    // name, map, mode, text: the bots' skill, count
        QUIT,
        RESUME, // the in-game menu closed
        OPEN_ROOMS,
        OPEN_LOADOUT,
        LEAVE_ROOM,  // back to the lobby
        MAIN_MENU,   // disconnect / leave the offline game
        JOIN_ROOM,   // roomId
        CREATE_ROOM, // form
        ROOMS_CLOSED,
        SIGN_IN, // provider
        SIGN_OUT,
        CANCEL_SIGN_IN,
        JOIN_LISTED, // name, serverIndex: a server from the list
        QUICKPLAY,   // name: the server beside the account service
        REFRESH_SERVERS,
        OPEN_FRIENDS,
        FRIENDS_CLOSED,
        FRIEND_ADD,            // name
        FRIEND_ACCEPT,         // accountId
        FRIEND_DECLINE,        // accountId: decline theirs, or withdraw ours
        FRIEND_SELECT,         // accountId: show the conversation
        FRIEND_REMOVE,         // accountId
        FRIEND_BLOCK,          // accountId
        FRIEND_UNBLOCK,        // accountId
        FRIEND_SEND,           // accountId, text
        FRIEND_APPEAR_OFFLINE, // flag
        OPEN_STATS,
        STATS_CLOSED,
        STATS_SEASON, // text: the season to show
        OPEN_SETTINGS,
        SETTINGS_CLOSED,
        ADJUST_SETTING, // text: sensitivity or fov, flag: up (else down); or invert, fullscreen or vsync to switch
        BIND_KEY,       // control, slot, input (0 clears it)
        RESET_CONTROLS,
        OPEN_LOGS,      // the folder of log files and crash reports
        CYCLE_GRAPHICS, // the settings' Graphics button: the next quality preset
        TOGGLE_EFFECT,  // text: the effect (bloom, fxaa, ssao, lights, decals) to switch
        ADJUST_VOLUME,  // text: master, effects, engines or interface; flag: up (else down)
    };
    Kind kind = Kind::RESUME;
    std::string name, address, map, mode, provider;
    std::uint32_t roomId = 0;
    std::size_t serverIndex = 0;
    bool noAuth = false; // Connect: without the account service
    std::int64_t accountId = 0;
    std::string text;
    int count = 0;
    bool flag = false;
    game::ControlAction control = game::ControlAction::COUNT;
    std::size_t slot = 0;
    int input = 0;
    CreateRoomForm form;
};

// The settings screen's mouse, keys and display (graphics and sound have their own setters).
struct SettingsKeyRow
{
    game::ControlAction action = game::ControlAction::COUNT;
    std::string name;
    std::array<std::string, game::KEYS_PER_ACTION> keys; // "W", "Left mouse"; empty: none
};
struct SettingsState
{
    std::string sensitivity; // "1.0"
    std::string fieldOfView; // "70"
    bool invertMouse = false;
    bool fullscreen = false;
    bool vsync = true;
    bool vsyncChoice = true; // the window can do without
    std::vector<SettingsKeyRow> keys;
    std::string logFile; // this run's, or why there is none
    bool logFolder = true; // the player can open it (not in a browser)
    std::string note;    // "F was Reverse, which now has no key"
};

// The friends window: lists on the left, the chat with one friend on the right.
struct FriendRow
{
    std::int64_t id = 0;
    std::string name;
    std::string status; // "In Gatehouse TDM on Presence Arena", "In the menus", "Offline"
    bool online = false;
    int unread = 0;
};
struct PersonRow
{
    std::int64_t id = 0;
    std::string name;
};
struct FriendChatRow
{
    std::string who, text;
    bool mine = false;
    bool system = false; // "Bert is offline: not sent"
};
struct FriendsState
{
    bool connected = false;
    bool appearOffline = false;
    std::vector<FriendRow> friends;
    std::vector<PersonRow> incoming, outgoing, blocked;
    std::int64_t selected = 0;
    std::string selectedName, selectedStatus;
    std::vector<FriendChatRow> conversation;
    std::string note;
    bool noteBad = false;
};

// The stats window (Phase 9 milestone 6): your season, and its leaderboard.
struct StatsLine
{
    std::string label, value;
};
struct StatsLeaderRow
{
    long long place = 0;
    std::string name;
    int tier = 0, rating = 0, matches = 0, wins = 0;
    bool mine = false;
};
struct StatsState
{
    bool loading = false;
    std::vector<std::string> seasons; // newest first
    std::string season, seasonInfo;   // "Ends 1 January", "Finished"
    bool hasMine = false;
    int tier = 0;
    std::string headline, placement; // "Rating 1,084 (best 1,112)", "Ranked after 3 more matches"
    std::vector<StatsLine> mine;
    std::vector<StatsLeaderRow> leaders;
    std::string note;
    bool noteBad = false;
};

// A season rank tier's name ("Gold"; "Unranked" for 0) and colour.
[[nodiscard]] const char* RankTierName(int tier);
[[nodiscard]] glm::vec3 RankTierColor(int tier);

class Ui
{
public:
    Ui();
    ~Ui();
    Ui(const Ui&) = delete;
    Ui& operator=(const Ui&) = delete;

    bool Init(render::Renderer& renderer, const std::filesystem::path& dataDir, const sim::Defs& defs,
              std::string* error);
    void Shutdown();
    // The rules the loadout screen shows: a room can change weapon values. They
    // must outlive the Ui or the next SetDefs(). An open loadout edit is dropped.
    void SetDefs(const sim::Defs& defs);

    // Passes an event to the UI. Returns true when the UI used it (the game
    // should then ignore it).
    bool HandleEvent(SDL_Event& event);
    // Advances animations and the message feed; call once per frame.
    void Update(float dt, const HudState& hud);

    void PushMessage(std::string text, MessageKind kind = MessageKind::INFO);
    // The chat feed (lower left): who said it (coloured), then the text.
    // Lines fade after a while; all recent ones show while the chat line is open.
    void PushChat(std::string who, std::string whoColor, std::string text, std::string textColor);
    // The chat line: Enter sends (TakeChatLine() returns it), Esc cancels.
    void OpenChat(std::string prefill = {});
    void CloseChat();
    [[nodiscard]] bool ChatOpen() const;
    std::optional<std::string> TakeChatLine();

    // Loadout screen.
    void OpenLoadout(const sim::Loadout& current, std::string applyNote);
    void CloseLoadout();
    [[nodiscard]] bool LoadoutOpen() const;
    // A build the player confirmed with "Deploy", once.
    std::optional<sim::Loadout> TakeLoadoutChoice();

    // Main menu (full screen, before playing).
    void ShowMainMenu(const MainMenuState& state);
    void SetMainMenuStatus(std::string status, bool bad, bool busy);
    void SetAccount(const AccountState& account);
    void HideMainMenu();
    [[nodiscard]] bool MainMenuOpen() const;
    // In-game menu (Esc).
    void ShowGameMenu(std::string where, bool online, bool inLobby);
    void HideGameMenu();
    [[nodiscard]] bool GameMenuOpen() const;
    // Room browser and its create-room form. SetRooms refreshes the list
    // (the form, if open, keeps what was typed).
    void ShowRooms();
    void HideRooms();
    [[nodiscard]] bool RoomsOpen() const;
    void SetRooms(const RoomBrowserState& state);
    void SetRoomProblem(std::string problem);

    // Friends: the lists, presence and friends chat. SetFriends refreshes it
    // (what's typed is kept).
    void ShowFriends();
    void HideFriends();
    [[nodiscard]] bool FriendsOpen() const;
    void SetFriends(const FriendsState& state);
    // The in-game menu offers Friends (signed in).
    void SetFriendsAvailable(bool available);

    // Stats: the season leaderboard and your own season.
    void ShowStats();
    void HideStats();
    [[nodiscard]] bool StatsOpen() const;
    void SetStats(const StatsState& state);
    // The menus offer Stats (an account service is set).
    void SetStatsAvailable(bool available);
    // Settings: controls, video and sound, from either menu. SetSettings refreshes them.
    void ShowSettings();
    void HideSettings();
    [[nodiscard]] bool SettingsOpen() const;
    void SetSettings(const SettingsState& state);
    // What the settings' Graphics button shows ("High", ...).
    void SetGraphicsQuality(std::string label);
    // The settings' effect switches, as on or off.
    void SetEffectSwitches(bool bloom, bool fxaa, bool ssao, bool lights, bool decals);
    // The settings' volumes, in percent.
    void SetVolumes(int master, int effects, int engines, int ui);

    // Any screen that takes the mouse and keys (everything but the HUD).
    [[nodiscard]] bool OverlayOpen() const;
    std::vector<UiAction> TakeActions();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace tg::ui
