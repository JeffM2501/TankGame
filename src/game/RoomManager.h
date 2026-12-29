#pragma once

// A server's rooms: the lobby and the rooms its config names, all on one
// connection host. Transport-agnostic like ServerRoom: the owner feeds in
// connection events and packets, calls Tick() at the simulation rate and
// sends what TakeOutgoing() returns. Each connection belongs to one room; its
// Hello says which (an empty room name means the landing room). Later it can
// move: JoinRoom / LeaveRoom (to the lobby) are answered with a RoomResult,
// then the new room's Welcome, as if the client had connected there; its name
// and build go with it. RoomListRequest gets the room list (and, subscribed,
// a new one whenever it changes, checked once a second). CreateRoom opens a
// player room within the config's playerRooms rules and moves its creator
// there; a player room closes once nobody has been in it for closeAfter
// seconds (bots don't count).
//
// Threads: the owner calls everything from one thread (the network thread).
// Tick() hands the rooms' ticks to a worker pool and returns once all are
// done; rooms share nothing they change (the Defs and compiled scripts are
// read-only; a room with its own weapon values has its own copy of the Defs), so each plays exactly as it would alone. A player room is
// built on a thread of its own, and opens (or is refused) at a later tick.
//
// Clients are not trusted: each has a budget of messages and bytes, and of
// each request that costs the server something (see the Client struct); what
// is over it is ignored or refused, and a client that keeps flooding is
// dropped. One told to go (a Reject) is out of its room at once, and nothing
// more is heard from it.
//
// Server config (server --config FILE; JSON, comments allowed):
//
// {
//   "contentRate": 256,                       // map downloads, KB/s per client
//   "lobby": { "map": "proving_ground", "bots": 0, "minPlayers": 2 },
//   "landing": "Lobby",                       // where newcomers go (default: the lobby)
//   "rooms": [
//     { "name": "Twin Bases CTF", "map": "twin_bases", "mode": "ctf",   // ffa, tdm, ctf
//       "teams": 2, "friendlyFire": false,
//       "scoreLimit": 3, "timeLimit": 15,     // minutes; leave out for the mode's defaults, 0 = none
//       "bots": 6, "botSkill": "normal",      // training (for testing), easy, normal, hard
//       "botLoadout": "",                     // a preset or chassis id; empty = a mix
//       "minPlayers": 8,                      // while anyone is playing, bots fill the room up to this many
//                                             // (players and "bots" count), and make way as players join; default 0
//       "scripts": ["examples/sudden_death"], // override scripts (see sim/RoomScripts.h)
//       "weapons": { "cannon": { "damage": 60 } } } // this room's weapon values (see sim/WeaponOverrides.h)
//   ],
//   "playerRooms": {                          // or false: players can't open rooms
//     "maps": ["twin_bases", "gatehouse"],    // default: every map in data/maps/
//     "modes": ["ffa", "tdm", "ctf"],         // default: all three
//     "scripts": ["examples/kill_points"],    // override scripts players may add (default: none)
//     "maxBots": 8, "maxScoreLimit": 200, "maxTimeLimit": 30,   // minutes
//     "maxRooms": 8,                          // player rooms open at once
//     "perPlayer": 1,                         // rooms one player may have open
//     "closeAfter": 60                        // seconds empty before a player room closes
//   }
// }

#include "game/Chat.h"
#include "game/DmContacts.h"
#include "game/Moderation.h"
#include "game/ServerRoom.h"
#include "net/Ticket.h"
#include "sim/Defs.h"
#include "sim/MapBinary.h"
#include "sim/WeaponOverrides.h"

