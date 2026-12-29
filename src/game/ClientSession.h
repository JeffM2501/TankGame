#pragma once

// Client side of a networked game. Transport-agnostic: feed it server packets,
// call Tick() at the simulation rate (send what it returns), AdvanceTime()
// every frame, and draw View().
//
// - The local tank is predicted: inputs are applied immediately, then replayed
//   on top of each authoritative snapshot (reconciliation). Small corrections
//   are smoothed out visually.
// - Everything else is interpolated between snapshots, INTERPOLATION_DELAY_TICKS
//   behind the newest one, so it moves smoothly despite jitter and loss.

#include "game/Snapshot.h"
#include "net/Messages.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/WeaponOverrides.h"
#include "sim/World.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace tg::game
{

struct ClientView
{
    std::vector<sim::Tank> tanks; // includes the predicted local tank
    std::vector<sim::Projectile> projectiles;
    std::vector<sim::Drone> drones;
    std::vector<sim::Pickup> pickups;
    sim::MatchState match;
    std::vector<sim::Flag> flags;
};

// What the radar shows: contacts placed at render time (interpolated between
// the server's radar updates, like everything else drawn).
struct RadarBlip
{
    std::uint32_t id = 0;
    glm::vec3 position{0.0f}; // ground plane (y = 0)
    float heading = 0.0f;     // hull yaw, radians
    std::uint8_t flags = 0;   // sim::ContactFlags
};
struct RadarView
{
    bool valid = false;  // a radar update has arrived
    bool jammed = false; // show static
    std::vector<RadarBlip> blips;
};
// One radar update as it stands (no interpolation): offline play, tests.
RadarView ToRadarView(const net::RadarUpdate& update);

struct ClientStats
{
    std::uint32_t newestSnapshotTick = 0;
    double renderTick = 0.0;
    std::size_t pendingInputs = 0;
    float lastCorrection = 0.0f; // metres the last reconciliation moved the local tank
    std::uint64_t snapshotsReceived = 0;
    std::uint64_t snapshotsDropped = 0; // undecodable (missing baseline) or out of order
};

class ClientSession
{
public:
    // Connecting -> Welcomed (fetch the manifest's content) -> start() -> Joining -> Joined -> Playing.
    // Moving to another room (JoinRoom / LeaveRoom, answered by a RoomResult)
    // goes back to Welcomed with the new room's Welcome: the old room's world
    // and everything learned about it are dropped, and the owner fetches the
    // new room's content and calls start() again. RoomChanges() counts the moves.
    enum class State
    {
        CONNECTING,
        WELCOMED,
        JOINING,
        PLAYING,
        REJECTED
    };

    ClientSession(const sim::Defs& defs, net::Hello hello);

    [[nodiscard]] std::vector<std::uint8_t> HelloPacket() const;
    void OnPacket(std::span<const std::uint8_t> bytes);

    [[nodiscard]] State GetState() const
    {
        return m_state;
    }
    [[nodiscard]] const net::Welcome& GetWelcome() const
    {
        return m_welcome;
    }
    // The rules of the room we are in: the client's Defs, with the weapon
    // values the room's Welcome changes. The reference stays good while the
    // session lives, but what it holds changes with the room.
    [[nodiscard]] const sim::Defs& GetDefs() const
    {
        return m_ownDefs ? m_roomDefs : m_defs;
    }
    [[nodiscard]] const std::string& RejectReason() const
    {
        return m_rejectReason;
    }

    // After the Welcome: the owner fetches the manifest's content (see
    // game/Content.h), checks the content hash, then starts with the map.
    // Returns the Ready packet to send (reliably); play begins when the
    // server answers with our tank.
    [[nodiscard]] std::vector<std::uint8_t> Start(const sim::Map& map, bool waitToSpawn = false);

    // Asks the server for a new build (send reliably). The answer arrives
    // through TakeLoadoutResult().
    [[nodiscard]] std::vector<std::uint8_t> LoadoutRequest(const sim::Loadout& loadout) const;
    std::optional<net::LoadoutResult> TakeLoadoutResult()
    {
        return std::exchange(m_loadoutResult, std::nullopt);
    }
    // Messages the room's scripts showed this player, oldest first.
    std::vector<std::string> TakeHudMessages()
    {
        return std::exchange(m_hudMessages, {});
    }
    // Chat lines from the server (kept across room changes), oldest first.
    std::vector<net::ChatMessage> TakeChat()
    {
        return std::exchange(m_chat, {});
    }
    [[nodiscard]] std::vector<std::uint8_t> ChatSend(net::ChatChannel channel, const std::string& text,
                                                     const std::string& to = {}) const;

    // Rooms (send reliably). The list arrives through GetRoomList(); answers
    // to a move through TakeRoomResult().
    [[nodiscard]] std::vector<std::uint8_t> RoomListRequest(bool subscribe) const;
    [[nodiscard]] std::vector<std::uint8_t> JoinRoom(std::uint32_t roomId) const;
    [[nodiscard]] std::vector<std::uint8_t> LeaveRoom() const;
    [[nodiscard]] std::vector<std::uint8_t> CreateRoom(const net::CreateRoom& room) const;
    [[nodiscard]] const std::optional<net::RoomList>& GetRoomList() const
    {
        return m_roomList;
    }
    [[nodiscard]] std::uint64_t RoomListsReceived() const
    {
        return m_roomListsReceived;
    }
    std::optional<net::RoomResult> TakeRoomResult()
    {
        return std::exchange(m_roomResult, std::nullopt);
    }
    [[nodiscard]] std::uint32_t RoomChanges() const
    {
        return m_roomChanges;
    }

    // One client simulation tick. Returns the Input packet to send (unreliable).
    std::vector<std::uint8_t> Tick(const sim::TankInput& input);
    // Real time passing; drives the estimate of the server's clock.
    void AdvanceTime(double seconds);

    // What to draw. `alpha` (0..1) interpolates the local tank between client ticks.
    [[nodiscard]] ClientView View(float alpha) const;
    [[nodiscard]] RadarView Radar() const;
    // Events whose time has come (server events are released at render time;
    // the local tank's own shots are predicted and released immediately).
    std::vector<sim::SimEvent> TakeEvents();

    [[nodiscard]] const sim::World* GetWorld() const
    {
        return m_world.get();
    }
    [[nodiscard]] std::uint32_t LocalTankId() const
    {
        return m_tankId;
    }
    [[nodiscard]] const sim::Tank* PredictedTank() const
    {
        return m_hasPredicted ? &m_predicted : nullptr;
    }
    // The tick movers are drawn at: the predicted tank's, so a platform and
    // the tank on it agree. `alpha` as for View().
    // The server tick the predicted tank stands for.
    [[nodiscard]] std::uint64_t PredictedTick() const
    {
        return m_predictTick;
    }
    [[nodiscard]] double MoverTick(float alpha) const
    {
        return std::max(0.0, static_cast<double>(m_predictTick) - 1.0 + static_cast<double>(alpha));
    }
    [[nodiscard]] ClientStats Stats() const;

private:
    void HandleSnapshot(std::span<const std::uint8_t> bytes);
    void ForgetRoom(); // drops what belongs to the room we are leaving
    void HandleRadar(std::span<const std::uint8_t> bytes);
    void Reconcile(const WorldSnapshot& snapshot, std::uint32_t ackInputSeq);
    void PredictShot(int slot);
    [[nodiscard]] const WorldSnapshot* FindSnapshot(std::uint32_t tick) const;
    [[nodiscard]] double RenderTick() const;

    bool ApplyRoomWeapons(); // m_welcome's, into m_roomDefs; false if they don't fit

    const sim::Defs& m_defs;
    sim::Defs m_roomDefs;   // m_defs with the room's weapon values...
    bool m_ownDefs = false; // ...if it changes any
    net::Hello m_hello;
    State m_state = State::CONNECTING;
    net::Welcome m_welcome;
    std::uint32_t m_tankId = 0;
    std::string m_rejectReason;
    std::optional<net::LoadoutResult> m_loadoutResult;
    std::vector<std::string> m_hudMessages;
    std::vector<net::ChatMessage> m_chat;
    std::optional<net::RoomList> m_roomList;
    std::uint64_t m_roomListsReceived = 0;
    std::optional<net::RoomResult> m_roomResult;
    std::uint32_t m_roomChanges = 0;
    std::unique_ptr<sim::World> m_world; // map geometry + targets, for prediction and raycasts
    float m_dt = 1.0f / 60.0f;

    std::deque<WorldSnapshot> m_snapshots; // oldest first
    std::deque<net::RadarUpdate> m_radar;  // newest few, oldest first
    double m_serverTime = 0.0;             // estimated server tick (fractional)
    bool m_haveTime = false;

    std::uint32_t m_nextSeq = 1;
    std::deque<std::pair<std::uint32_t, net::InputFrame>> m_pendingInputs; // not yet applied by server
    std::uint64_t m_predictTick = 0;                                       // the server tick m_predicted stands for
    sim::Tank m_predicted;
    sim::Tank m_prevPredicted;
    bool m_hasPredicted = false;
    glm::vec3 m_correction{0.0f};
    float m_lastCorrection = 0.0f;

    std::deque<std::pair<std::uint32_t, sim::SimEvent>> m_eventQueue; // (tick, event)
    std::vector<sim::SimEvent> m_readyEvents;
    std::uint64_t m_snapshotsReceived = 0;
    std::uint64_t m_snapshotsDropped = 0;
};

} // namespace tg::game
