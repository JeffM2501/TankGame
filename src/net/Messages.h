#pragma once

// Wire messages. Every packet starts with a one-byte MessageType.
// Snapshots are encoded by game/Snapshot (they need simulation types).

#include "core/Hash.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tg::net
{

enum class MessageType : std::uint8_t
{
    HELLO = 1,              // client -> server, reliable: first message after connecting
    WELCOME = 2,            // server -> client, reliable: handshake accepted
    REJECT = 3,             // server -> client, reliable: handshake refused (then disconnect)
    INPUT = 4,              // client -> server, unreliable: recent input frames + acks
    SNAPSHOT = 5,           // server -> client, unreliable: world state (delta compressed)
    LOADOUT_REQUEST = 6,    // client -> server, reliable: change build
    LOADOUT_RESULT = 7,     // server -> client, reliable: applied, pending respawn, or refused
    RADAR_UPDATE = 8,       // server -> client, unreliable (radar channel): radar contacts
    CONTENT_REQUEST = 9,    // client -> server, reliable: manifest entries the client doesn't have
    CONTENT_CHUNK = 10,     // server -> client, reliable (content channel): part of a requested file
    READY = 11,             // client -> server, reliable: content loaded, put me in the game
    JOINED = 12,            // server -> client, reliable: your tank
    HUD_MESSAGE = 13,       // server -> client, reliable: a message a script shows on screen
    ROOM_LIST_REQUEST = 14, // client -> server, reliable: send the room list (and keep sending it while subscribed)
    ROOM_LIST = 15,         // server -> client, reliable: the server's rooms
    JOIN_ROOM = 16,         // client -> server, reliable: move me to this room
    LEAVE_ROOM = 17,        // client -> server, reliable: back to the lobby
    ROOM_RESULT = 18,       // server -> client, reliable: moving (a Welcome follows) or refused
    CREATE_ROOM = 19,       // client -> server, reliable: open a player room and move me there
    CHAT_SEND = 20,         // client -> server, reliable: a chat line for the room, the team or one player
    CHAT_MESSAGE = 21,      // server -> client, reliable: a chat line (or a system line) to show
    BLOCK_LIST = 22,        // client -> server, reliable: the accounts this player blocks (servers with accounts)
    REPORT_PLAYER = 23,     // client -> server, reliable: report a player to the moderators (servers with accounts)
};

// A tank build as part ids (validated by the server against the game data).
struct WireLoadout
{
    std::string chassis;
    std::string main;
    std::string alt;
    std::vector<std::string> passives;
    std::string active;

    bool operator==(const WireLoadout&) const = default;
};

struct Hello
{
    std::uint32_t protocolVersion = 0;
    std::string playerName;
    WireLoadout loadout;
    std::string room = {}; // the room to join by name; empty: wherever the server puts newcomers
    // The join ticket from the central service (net/Ticket.h); empty on a
    // no-auth server. On a server that checks tickets, the player's name
    // comes from the ticket, not playerName.
    std::vector<std::uint8_t> ticket = {};
};
inline constexpr std::size_t MAX_HELLO_TICKET_BYTES = 512;

struct LoadoutRequest
{
    WireLoadout loadout;
};

struct LoadoutResult
{
    enum class Status : std::uint8_t
    {
        APPLIED = 0,
        PENDING_RESPAWN = 1,
        REFUSED = 2
    };
    Status status = Status::APPLIED;
    std::string reason; // why it was refused
};

// One file a client needs to play: the compiled map, or a model it places.
struct ManifestEntry
{
    enum class Kind : std::uint8_t
    {
        MAP = 0,
        MODEL = 1,
        MODEL_SETUP = 2
    }; // ModelSetup: a model's sidecar
    Kind kind = Kind::MAP;
    std::string name; // the map's name (data/maps/<name>.json), or a model's under data/models/
    std::uint64_t size = 0;
    ContentHash hash;

    bool operator==(const ManifestEntry&) const = default;
};
inline constexpr std::size_t MAX_MANIFEST_ENTRIES = 4097;              // a map and its models
inline constexpr std::uint64_t MAX_CONTENT_FILE_BYTES = 64ull << 20;   // any one file
inline constexpr std::uint64_t MAX_CONTENT_TOTAL_BYTES = 256ull << 20; // a whole manifest
inline constexpr std::size_t CONTENT_CHUNK_BYTES = 8 * 1024;

// A weapon value this room changes from data/defs (sim/WeaponOverrides.h).
struct WeaponOverride
{
    std::string weapon;
    std::string field;
    float value = 0.0f;

    bool operator==(const WeaponOverride&) const = default;
};
inline constexpr std::size_t MAX_WEAPON_OVERRIDES = 4096;

// Accepted: the client fetches what the manifest lists (from its own data,
// its cache or the server), then sends Ready and gets its tank in Joined.
struct Welcome
{
    std::uint32_t clientId = 0;
    std::uint16_t tickRate = 0;
    std::uint8_t snapshotInterval = 0; // server ticks between snapshots
    std::string mapName;
    ContentHash contentHash;             // defs + compiled map; the client's defs must match
    std::vector<ManifestEntry> manifest; // entry 0 is the map
    std::uint8_t teams = 2;              // 1 = free-for-all
    bool friendlyFire = false;
    std::uint8_t mode = 1;                    // sim::GameMode
    std::uint16_t scoreLimit = 0;             // 0 = none
    float timeLimit = 0.0f;                   // seconds, 0 = none
    std::vector<WeaponOverride> weapons = {}; // applied over the client's defs while in this room
};

struct Reject
{
    std::string reason;
};

// Manifest entries (indices into the Welcome's manifest) to send.
struct ContentRequest
{
    std::vector<std::uint16_t> entries;
};

// Bytes [offset, offset + data.size()) of a manifest entry. An entry's chunks
// arrive in order, back to back.
struct ContentChunk
{
    std::uint16_t entry = 0;
    std::uint64_t offset = 0;
    std::vector<std::uint8_t> data;
};

struct Ready
{
    bool waitToSpawn = false; // spawn when the player first fires, not at once
};

struct Joined
{
    std::uint32_t tankId = 0;
    std::uint32_t serverTick = 0;
};

// Text a room's script shows on this player's screen.
struct HudMessage
{
    std::string text;
};
inline constexpr std::size_t MAX_HUD_MESSAGE_LENGTH = 512; // bytes of UTF-8

// Rooms. Ids are the server's and stay the same while a room exists.
struct RoomListRequest
{
    bool subscribe = false; // keep sending the list when it changes (at most once a second)
};

struct RoomInfo
{
    std::uint32_t id = 0;
    std::string name;
    std::string mapName;
    std::uint8_t mode = 0; // sim::GameMode
    std::uint8_t teams = 1;
    std::uint8_t players = 0;
    std::uint8_t bots = 0;
    std::uint8_t maxPlayers = 0; // players and bots together
    std::uint16_t scoreLimit = 0;
    float timeLimit = 0.0f; // seconds, 0 = none
    float elapsed = 0.0f;   // seconds into the current match
    bool intermission = false;
    bool permanent = true;            // from the server config (player rooms close when empty)
    std::vector<std::int32_t> scores; // per team; free-for-all: the leading tank's score

    bool operator==(const RoomInfo&) const = default;
};
inline constexpr std::size_t MAX_ROOMS = 256;

// What players may open rooms with on this server (CreateRoom is checked against it).
struct PlayerRoomOffer
{
    bool enabled = false;
    std::vector<std::string> maps;
    std::vector<std::uint8_t> modes; // sim::GameMode
    std::vector<std::string> scripts;
    std::uint8_t maxBots = 0;
    std::uint16_t maxScoreLimit = 0;
    float maxTimeLimit = 0.0f; // seconds

    bool operator==(const PlayerRoomOffer&) const = default;
};
inline constexpr std::size_t MAX_OFFERED_ITEMS = 64;

struct RoomList
{
    std::uint32_t yourRoom = 0;
    std::vector<RoomInfo> rooms;
    PlayerRoomOffer offer;

    bool operator==(const RoomList&) const = default;
};

struct JoinRoom
{
    std::uint32_t roomId = 0;
};

struct LeaveRoom
{
};

// A player room, within what the server allows.
struct CreateRoom
{
    std::string name;
    std::string map;        // a name the server offers
    std::uint8_t mode = 0;  // sim::GameMode (not the lobby)
    std::uint8_t teams = 0; // 0: the mode's usual
    bool friendlyFire = false;
    std::int32_t scoreLimit = -1; // -1: the mode's default; 0 = none
    float timeLimit = -1.0f;      // seconds; -1: the mode's default; 0 = none
    std::uint8_t bots = 0;
    std::uint8_t botSkill = 1; // game::BotSkill: easy, normal, hard (training is for local servers)
    std::vector<std::string> scripts;

    bool operator==(const CreateRoom&) const = default;
};
inline constexpr std::size_t MAX_ROOM_SCRIPTS = 8;
inline constexpr std::size_t MAX_SCRIPT_NAME_LENGTH = 64;

struct RoomResult
{
    enum class Status : std::uint8_t
    {
        MOVING = 0,
        REFUSED = 1
    };
    Status status = Status::MOVING;
    std::uint32_t roomId = 0;
    std::string reason; // refused: why
};

// One tank on a client's radar, quantized: position to RADAR_UNIT metres in
// the ground plane, heading to 1/256 of a turn. Flags are sim::ContactFlags.
struct RadarContact
{
    std::uint32_t id = 0;
    std::int16_t x = 0;
    std::int16_t z = 0;
    std::uint8_t heading = 0;
    std::uint8_t flags = 0;

    bool operator==(const RadarContact&) const = default;
};
inline constexpr float RADAR_UNIT = 0.25f; // metres

struct RadarUpdate
{
    std::uint32_t tick = 0; // server tick the contacts are from
    bool jammed = false;    // the client's tank is jammed: its radar shows static
    std::vector<RadarContact> contacts;
};
inline constexpr std::size_t MAX_RADAR_CONTACTS = 256;

// One client tick of input, quantized exactly as the server will see it.
struct InputFrame
{
    std::int8_t forward = 0; // -127..127
    std::int8_t turn = 0;
    float aimYaw = 0.0f;
    float aimPitch = 0.0f;
    std::uint8_t buttons = 0; // BUTTON*

    static constexpr std::uint8_t BUTTON_FIRE = 1;
    static constexpr std::uint8_t BUTTON_FIRE_ALT = 2;
    static constexpr std::uint8_t BUTTON_ACTIVE = 4;

    bool operator==(const InputFrame&) const = default;
};

// Sent every client tick. Carries the newest frames (oldest first) so a lost
// packet is covered by the next one.
struct InputMessage
{
    std::uint32_t ackSnapshotTick = 0; // newest snapshot received (delta baseline)
    std::uint32_t viewTick = 0;        // server tick the client is rendering (lag compensation)
    std::uint32_t firstSeq = 0;        // sequence number of frames[0]
    std::vector<InputFrame> frames;
};

inline constexpr std::size_t MAX_PLAYER_NAME_LENGTH = 32;
inline constexpr std::size_t MAX_ROOM_NAME_LENGTH = 32; // bytes
inline constexpr std::size_t MAX_INPUT_FRAMES_PER_MESSAGE = 8;
inline constexpr std::size_t MAX_PASSIVES = 8;

// Chat. The server cleans, caps and filters the text before relaying it.
enum class ChatChannel : std::uint8_t
{
    ROOM = 0,   // everyone in the room
    TEAM = 1,   // your team in the room
    DIRECT = 2, // one player in the room, by name
    SYSTEM = 3, // from the server: joins, leaves, refusals, the operator (server -> client only)
};
inline constexpr std::size_t MAX_CHAT_LENGTH = 200; // code points, after cleaning
inline constexpr std::size_t MAX_CHAT_BYTES = 4 * MAX_CHAT_LENGTH;

struct ChatSend
{
    ChatChannel channel = ChatChannel::ROOM;
    std::string to; // Direct: the player's name
    std::string text;

    bool operator==(const ChatSend&) const = default;
};

struct ChatMessage
{
    ChatChannel channel = ChatChannel::ROOM;
    std::uint32_t fromClient = 0; // 0: the server
    std::string from;             // the sender's name (System: empty, or "Server" for the operator)
    std::string to;               // Direct: the recipient's name
    std::uint8_t team = 255;      // the sender's team (255: none)
    std::string text;
    bool filtered = false; // the filter masked something in it

    bool operator==(const ChatMessage&) const = default;
};

// The accounts a signed-in player blocks: the server keeps their chat and
// DMs from the player, and the player's DMs from them. Sent after joining and
// whenever the list changes; each one replaces the last.
inline constexpr std::size_t MAX_BLOCK_LIST = 1000;
struct BlockList
{
    std::vector<std::int64_t> accounts;

    bool operator==(const BlockList&) const = default;
};

// A report about another player on the server (/report NAME CATEGORY
// [DETAILS]). The server sends it to the account service with the reported
// player's recent chat that this player saw.
enum class ReportCategory : std::uint8_t
{
    CHEATING = 0,
    CHAT = 1,
    NAME = 2,
    GRIEFING = 3,
    OTHER = 4
};
inline constexpr std::size_t MAX_REPORT_DETAILS = 500;               // bytes, as the service keeps them
[[nodiscard]] const char* ReportCategoryId(ReportCategory category); // "cheating", ...
[[nodiscard]] std::optional<ReportCategory> ParseReportCategory(std::string_view id);
struct ReportPlayer
{
    std::string name; // the player, as named on this server
    ReportCategory category = ReportCategory::OTHER;
    std::string details;

    bool operator==(const ReportPlayer&) const = default;
};

std::optional<MessageType> PeekType(std::span<const std::uint8_t> packet);
// The channel (Net.h) a message goes on.
std::uint8_t ChannelFor(std::span<const std::uint8_t> packet, bool reliable);

std::vector<std::uint8_t> Encode(const Hello& msg);
std::vector<std::uint8_t> Encode(const Welcome& msg);
std::vector<std::uint8_t> Encode(const Reject& msg);
std::vector<std::uint8_t> Encode(const InputMessage& msg);
std::vector<std::uint8_t> Encode(const LoadoutRequest& msg);
std::vector<std::uint8_t> Encode(const LoadoutResult& msg);
std::vector<std::uint8_t> Encode(const RadarUpdate& msg);
std::vector<std::uint8_t> Encode(const ContentRequest& msg);
std::vector<std::uint8_t> Encode(const ContentChunk& msg);
std::vector<std::uint8_t> Encode(const Ready& msg);
std::vector<std::uint8_t> Encode(const Joined& msg);
std::vector<std::uint8_t> Encode(const HudMessage& msg);
std::vector<std::uint8_t> Encode(const RoomListRequest& msg);
std::vector<std::uint8_t> Encode(const RoomList& msg);
std::vector<std::uint8_t> Encode(const JoinRoom& msg);
std::vector<std::uint8_t> Encode(const LeaveRoom& msg);
std::vector<std::uint8_t> Encode(const RoomResult& msg);
std::vector<std::uint8_t> Encode(const CreateRoom& msg);

// Return nullopt if the packet is the wrong type, truncated, or has trailing bytes.
std::optional<Hello> DecodeHello(std::span<const std::uint8_t> packet);
std::optional<Welcome> DecodeWelcome(std::span<const std::uint8_t> packet);
std::optional<Reject> DecodeReject(std::span<const std::uint8_t> packet);
std::optional<InputMessage> DecodeInput(std::span<const std::uint8_t> packet);
std::optional<LoadoutRequest> DecodeLoadoutRequest(std::span<const std::uint8_t> packet);
std::optional<LoadoutResult> DecodeLoadoutResult(std::span<const std::uint8_t> packet);
std::optional<RadarUpdate> DecodeRadarUpdate(std::span<const std::uint8_t> packet);
std::optional<ContentRequest> DecodeContentRequest(std::span<const std::uint8_t> packet);
std::optional<ContentChunk> DecodeContentChunk(std::span<const std::uint8_t> packet);
std::optional<Ready> DecodeReady(std::span<const std::uint8_t> packet);
std::optional<Joined> DecodeJoined(std::span<const std::uint8_t> packet);
std::optional<HudMessage> DecodeHudMessage(std::span<const std::uint8_t> packet);
std::optional<RoomListRequest> DecodeRoomListRequest(std::span<const std::uint8_t> packet);
std::optional<RoomList> DecodeRoomList(std::span<const std::uint8_t> packet);
std::optional<JoinRoom> DecodeJoinRoom(std::span<const std::uint8_t> packet);
std::optional<LeaveRoom> DecodeLeaveRoom(std::span<const std::uint8_t> packet);
std::optional<RoomResult> DecodeRoomResult(std::span<const std::uint8_t> packet);
std::optional<CreateRoom> DecodeCreateRoom(std::span<const std::uint8_t> packet);
std::vector<std::uint8_t> Encode(const ChatSend& msg);
std::optional<ChatSend> DecodeChatSend(std::span<const std::uint8_t> packet);
std::vector<std::uint8_t> Encode(const BlockList& msg);
std::optional<BlockList> DecodeBlockList(std::span<const std::uint8_t> packet);
std::vector<std::uint8_t> Encode(const ChatMessage& msg);
std::optional<ChatMessage> DecodeChatMessage(std::span<const std::uint8_t> packet);
std::vector<std::uint8_t> Encode(const ReportPlayer& msg);
std::optional<ReportPlayer> DecodeReportPlayer(std::span<const std::uint8_t> packet);

} // namespace tg::net
