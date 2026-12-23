#pragma once

// One game room on the server: an authoritative World plus the clients and
// bots playing in it. Transport-agnostic: the owner feeds in connection events
// and packets, calls tick() at the simulation rate and sends what
// takeOutgoing() returns. Phase 8 hosts several rooms per process.

#include "core/Hash.h"
#include "game/Content.h"
#include "game/Snapshot.h"
#include "net/Messages.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/RoomScripts.h"
#include "sim/Visibility.h"
#include "sim/World.h"

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tg::game {

struct OutgoingPacket {
    std::uint32_t clientId = 0;
    std::vector<std::uint8_t> bytes;
    bool reliable = false;
    bool disconnectAfter = false; // close the connection once this is sent
};

// How well server bots fight: reaction time, turret speed, aim error, bursts.
enum class BotSkill { Easy, Normal, Hard };
std::optional<BotSkill> parseBotSkill(std::string_view text);
const char* botSkillName(BotSkill skill);

struct RoomConfig {
    std::string mapName;
    ContentHash contentHash;
    int teams = 2; // 1 = free-for-all
    bool friendlyFire = false;
    sim::GameMode mode = sim::GameMode::TeamDeathmatch;
    int scoreLimit = 0;     // 0 = none
    float timeLimit = 0.0f; // seconds, 0 = none
    BotSkill botSkill = BotSkill::Normal;
    // What clients may download: the map and its models. Without it the
    // Welcome's manifest is empty and clients must have the map already.
    std::shared_ptr<const ContentPackage> content = nullptr;
    std::uint32_t contentBytesPerSecond = 256 * 1024; // per client, so downloads can't starve snapshots
    float loadTimeout = 120.0f;                       // seconds from Welcome to Ready before a client is dropped
    // The room's rules as scripts, in layers (see sim/RoomScripts.h). Empty: the built-in rules only.
    std::vector<std::shared_ptr<const script::Program>> scripts = {};
    std::string name = {}; // the room's name on its server (log lines start with it)
};

// Why a map can't host this mode (capture the flag needs a flag base for
// every team), or an empty string.
std::string checkMapForMode(const sim::Map& map, sim::GameMode mode, int teams);

class ServerRoom {
public:
    ServerRoom(const sim::Defs& defs, const sim::Map& map, RoomConfig config);

    // A client connects, says Hello, gets the Welcome and its manifest,
    // downloads what it lacks, sends Ready, and only then gets a tank (Joined).
    void onConnect(std::uint32_t clientId);
    void onDisconnect(std::uint32_t clientId);
    void onPacket(std::uint32_t clientId, std::span<const std::uint8_t> bytes);

    // Adds a server-controlled tank using a role preset id or a chassis id (its
    // starter build). Returns its tank id, 0 if neither exists.
    std::uint32_t addBot(const std::string& presetOrChassis);

    // Advances one simulation tick and queues snapshots when due.
    void tick();

    std::vector<OutgoingPacket> takeOutgoing();

    [[nodiscard]] const sim::World& world() const { return m_world; }
    [[nodiscard]] const RoomConfig& config() const { return m_config; }
    // Who sees whom and radar contacts, refreshed at the snapshot rate.
    [[nodiscard]] const sim::Visibility& visibility() const { return m_visibility; }
    [[nodiscard]] std::size_t playerCount() const;
    [[nodiscard]] std::size_t botCount() const { return m_bots.size(); }
    // Whether another player fits (players and bots share kMaxPlayersPerRoom).
    [[nodiscard]] bool hasRoom() const;
    [[nodiscard]] std::uint32_t tankOf(std::uint32_t clientId) const;
    // A client's build: the one its next spawn uses (for taking it to another room).
    [[nodiscard]] std::optional<sim::Loadout> loadoutOf(std::uint32_t clientId) const;
    // The players in the room (loading or playing), for chat: their names and teams (-1: no tank yet).
    struct Member {
        std::uint32_t clientId = 0;
        std::string name;
        int team = -1;
    };
    [[nodiscard]] std::vector<Member> members() const;

private:
    struct Client {
        std::uint32_t id = 0;
        bool welcomed = false; // loading content; no tank yet
        bool joined = false;   // has a tank
        std::uint64_t welcomedTick = 0;
        sim::Loadout loadout;  // from the Hello, used on Ready
        std::string name;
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
    struct Bot {
        std::uint32_t tankId = 0;
        bool defender = false; // capture the flag: guards the base instead of raiding
        float wanderTurn = 0.0f;
        float wanderTimer = 0.0f;
        float activeTimer = 0.0f; // > 0 while the bot holds its active accessory
        // Getting around walls.
        int side = 1;              // preferred way round an obstacle
        float stuckCheck = 1.0f;   // seconds to the next progress check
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

    void handleHello(Client& client, std::span<const std::uint8_t> bytes);
    void handleInput(Client& client, std::span<const std::uint8_t> bytes);
    void handleLoadoutRequest(Client& client, std::span<const std::uint8_t> bytes);
    void handleContentRequest(Client& client, std::span<const std::uint8_t> bytes);
    void handleReady(Client& client, std::span<const std::uint8_t> bytes);
    void sendContent();
    void reject(Client& client, const std::string& reason);
    sim::TankInput nextInput(Client& client);
    sim::TankInput botInput(Bot& bot);
    [[nodiscard]] std::optional<glm::vec3> botObjective(const Bot& bot, const sim::Tank& self) const;
    void sendSnapshots();
    void sendRadar();
    int pickTeam() const;
    void logMatchEvents(const std::vector<sim::SimEvent>& events);
    void sendHudMessages();
    [[nodiscard]] std::string tankName(std::uint32_t tankId) const;
    void send(std::uint32_t clientId, std::vector<std::uint8_t> bytes, bool reliable, bool disconnect = false);

    const sim::Defs& m_defs;
    RoomConfig m_config;
    std::string m_tag; // "[name] " for log lines, or empty
    sim::World m_world;
    sim::Visibility m_visibility;
    std::map<std::uint32_t, Client> m_clients;
    std::vector<Bot> m_bots;
    std::vector<sim::SimEvent> m_pendingEvents;               // since the last snapshot
    std::vector<OutgoingPacket> m_outgoing;
    std::uint32_t m_rng = 12345;
    int m_botCount = 0;
};

} // namespace tg::game