#include "core/WorkerPool.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace tg::game
{

inline constexpr const char* LOBBY_NAME = "Lobby";

// What a room is made of.
struct RoomSpec
{
    std::string name;
    std::string map = "proving_ground"; // a name under data/maps/ or a file
    std::optional<sim::GameMode> mode;  // unset: tdm (ffa with teams 1)
    int teams = 0;                      // 0: the mode's usual (1 for ffa and the lobby, else 2)
    bool friendlyFire = false;
    std::optional<int> scoreLimit;  // unset: the mode's default; 0 = none
    std::optional<float> timeLimit; // seconds; unset: the mode's default; 0 = none
    int bots = 0;
    int minPlayers = 0;     // bots fill up to this many while anyone is playing (see RoomConfig)
    std::string botLoadout; // preset or chassis id; empty = cycle through all
    BotSkill botSkill = BotSkill::NORMAL;
    std::vector<std::string> scripts;              // override scripts
    std::vector<sim::WeaponOverride> weapons = {}; // values it changes from the defs
};

// What players may open rooms with.
struct PlayerRoomRules
{
    bool enabled = true;
    std::vector<std::string> maps; // names under data/maps/; empty: all of them
    std::vector<sim::GameMode> modes = {sim::GameMode::FREE_FOR_ALL, sim::GameMode::TEAM_DEATHMATCH,
                                        sim::GameMode::CAPTURE_THE_FLAG};
    std::vector<std::string> scripts; // override scripts players may add
    int maxBots = 8;
    int maxScoreLimit = 200;
    float maxTimeLimit = 30.0f * 60.0f; // seconds
    std::size_t maxRooms = 8;
    std::size_t perPlayer = 1;
    float closeAfter = 60.0f; // seconds
};

struct ServerConfig
{
    RoomSpec lobby; // name and mode are set for you
    std::vector<RoomSpec> rooms;
    std::string landing; // empty: the lobby
    std::uint32_t contentBytesPerSecond = 256 * 1024;
    PlayerRoomRules playerRooms;
};

// 1 to 32 bytes of valid UTF-8 as CleanText() leaves it: no control, invisible
// or direction-changing characters, no spaces at either end or doubled.
[[nodiscard]] bool IsValidRoomName(std::string_view name);

// Reads a server config file; nullopt (and *error) if it doesn't parse or
// names something unknown (a mode, a bot skill). Maps and scripts are
// checked when the rooms are built.
[[nodiscard]] std::optional<ServerConfig> LoadServerConfig(const std::filesystem::path& file, std::string* error);

// A room and what it needs to live: its compiled map and content.
class HostedRoom
{
public:
    // Loads the map, its content and scripts, adds the bots. Nullptr (and
    // *error) if the map or a script won't load or the map can't host the mode.
    static std::unique_ptr<HostedRoom> Build(const sim::Defs& defs, const std::filesystem::path& dataDir,
                                             const RoomSpec& spec, std::uint32_t contentBytesPerSecond,
                                             std::string* error);

    [[nodiscard]] const std::string& Name() const
    {
        return m_name;
    }
    [[nodiscard]] std::uint32_t Id() const
    {
        return m_id;
    }
    // From the server config (false: a player opened it; it closes when empty).
    [[nodiscard]] bool Permanent() const
    {
        return m_owner == 0;
    }
    [[nodiscard]] std::uint32_t Owner() const
    {
        return m_owner;
    } // the client who opened it, or 0
    [[nodiscard]] ServerRoom& GetRoom()
    {
        return *m_room;
    }
    [[nodiscard]] const ServerRoom& GetRoom() const
    {
        return *m_room;
    }
    [[nodiscard]] const RoomConfig& GetConfig() const
    {
        return m_room->GetConfig();
    }
    [[nodiscard]] const sim::Map& GetMap() const
    {
        return m_compiled.map;
    }
    // One line per fact about the room, for the server log.
    [[nodiscard]] const std::vector<std::string>& Description() const
    {
        return m_description;
    }
    // How long its last tick took, in seconds (on whichever worker ran it).
    [[nodiscard]] double LastTickSeconds() const
    {
        return m_lastTickSeconds;
    }

private:
    HostedRoom() = default;
    friend class RoomManager;

    std::uint32_t m_id = 0;           // set by the RoomManager
    std::uint32_t m_owner = 0;        // player rooms: who opened it
    std::int64_t m_ownerAccount = 0;  // ...the account, 0 on no-auth servers
    std::uint32_t m_ownerAddress = 0; // ...and from which IP address (0: unknown)
    std::uint64_t m_emptyTicks = 0;
    double m_lastTickSeconds = 0.0;
    std::string m_name;
    RoomSpec m_spec;                 // what it was built from (to build it again)
    std::filesystem::path m_mapFile; // the map file it loaded
    // What a reload watches: the map file, its script (there or not) and the
    // room's scripts, with the function files they import; their times when
    // loaded, and newer ones seen (it reloads once they hold still).
    std::vector<std::filesystem::path> m_watched;
    std::vector<std::filesystem::file_time_type> m_stamp, m_seenStamp;
    sim::CompiledMap m_compiled;
    std::unique_ptr<sim::Defs> m_defs; // the room's own, if it changes weapons; m_room points into it
    std::unique_ptr<ServerRoom> m_room;
    std::vector<std::string> m_description;
};

class RoomManager
{
public:
    // workers: threads that tick rooms beside the caller (0: the caller ticks them all, in turn).
    RoomManager(const sim::Defs& defs, std::filesystem::path dataDir, std::size_t workers = 0);
    ~RoomManager();

    // Builds the lobby and the config's rooms; false (and *error) if any fails.
    bool Configure(const ServerConfig& config, std::string* error);
    // Adds a room (the first one added is the lobby). False (and *error) if it
    // won't build or its name is invalid or taken.
    bool AddRoom(const RoomSpec& spec, std::string* error);
    // Where clients whose Hello names no room go (by name; must exist).
    bool SetLanding(const std::string& name);
    // Builds a room again from its map file (and the same rules), and moves
    // its players into the new one, loadouts kept: a map being edited is
    // played as it is saved. False (and *error) if it won't build: the old
    // room carries on.
    bool ReloadRoom(std::size_t index, std::string* error);
    // Reload a server-config room whenever its JSON map file, the map's
    // script or one of its scripts is saved (the editor's play-test). Checked
    // twice a second, once the files hold still.
    void SetWatchMaps(bool watch)
    {
        m_watchMaps = watch;
    }

    // connectionKey: the client's exchange key (the transport's Connected
    // event carries it); join tickets must name it.
    // address: the client's IP address (any number that identifies it; 0: unknown).
    void OnConnect(std::uint32_t clientId, const net::PublicKey& connectionKey = {}, std::uint32_t address = 0);
    // How the client's connection is doing: bounds lag compensation and paces downloads.
    void SetLink(std::uint32_t clientId, const LinkState& link);
    void OnDisconnect(std::uint32_t clientId);

    // Join tickets (Phase 9): with a checker, every Hello needs a good ticket,
    // and the player's account and name come from it; without one (no-auth),
    // anyone joins under the name they ask for. The checker is the caller's
    // (it refreshes the signing keys); `now` gives unix seconds.
    void RequireTickets(net::TicketChecker* checker, std::function<std::int64_t()> now = {});
    [[nodiscard]] bool ChecksTickets() const
    {
        return m_tickets != nullptr;
    }
    // True once since a ticket named a signing key the checker didn't know:
    // time to fetch the keys again.
    [[nodiscard]] bool TakeKeysWanted()
    {
        return std::exchange(m_keysWanted, false);
    }
    // The account a client signed in as (0: none, on a no-auth server).
    [[nodiscard]] std::int64_t AccountOf(std::uint32_t clientId) const;

    // The seasonal DM list (servers with accounts): the season from the
    // central service, the list itself (to save and restore), and whether it
    // changed since the last call.
    void SetSeason(const std::string& season);
    [[nodiscard]] const DmContacts& GetDmContacts() const
    {
        return m_contacts;
    }
    void SetDmContacts(DmContacts contacts)
    {
        m_contacts = std::move(contacts);
    }
    [[nodiscard]] bool TakeDmContactsChanged()
    {
        return std::exchange(m_contactsChanged, false);
    }

    // Results and ranks (Phase 9 milestone 6): the signed-in players (for
    // the heartbeat, which answers with their tiers), their rank tiers (shown
    // beside their names; replaces the last set), and finished matches.
    [[nodiscard]] std::vector<std::int64_t> Accounts() const;
    void SetRankTiers(std::map<std::int64_t, std::uint8_t> tiers);
    [[nodiscard]] std::vector<MatchResult> TakeResults();

    // Moderation (Phase 9 milestone 7): the mutes and bans the account
    // service names for players here (from heartbeat replies; each set
    // replaces the last). Banned players are dropped, with the reason;
    // muted ones can't chat. Reports from players (/report) wait in
    // TakeReports() for the account service.
    void SetSanctions(SanctionMap sanctions);
    [[nodiscard]] std::vector<PlayerReport> TakeReports()
    {
        return std::exchange(m_reports, {});
    }
    void OnPacket(std::uint32_t clientId, std::span<const std::uint8_t> bytes);

    // Advances every room one tick, in parallel; first opens player rooms
    // whose build has finished.
    void Tick();
    // Waits for player rooms still being built and opens them (tests, shutdown).
    void FinishBuilds();
    [[nodiscard]] std::size_t WorkerCount() const
    {
        return m_pool.ThreadCount();
    }
    std::vector<OutgoingPacket> TakeOutgoing();

    [[nodiscard]] std::size_t RoomCount() const
    {
        return m_rooms.size();
    }
    [[nodiscard]] HostedRoom& GetRoom(std::size_t index)
    {
        return *m_rooms[index];
    }
    [[nodiscard]] const HostedRoom& GetRoom(std::size_t index) const
    {
        return *m_rooms[index];
    }
    [[nodiscard]] HostedRoom* FindRoom(std::string_view name);
    [[nodiscard]] HostedRoom* FindRoom(std::uint32_t id);
    [[nodiscard]] const PlayerRoomRules& PlayerRules() const
    {
        return m_playerRules;
    }
    // The rooms as clients see them, from this client's point of view.
    [[nodiscard]] net::RoomList GetRoomList(std::uint32_t clientId) const;
    // The room a client is in, or nullptr (not yet said Hello, or gone).
    [[nodiscard]] const HostedRoom* RoomOf(std::uint32_t clientId) const;
    [[nodiscard]] std::size_t PlayerCount() const;
    [[nodiscard]] std::uint64_t TickCount() const
    {
        return m_ticks;
    }

    // Chat: the word filter (data/chat/filter.json, read by Configure()) and
    // the operator's console commands (help, players, say, kick, mute,
    // unmute). Returns what to print.
    [[nodiscard]] ChatFilter& GetChatFilter()
    {
        return m_filter;
    }
    std::vector<std::string> RunCommand(std::string_view line);
    // The name a client plays under (cleaned and made unique), or empty.
    [[nodiscard]] std::string NameOf(std::uint32_t clientId) const;

private:
    static constexpr std::size_t NO_ROOM = static_cast<std::size_t>(-1);
    struct Client
    {
        std::size_t room = NO_ROOM; // index into m_rooms; NO_ROOM until its Hello
        net::Hello hello;           // as it first said it (the build is refreshed on each move)
        net::PublicKey connectionKey{};
        std::int64_t accountId = 0; // from its join ticket
        std::array<std::uint8_t, 16> ticketId{};
        bool subscribed = false; // to room list changes
        std::optional<net::RoomList> lastList;
        RateLimiter chat;               // messages per second, kept across rooms
        std::uint64_t mutedUntil = 0;   // tick; UINT64_MAX until unmuted
        std::set<std::int64_t> blocked; // accounts this player blocks (BlockList)
        std::deque<SeenLine> seen;      // chat lines it was sent lately, from signed-in players
        std::uint64_t nextReport = 0;   // tick its next report may come
        std::uint32_t address = 0;
        bool announced = false;      // its room was told it joined
        bool leaving = false;        // told to go: ignored until its connection ends
        std::uint64_t lastHeard = 0; // tick of its last message (connecting counts)
        // What it may send. A player sends 60 inputs a second, about 100 bytes each.
        Budget messages{600.0, 4.0};          // 10 s of inputs at once, then 240/s
        Budget bytes{128.0 * 1024.0, 1024.0}; // then 60 KB/s
        int overBudget = 0;                   // messages ignored lately; too many and it is dropped
        RateLimiter lists{10, 15};            // room lists: 4/s
        RateLimiter moves{20, 30};            // join, leave and create requests: 2/s
        RateLimiter builds{4, 600};           // rooms built for it: one every 10 s
        RateLimiter loadouts{20, 15};         // build changes: 4/s
        RateLimiter downloads{20, 30};        // content requests: 2/s
        RateLimiter blockLists{5, 60};        // 1/s; the latest over that waits here
        std::vector<std::uint8_t> nextBlockList;
    };

    // Sends the client a Reject, takes it out of its room and ignores it from
    // here on; the connection closes once the Reject is sent.
    void DropClient(std::uint32_t clientId, Client& client, const std::string& reason);
    void LeaveRoomForGood(std::uint32_t clientId, Client& client);
    // Whether to handle this message at all (drops the client if it floods).
    bool WithinBudget(std::uint32_t clientId, Client& client, std::size_t bytes);
    void CheckClients(); // once a second: silent connections, waiting block lists

    void HandleRoomPacket(std::uint32_t clientId, Client& client, std::span<const std::uint8_t> bytes);
    void CreateRoom(std::uint32_t clientId, Client& client, const net::CreateRoom& request);
    // Why players may not open this room, or empty.
    [[nodiscard]] std::string CheckPlayerRoom(std::uint32_t clientId, const Client& client, const RoomSpec& spec) const;
    void CloseEmptyRooms();
    void OpenBuiltRooms(bool wait);
    void MoveClient(std::uint32_t clientId, Client& client, std::size_t to);
    // Tells the client's room who it is signed in as, and its rank tier.
    void SendIdentity(std::uint32_t clientId, const Client& client);
    void Refuse(std::uint32_t clientId, std::uint32_t roomId, const std::string& reason);
    void SendList(std::uint32_t clientId, Client& client, bool onlyIfChanged);
    void HandleChat(std::uint32_t clientId, Client& client, std::span<const std::uint8_t> bytes);
    // `said`: the text before the filter, kept a while in case the receiver
    // reports the sender (empty: a system line, not kept).
    void SendChat(std::uint32_t clientId, const net::ChatMessage& message, std::string_view said = {});
    void HandleReport(std::uint32_t clientId, Client& client, std::span<const std::uint8_t> bytes);
    [[nodiscard]] std::int64_t UnixNow() const;
    // The account's ban or mute, if one is in force.
    [[nodiscard]] const Sanction* FindSanction(std::int64_t account, bool ban) const;
    void TellClient(std::uint32_t clientId, const std::string& text); // a system line to one client
    void Announce(std::size_t room, const std::string& text, std::uint32_t except = 0);
    // A unique, clean, filtered name for a newcomer.
    [[nodiscard]] std::string ChooseName(std::uint32_t clientId, const std::string& asked) const;
    // A client by "#id" or by name (any case); 0 if none.
    [[nodiscard]] std::uint32_t FindClient(std::string_view nameOrId) const;
    [[nodiscard]] std::size_t IndexOf(std::uint32_t roomId) const;

    const sim::Defs& m_defs;
    std::filesystem::path m_dataDir;
    std::uint32_t m_contentBytesPerSecond = 256 * 1024;
    std::vector<std::unique_ptr<HostedRoom>> m_rooms;
    std::size_t m_landing = 0;
    std::map<std::uint32_t, Client> m_clients;
    PlayerRoomRules m_playerRules;
    std::uint32_t m_nextRoomId = 1;
    std::vector<OutgoingPacket> m_outgoing; // the manager's own (rejections, chat)
    ChatFilter m_filter;
    DmContacts m_contacts;
    bool m_contactsChanged = false;
    std::map<std::int64_t, std::uint8_t> m_tiers; // by account
    SanctionMap m_sanctions;                      // by account
    std::vector<PlayerReport> m_reports;
    std::uint64_t m_ticks = 0;
    WorkerPool m_pool;

    // Player rooms being built: they count against the caps and hold their names.
    struct PendingRoom
    {
        std::uint32_t owner = 0;
        std::int64_t account = 0;
        std::uint32_t address = 0;
        std::string name;
        std::future<std::pair<std::unique_ptr<HostedRoom>, std::string>> result; // the room, or why not
    };
    std::vector<PendingRoom> m_pending;

    net::TicketChecker* m_tickets = nullptr;
    std::function<std::int64_t()> m_now;
    bool m_keysWanted = false;
    bool m_watchMaps = false;

    void ReloadChangedMaps();
};

} // namespace tg::game
