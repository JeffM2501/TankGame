#pragma once

// Wire messages. Every packet starts with a one-byte MessageType.
// Snapshots are encoded by game/Snapshot (they need simulation types).

#include "core/Hash.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tg::net {

enum class MessageType : std::uint8_t {
    Hello = 1,    // client -> server, reliable: first message after connecting
    Welcome = 2,  // server -> client, reliable: handshake accepted
    Reject = 3,   // server -> client, reliable: handshake refused (then disconnect)
    Input = 4,    // client -> server, unreliable: recent input frames + acks
    Snapshot = 5, // server -> client, unreliable: world state (delta compressed)
    LoadoutRequest = 6, // client -> server, reliable: change build
    LoadoutResult = 7,  // server -> client, reliable: applied, pending respawn, or refused
    RadarUpdate = 8,    // server -> client, unreliable (radar channel): radar contacts
};

// A tank build as part ids (validated by the server against the game data).
struct WireLoadout {
    std::string chassis;
    std::string main;
    std::string alt;
    std::vector<std::string> passives;
    std::string active;

    bool operator==(const WireLoadout&) const = default;
};

struct Hello {
    std::uint32_t protocolVersion = 0;
    std::string playerName;
    WireLoadout loadout;
};

struct LoadoutRequest {
    WireLoadout loadout;
};

struct LoadoutResult {
    enum class Status : std::uint8_t { Applied = 0, PendingRespawn = 1, Refused = 2 };
    Status status = Status::Applied;
    std::string reason; // why it was refused
};

struct Welcome {
    std::uint32_t clientId = 0;
    std::uint32_t tankId = 0;
    std::uint16_t tickRate = 0;
    std::uint8_t snapshotInterval = 0; // server ticks between snapshots
    std::uint32_t serverTick = 0;
    std::string mapName;
    ContentHash contentHash; // defs + map; client must have identical data
    std::uint8_t teams = 2;  // 1 = free-for-all
    bool friendlyFire = false;
    std::uint8_t mode = 1;   // sim::GameMode
    std::uint16_t scoreLimit = 0; // 0 = none
    float timeLimit = 0.0f;       // seconds, 0 = none
};

struct Reject {
    std::string reason;
};

// One tank on a client's radar, quantized: position to kRadarUnit metres in
// the ground plane, heading to 1/256 of a turn. Flags are sim::ContactFlags.
struct RadarContact {
    std::uint32_t id = 0;
    std::int16_t x = 0;
    std::int16_t z = 0;
    std::uint8_t heading = 0;
    std::uint8_t flags = 0;

    bool operator==(const RadarContact&) const = default;
};
inline constexpr float kRadarUnit = 0.25f; // metres

struct RadarUpdate {
    std::uint32_t tick = 0; // server tick the contacts are from
    bool jammed = false;    // the client's tank is jammed: its radar shows static
    std::vector<RadarContact> contacts;
};
inline constexpr std::size_t kMaxRadarContacts = 256;

// One client tick of input, quantized exactly as the server will see it.
struct InputFrame {
    std::int8_t forward = 0; // -127..127
    std::int8_t turn = 0;
    float aimYaw = 0.0f;
    float aimPitch = 0.0f;
    std::uint8_t buttons = 0; // kButton*

    static constexpr std::uint8_t kButtonFire = 1;
    static constexpr std::uint8_t kButtonFireAlt = 2;
    static constexpr std::uint8_t kButtonActive = 4;

    bool operator==(const InputFrame&) const = default;
};

// Sent every client tick. Carries the newest frames (oldest first) so a lost
// packet is covered by the next one.
struct InputMessage {
    std::uint32_t ackSnapshotTick = 0; // newest snapshot received (delta baseline)
    std::uint32_t viewTick = 0;        // server tick the client is rendering (lag compensation)
    std::uint32_t firstSeq = 0;        // sequence number of frames[0]
    std::vector<InputFrame> frames;
};

inline constexpr std::size_t kMaxPlayerNameLength = 32;
inline constexpr std::size_t kMaxInputFramesPerMessage = 8;
inline constexpr std::size_t kMaxPassives = 8;

std::optional<MessageType> peekType(std::span<const std::uint8_t> packet);

std::vector<std::uint8_t> encode(const Hello& msg);
std::vector<std::uint8_t> encode(const Welcome& msg);
std::vector<std::uint8_t> encode(const Reject& msg);
std::vector<std::uint8_t> encode(const InputMessage& msg);
std::vector<std::uint8_t> encode(const LoadoutRequest& msg);
std::vector<std::uint8_t> encode(const LoadoutResult& msg);
std::vector<std::uint8_t> encode(const RadarUpdate& msg);

// Return nullopt if the packet is the wrong type, truncated, or has trailing bytes.
std::optional<Hello> decodeHello(std::span<const std::uint8_t> packet);
std::optional<Welcome> decodeWelcome(std::span<const std::uint8_t> packet);
std::optional<Reject> decodeReject(std::span<const std::uint8_t> packet);
std::optional<InputMessage> decodeInput(std::span<const std::uint8_t> packet);
std::optional<LoadoutRequest> decodeLoadoutRequest(std::span<const std::uint8_t> packet);
std::optional<LoadoutResult> decodeLoadoutResult(std::span<const std::uint8_t> packet);
std::optional<RadarUpdate> decodeRadarUpdate(std::span<const std::uint8_t> packet);

} // namespace tg::net
