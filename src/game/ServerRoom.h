#pragma once

// One game room on the server: an authoritative World plus the clients and
// bots playing in it. Transport-agnostic: the owner feeds in connection events
// and packets, calls Tick() at the simulation rate and sends what
// TakeOutgoing() returns. Phase 8 hosts several rooms per process.

#include "core/Hash.h"
#include "game/Content.h"
#include "game/Snapshot.h"
#include "net/Messages.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/RoomScripts.h"
#include "sim/Visibility.h"
#include "sim/WeaponOverrides.h"
#include "sim/World.h"

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tg::game
{

struct OutgoingPacket
{
    std::uint32_t clientId = 0;
    std::vector<std::uint8_t> bytes;
    bool reliable = false;
    bool disconnectAfter = false; // close the connection once this is sent
};

// How a client's connection is doing (from the transport).
struct LinkState
{
    std::uint32_t pingMs = 0;    // round trip
    std::uint32_t jitterMs = 0;  // how much that varies
    std::size_t queuedBytes = 0; // reliable data sent but not yet acknowledged
};

// How far back a client's shots may be lag compensated: what it sees is a
// round trip plus its interpolation delay old, and no older than that.
[[nodiscard]] std::uint32_t AllowedRewind(const LinkState& link);

// A finished match, for the account service (Phase 9 milestone 6): the
// signed-in players who were in it (bots and players without accounts
// aren't), with their stats over the whole match and how long they played.
struct MatchResult
{
    struct Player
    {
        std::int64_t accountId = 0;
        std::array<std::uint8_t, 16> ticketId{};
        std::string name;
        int team = 0;
        int score = 0, kills = 0, deaths = 0, captures = 0;
        double seconds = 0.0;
    };
    std::string room, map;
    std::string mode; // "ffa", "tdm" or "ctf"
    int teams = 1;
    double duration = 0.0; // seconds played
    std::vector<int> teamScores;
    std::vector<Player> players;
};

// The result as the account service takes it (POST /servers/results, see
// services/central/TankGame.Central/Results.cs): `reportId` makes a resend
// one result; `endedUnix` is when the match ended.
[[nodiscard]] std::string MatchReportJson(const MatchResult& result, const std::array<std::uint8_t, 16>& reportId,
                                          std::int64_t endedUnix);

// How well server bots fight: reaction time, turret speed, aim error, bursts.
// Training is for testing: below easy, it is slow to aim, misses and rests often.
// It comes last so the network values of the others (net::RoomRequest) stay put.
enum class BotSkill
{
    EASY,
    NORMAL,
    HARD,
    TRAINING
};
std::optional<BotSkill> ParseBotSkill(std::string_view text);
const char* BotSkillName(BotSkill skill);

struct RoomConfig
{
    std::string mapName;
    ContentHash contentHash;
    int teams = 2; // 1 = free-for-all
    bool friendlyFire = false;
    sim::GameMode mode = sim::GameMode::TEAM_DEATHMATCH;
    int scoreLimit = 0;     // 0 = none
    float timeLimit = 0.0f; // seconds, 0 = none
    BotSkill botSkill = BotSkill::NORMAL;
    // What clients may download: the map and its models. Without it the
    // Welcome's manifest is empty and clients must have the map already.
    std::shared_ptr<const ContentPackage> content = nullptr;
    std::uint32_t contentBytesPerSecond = 256 * 1024; // per client, so downloads can't starve snapshots
    float loadTimeout = 120.0f;                       // seconds from Welcome to Ready before a client is dropped
    // The room's rules as scripts, in layers (see sim/RoomScripts.h). Empty: the built-in rules only.
    std::vector<std::shared_ptr<const script::Program>> scripts = {};
    std::string name = {}; // the room's name on its server (log lines start with it)
    // Weapon values this room changes, told to its clients. The Defs the room
    // is given must have them applied already.
    std::vector<sim::WeaponOverride> weapons = {};
    // While anyone is playing, bots fill the room up to this many tanks (0: never).
    // They come on top of the room's own bots, make way as players join, and
    // leave with the last player.
    int minPlayers = 0;
    std::vector<std::string> fillBuilds = {}; // what they drive (as AddBot takes), in turn
};

// Why a map can't host this mode (capture the flag needs a flag base for
// every team), or an empty string.
std::string CheckMapForMode(const sim::Map& map, sim::GameMode mode, int teams);

class ServerRoom
{
public:
    ServerRoom(const sim::Defs& defs, const sim::Map& map, RoomConfig config);

    // A client connects, says Hello, gets the Welcome and its manifest,
    // downloads what it lacks, sends Ready, and only then gets a tank (Joined).
    void OnConnect(std::uint32_t clientId);
    void OnDisconnect(std::uint32_t clientId);
    void OnPacket(std::uint32_t clientId, std::span<const std::uint8_t> bytes);
    // Until it is told, a client's shots may go back the full MAX_REWIND_TICKS.
    void SetLink(std::uint32_t clientId, const LinkState& link);

    // Adds a server-controlled tank using a role preset id or a chassis id (its
    // starter build). Returns its tank id, 0 if neither exists.
    std::uint32_t AddBot(const std::string& presetOrChassis);

    // Advances one simulation tick and queues snapshots when due.
    void Tick();

    std::vector<OutgoingPacket> TakeOutgoing();

    [[nodiscard]] const sim::World& GetWorld() const
    {
        return m_world;
    }
    // The room's scripts, for a debugger (game/ScriptDebug.h); null without scripts.
    [[nodiscard]] script::Runtime* ScriptRuntime()
    {
        return m_world.ScriptRuntime();
    }
    [[nodiscard]] const RoomConfig& GetConfig() const
    {
        return m_config;
    }
    // Who sees whom and radar contacts, refreshed at the snapshot rate.
    [[nodiscard]] const sim::Visibility& GetVisibility() const
    {
        return m_visibility;
    }
    [[nodiscard]] std::size_t PlayerCount() const;
    [[nodiscard]] std::size_t BotCount() const
    {
        return m_bots.size();
    }
    // Whether another player fits (players and bots share MAX_PLAYERS_PER_ROOM;
    // bots that only fill the room up make way).
    [[nodiscard]] bool HasRoom() const;
    [[nodiscard]] std::uint32_t TankOf(std::uint32_t clientId) const;
    // A client's build: the one its next spawn uses (for taking it to another room).
    [[nodiscard]] std::optional<sim::Loadout> LoadoutOf(std::uint32_t clientId) const;
    // The players in the room (loading or playing), for chat: their names and teams (-1: no tank yet).
    struct Member
    {
        std::uint32_t clientId = 0;
        std::string name;
        int team = -1;
    };
    [[nodiscard]] std::vector<Member> Members() const;

    // Who a client is signed in as (from its join ticket): its matches are
    // reported. Set once its Hello is in; 0 for none.
    void SetAccount(std::uint32_t clientId, std::int64_t accountId, const std::array<std::uint8_t, 16>& ticketId);
    // Its season rank tier (0 = none), shown beside its name.
    void SetRankTier(std::uint32_t clientId, std::uint8_t tier);
    // Matches finished since the last call that had two or more signed-in
    // players (the account service decides whether they count).
    [[nodiscard]] std::vector<MatchResult> TakeResults()
    {
        return std::exchange(m_results, {});
    }

private:
    struct Client
    {
        std::uint32_t id = 0;
        bool welcomed = false; // loading content; no tank yet
        bool joined = false;   // has a tank
        bool rejected = false; // told to go: nothing more is heard from it
        std::optional<LinkState> link;
        std::uint64_t welcomedTick = 0;
        sim::Loadout loadout; // from the Hello, used on Ready
        std::string name;
        std::int64_t accountId = 0; // signed in (join ticket), or 0
        std::array<std::uint8_t, 16> ticketId{};
        std::uint8_t rankTier = 0;
        // Downloads: manifest entries queued, the offset into the front one, and the send budget.
        std::deque<std::uint16_t> downloads;
        std::uint64_t downloadOffset = 0;
        double downloadBudget = 0.0;
        std::uint64_t bytesServed = 0;
        std::uint32_t tankId = 0;
        std::deque<std::pair<std::uint32_t, net::InputFrame>> pending; // (seq, frame), ascending
        std::uint32_t lastQueuedSeq = 0;
        std::uint32_t lastAppliedSeq = 0;
        sim::TankInput lastInput;
        std::uint32_t ackSnapshotTick = 0;
        std::uint32_t viewTick = 0;
        // Snapshots sent to this client (each filtered for it), oldest first:
        // the baselines its deltas are encoded against.
        std::deque<WorldSnapshot> history;
    };
    struct Bot
    {
        std::uint32_t tankId = 0;
        int number = 0;        // in its name
        bool fill = false;     // here only to make up minPlayers
        bool defender = false; // capture the flag: guards the base instead of raiding
        float wanderTurn = 0.0f;
        float wanderTimer = 0.0f;
        float activeTimer = 0.0f; // > 0 while the bot holds its active accessory
        // Getting around walls.
        int side = 1;            // preferred way round an obstacle
        float stuckCheck = 1.0f; // seconds to the next progress check
        glm::vec3 lastPosition{0.0f};
        float reverseTimer = 0.0f; // > 0 while backing away from a wall
        // Fighting like a person: a target must be seen, then reacted to; the
        // turret turns at a limited rate and the aim wanders; fire comes in bursts.
        std::uint32_t targetId = 0;
        float reaction = 0.0f; // seconds before firing at a newly seen target
        bool aimInitialized = false;
        float aimYaw = 0.0f, aimPitch = 0.0f;
        float errorYaw = 0.0f, errorPitch = 0.0f;
        float errorTimer = 0.0f;
        float burstTimer = 0.0f; // > 0: firing; below 0: pausing
    };

    void HandleHello(Client& client, std::span<const std::uint8_t> bytes);
    void HandleInput(Client& client, std::span<const std::uint8_t> bytes);
    void HandleLoadoutRequest(Client& client, std::span<const std::uint8_t> bytes);
    void HandleContentRequest(Client& client, std::span<const std::uint8_t> bytes);
    void HandleReady(Client& client, std::span<const std::uint8_t> bytes);
    void SendContent();
    void Reject(Client& client, const std::string& reason);
    sim::TankInput NextInput(Client& client);
    sim::TankInput BotInput(Bot& bot);
    [[nodiscard]] std::optional<glm::vec3> BotObjective(const Bot& bot, const sim::Tank& self) const;
    void SendSnapshots();
    void SendRadar();
    int PickTeam() const;
    void LogMatchEvents(const std::vector<sim::SimEvent>& events);
    void SendHudMessages();
    // Results: each signed-in player's time and stats in the current match.
    struct MatchEntry
    {
        std::array<std::uint8_t, 16> ticketId{};
        std::string name;
        int team = 0;
        double seconds = 0.0;
        int score = 0, kills = 0, deaths = 0, captures = 0; // from earlier tanks this match (left and came back)
        std::uint32_t tankId = 0;                           // its tank now, 0 if it left
    };
    // Its tank leaves the world: a death if it was fleeing a fight, and it
    // can't come straight back to skip its respawn time.
    void RemoveClientTank(const Client& client);
    // Handles what a change to the world between ticks did to the match: its events from `first` on.
    void HandleEventsSince(std::size_t first);
    [[nodiscard]] std::size_t FillBotCount() const;
    [[nodiscard]] std::size_t FillBotsWanted() const;
    void AddFillBots();
    void TrimFillBots();
    void TrackMatch(bool wasPlaying, float dt);
    void BankStats(MatchEntry& entry);
    void FinishMatch();
    [[nodiscard]] std::string TankName(std::uint32_t tankId) const;
    void Send(std::uint32_t clientId, std::vector<std::uint8_t> bytes, bool reliable, bool disconnect = false);

    const sim::Defs& m_defs;
    RoomConfig m_config;
    std::string m_tag; // "[name] " for log lines, or empty
    sim::World m_world;
    sim::Visibility m_visibility;
    std::map<std::uint32_t, Client> m_clients;
    std::vector<Bot> m_bots;
    std::vector<sim::SimEvent> m_pendingEvents; // since the last snapshot
    std::vector<OutgoingPacket> m_outgoing;
    std::map<std::int64_t, MatchEntry> m_matchPlayers; // by account
    std::vector<MatchResult> m_results;
    std::map<std::int64_t, std::uint64_t>
        m_respawnAt; // who left while destroyed (see RespawnKey) -> tick they may spawn
    std::uint32_t m_rng = 12345;
    std::uint64_t m_heldTicks = 0; // ticks a debugger has held the scripts paused
    std::size_t m_nextFillBuild = 0;
};

} // namespace tg::game
