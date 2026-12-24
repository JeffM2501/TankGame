#include "net/Messages.h"

#include "core/BinaryStream.h"

#include <algorithm>

namespace tg::net {

namespace {

constexpr std::size_t kMaxIdLength = 32;

BinaryWriter begin(MessageType type)
{
    BinaryWriter out;
    out.writeU8(static_cast<std::uint8_t>(type));
    return out;
}

bool readHeader(BinaryReader& in, MessageType expected)
{
    return in.readU8() == static_cast<std::uint8_t>(expected) && in.ok();
}

template <class T>
std::optional<T> finish(const BinaryReader& in, T&& value)
{
    if (!in.ok() || !in.atEnd())
        return std::nullopt;
    return std::forward<T>(value);
}

void writeLoadout(BinaryWriter& out, const WireLoadout& l)
{
    out.writeString(l.chassis);
    out.writeString(l.main);
    out.writeString(l.alt);
    out.writeU8(static_cast<std::uint8_t>(std::min(l.passives.size(), std::size_t{255})));
    for (const std::string& p : l.passives)
        out.writeString(p);
    out.writeString(l.active);
}

bool readLoadout(BinaryReader& in, WireLoadout& l)
{
    l.chassis = in.readString(kMaxIdLength);
    l.main = in.readString(kMaxIdLength);
    l.alt = in.readString(kMaxIdLength);
    const std::uint8_t count = in.readU8();
    if (count > kMaxPassives)
        return false;
    l.passives.resize(count);
    for (std::string& p : l.passives)
        p = in.readString(kMaxIdLength);
    l.active = in.readString(kMaxIdLength);
    return in.ok();
}

} // namespace

std::optional<MessageType> peekType(std::span<const std::uint8_t> packet)
{
    if (packet.empty())
        return std::nullopt;
    return static_cast<MessageType>(packet[0]);
}

std::vector<std::uint8_t> encode(const Hello& msg)
{
    BinaryWriter out = begin(MessageType::Hello);
    out.writeU32(msg.protocolVersion);
    out.writeString(msg.playerName);
    writeLoadout(out, msg.loadout);
    out.writeString(msg.room.substr(0, kMaxRoomNameLength));
    const std::size_t ticketBytes = std::min(msg.ticket.size(), kMaxHelloTicketBytes);
    out.writeU16(static_cast<std::uint16_t>(ticketBytes));
    out.writeBytes(std::span(msg.ticket).first(ticketBytes));
    return out.data();
}

std::vector<std::uint8_t> encode(const Welcome& msg)
{
    BinaryWriter out = begin(MessageType::Welcome);
    out.writeU32(msg.clientId);
    out.writeU16(msg.tickRate);
    out.writeU8(msg.snapshotInterval);
    out.writeString(msg.mapName);
    out.writeBytes(msg.contentHash.bytes);
    out.writeVarU64(msg.manifest.size());
    for (const ManifestEntry& e : msg.manifest) {
        out.writeU8(static_cast<std::uint8_t>(e.kind));
        out.writeString(e.name);
        out.writeU64(e.size);
        out.writeBytes(e.hash.bytes);
    }
    out.writeU8(msg.teams);
    out.writeBool(msg.friendlyFire);
    out.writeU8(msg.mode);
    out.writeU16(msg.scoreLimit);
    out.writeF32(msg.timeLimit);
    return out.data();
}

std::vector<std::uint8_t> encode(const ContentRequest& msg)
{
    BinaryWriter out = begin(MessageType::ContentRequest);
    out.writeVarU64(msg.entries.size());
    for (const std::uint16_t e : msg.entries)
        out.writeU16(e);
    return out.data();
}

std::vector<std::uint8_t> encode(const ContentChunk& msg)
{
    BinaryWriter out = begin(MessageType::ContentChunk);
    out.writeU16(msg.entry);
    out.writeVarU64(msg.offset);
    out.writeVarU64(msg.data.size());
    out.writeBytes(msg.data);
    return out.data();
}

std::vector<std::uint8_t> encode(const Ready&)
{
    return begin(MessageType::Ready).data();
}

std::vector<std::uint8_t> encode(const Joined& msg)
{
    BinaryWriter out = begin(MessageType::Joined);
    out.writeU32(msg.tankId);
    out.writeU32(msg.serverTick);
    return out.data();
}

std::optional<ContentRequest> decodeContentRequest(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::ContentRequest))
        return std::nullopt;
    const std::uint64_t count = in.readVarU64();
    if (!in.ok() || count > kMaxManifestEntries)
        return std::nullopt;
    ContentRequest msg;
    msg.entries.resize(static_cast<std::size_t>(count));
    for (std::uint16_t& e : msg.entries)
        e = in.readU16();
    return finish(in, std::move(msg));
}

std::optional<ContentChunk> decodeContentChunk(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::ContentChunk))
        return std::nullopt;
    ContentChunk msg;
    msg.entry = in.readU16();
    msg.offset = in.readVarU64();
    const std::uint64_t size = in.readVarU64();
    if (!in.ok() || size > kContentChunkBytes || size > in.remaining())
        return std::nullopt;
    msg.data.resize(static_cast<std::size_t>(size));
    in.readBytes(msg.data);
    return finish(in, std::move(msg));
}

std::optional<Ready> decodeReady(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::Ready))
        return std::nullopt;
    return finish(in, Ready{});
}

std::optional<Joined> decodeJoined(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::Joined))
        return std::nullopt;
    Joined msg;
    msg.tankId = in.readU32();
    msg.serverTick = in.readU32();
    return finish(in, std::move(msg));
}

std::vector<std::uint8_t> encode(const HudMessage& msg)
{
    BinaryWriter out = begin(MessageType::HudMessage);
    out.writeString(msg.text.substr(0, kMaxHudMessageLength));
    return out.data();
}

std::optional<HudMessage> decodeHudMessage(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::HudMessage))
        return std::nullopt;
    HudMessage msg;
    msg.text = in.readString(kMaxHudMessageLength);
    return finish(in, std::move(msg));
}

std::vector<std::uint8_t> encode(const RoomListRequest& msg)
{
    BinaryWriter out = begin(MessageType::RoomListRequest);
    out.writeBool(msg.subscribe);
    return out.data();
}

std::optional<RoomListRequest> decodeRoomListRequest(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::RoomListRequest))
        return std::nullopt;
    RoomListRequest msg;
    msg.subscribe = in.readBool();
    return finish(in, std::move(msg));
}

std::vector<std::uint8_t> encode(const RoomList& msg)
{
    BinaryWriter out = begin(MessageType::RoomList);
    out.writeU32(msg.yourRoom);
    const std::size_t count = std::min(msg.rooms.size(), kMaxRooms);
    out.writeVarU64(count);
    for (std::size_t i = 0; i < count; ++i) {
        const RoomInfo& r = msg.rooms[i];
        out.writeU32(r.id);
        out.writeString(r.name.substr(0, kMaxRoomNameLength));
        out.writeString(r.mapName.substr(0, kMaxRoomNameLength * 2));
        out.writeU8(r.mode);
        out.writeU8(r.teams);
        out.writeU8(r.players);
        out.writeU8(r.bots);
        out.writeU8(r.maxPlayers);
        out.writeU16(r.scoreLimit);
        out.writeF32(r.timeLimit);
        out.writeF32(r.elapsed);
        out.writeU8(static_cast<std::uint8_t>((r.intermission ? 1 : 0) | (r.permanent ? 2 : 0)));
        const std::size_t scores = std::min<std::size_t>(r.scores.size(), 4);
        out.writeU8(static_cast<std::uint8_t>(scores));
        for (std::size_t s = 0; s < scores; ++s)
            out.writeVarI64(r.scores[s]);
    }
    const PlayerRoomOffer& o = msg.offer;
    out.writeBool(o.enabled);
    const auto writeNames = [&](const std::vector<std::string>& names) {
        const std::size_t n = std::min(names.size(), kMaxOfferedItems);
        out.writeU8(static_cast<std::uint8_t>(n));
        for (std::size_t i = 0; i < n; ++i)
            out.writeString(names[i].substr(0, kMaxScriptNameLength));
    };
    writeNames(o.maps);
    const std::size_t modes = std::min(o.modes.size(), kMaxOfferedItems);
    out.writeU8(static_cast<std::uint8_t>(modes));
    for (std::size_t i = 0; i < modes; ++i)
        out.writeU8(o.modes[i]);
    writeNames(o.scripts);
    out.writeU8(o.maxBots);
    out.writeU16(o.maxScoreLimit);
    out.writeF32(o.maxTimeLimit);
    return out.data();
}

std::optional<RoomList> decodeRoomList(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::RoomList))
        return std::nullopt;
    RoomList msg;
    msg.yourRoom = in.readU32();
    const std::uint64_t count = in.readVarU64();
    if (count > kMaxRooms)
        return std::nullopt;
    for (std::uint64_t i = 0; i < count && in.ok(); ++i) {
        RoomInfo r;
        r.id = in.readU32();
        r.name = in.readString(kMaxRoomNameLength);
        r.mapName = in.readString(kMaxRoomNameLength * 2);
        r.mode = in.readU8();
        r.teams = in.readU8();
        r.players = in.readU8();
        r.bots = in.readU8();
        r.maxPlayers = in.readU8();
        r.scoreLimit = in.readU16();
        r.timeLimit = in.readF32();
        r.elapsed = in.readF32();
        const std::uint8_t flags = in.readU8();
        r.intermission = (flags & 1) != 0;
        r.permanent = (flags & 2) != 0;
        const std::uint8_t scores = in.readU8();
        if (scores > 4)
            return std::nullopt;
        for (std::uint8_t s = 0; s < scores; ++s)
            r.scores.push_back(static_cast<std::int32_t>(in.readVarI64()));
        msg.rooms.push_back(std::move(r));
    }
    PlayerRoomOffer& o = msg.offer;
    o.enabled = in.readBool();
    const auto readNames = [&](std::vector<std::string>& names) {
        const std::uint8_t n = in.readU8();
        if (n > kMaxOfferedItems)
            return false;
        for (std::uint8_t i = 0; i < n && in.ok(); ++i)
            names.push_back(in.readString(kMaxScriptNameLength));
        return true;
    };
    if (!readNames(o.maps))
        return std::nullopt;
    const std::uint8_t modes = in.readU8();
    if (modes > kMaxOfferedItems)
        return std::nullopt;
    for (std::uint8_t i = 0; i < modes; ++i)
        o.modes.push_back(in.readU8());
    if (!readNames(o.scripts))
        return std::nullopt;
    o.maxBots = in.readU8();
    o.maxScoreLimit = in.readU16();
    o.maxTimeLimit = in.readF32();
    return finish(in, std::move(msg));
}

std::vector<std::uint8_t> encode(const JoinRoom& msg)
{
    BinaryWriter out = begin(MessageType::JoinRoom);
    out.writeU32(msg.roomId);
    return out.data();
}

std::optional<JoinRoom> decodeJoinRoom(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::JoinRoom))
        return std::nullopt;
    JoinRoom msg;
    msg.roomId = in.readU32();
    return finish(in, std::move(msg));
}

std::vector<std::uint8_t> encode(const LeaveRoom&)
{
    return begin(MessageType::LeaveRoom).data();
}

std::optional<LeaveRoom> decodeLeaveRoom(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::LeaveRoom))
        return std::nullopt;
    return finish(in, LeaveRoom{});
}

std::vector<std::uint8_t> encode(const RoomResult& msg)
{
    BinaryWriter out = begin(MessageType::RoomResult);
    out.writeU8(static_cast<std::uint8_t>(msg.status));
    out.writeU32(msg.roomId);
    out.writeString(msg.reason.substr(0, kMaxHudMessageLength));
    return out.data();
}

std::optional<RoomResult> decodeRoomResult(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::RoomResult))
        return std::nullopt;
    RoomResult msg;
    const std::uint8_t status = in.readU8();
    if (status > 1)
        return std::nullopt;
    msg.status = static_cast<RoomResult::Status>(status);
    msg.roomId = in.readU32();
    msg.reason = in.readString(kMaxHudMessageLength);
    return finish(in, std::move(msg));
}

std::vector<std::uint8_t> encode(const CreateRoom& msg)
{
    BinaryWriter out = begin(MessageType::CreateRoom);
    out.writeString(msg.name.substr(0, kMaxRoomNameLength));
    out.writeString(msg.map.substr(0, kMaxScriptNameLength));
    out.writeU8(msg.mode);
    out.writeU8(msg.teams);
    out.writeBool(msg.friendlyFire);
    out.writeI32(msg.scoreLimit);
    out.writeF32(msg.timeLimit);
    out.writeU8(msg.bots);
    out.writeU8(msg.botSkill);
    const std::size_t scripts = std::min(msg.scripts.size(), kMaxRoomScripts);
    out.writeU8(static_cast<std::uint8_t>(scripts));
    for (std::size_t i = 0; i < scripts; ++i)
        out.writeString(msg.scripts[i].substr(0, kMaxScriptNameLength));
    return out.data();
}

std::optional<CreateRoom> decodeCreateRoom(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::CreateRoom))
        return std::nullopt;
    CreateRoom msg;
    msg.name = in.readString(kMaxRoomNameLength);
    msg.map = in.readString(kMaxScriptNameLength);
    msg.mode = in.readU8();
    msg.teams = in.readU8();
    msg.friendlyFire = in.readBool();
    msg.scoreLimit = in.readI32();
    msg.timeLimit = in.readF32();
    msg.bots = in.readU8();
    msg.botSkill = in.readU8();
    const std::uint8_t scripts = in.readU8();
    if (scripts > kMaxRoomScripts)
        return std::nullopt;
    for (std::uint8_t i = 0; i < scripts; ++i)
        msg.scripts.push_back(in.readString(kMaxScriptNameLength));
    return finish(in, std::move(msg));
}

std::vector<std::uint8_t> encode(const Reject& msg)
{
    BinaryWriter out = begin(MessageType::Reject);
    out.writeString(msg.reason);
    return out.data();
}

std::vector<std::uint8_t> encode(const InputMessage& msg)
{
    BinaryWriter out = begin(MessageType::Input);
    out.writeU32(msg.ackSnapshotTick);
    out.writeU32(msg.viewTick);
    out.writeU32(msg.firstSeq);
    out.writeU8(static_cast<std::uint8_t>(msg.frames.size()));
    for (const InputFrame& f : msg.frames) {
        out.writeInt(f.forward);
        out.writeInt(f.turn);
        out.writeF32(f.aimYaw);
        out.writeF32(f.aimPitch);
        out.writeU8(f.buttons);
    }
    return out.data();
}

std::vector<std::uint8_t> encode(const LoadoutRequest& msg)
{
    BinaryWriter out = begin(MessageType::LoadoutRequest);
    writeLoadout(out, msg.loadout);
    return out.data();
}

std::vector<std::uint8_t> encode(const LoadoutResult& msg)
{
    BinaryWriter out = begin(MessageType::LoadoutResult);
    out.writeU8(static_cast<std::uint8_t>(msg.status));
    out.writeString(msg.reason);
    return out.data();
}

std::optional<LoadoutRequest> decodeLoadoutRequest(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::LoadoutRequest))
        return std::nullopt;
    LoadoutRequest msg;
    if (!readLoadout(in, msg.loadout))
        return std::nullopt;
    return finish(in, std::move(msg));
}

std::vector<std::uint8_t> encode(const RadarUpdate& msg)
{
    BinaryWriter out = begin(MessageType::RadarUpdate);
    out.writeU32(msg.tick);
    out.writeBool(msg.jammed);
    const std::size_t count = std::min(msg.contacts.size(), kMaxRadarContacts);
    out.writeVarU64(count);
    for (std::size_t i = 0; i < count; ++i) {
        const RadarContact& c = msg.contacts[i];
        out.writeVarU64(c.id);
        out.writeU16(static_cast<std::uint16_t>(c.x));
        out.writeU16(static_cast<std::uint16_t>(c.z));
        out.writeU8(c.heading);
        out.writeU8(c.flags);
    }
    return out.data();
}

std::optional<RadarUpdate> decodeRadarUpdate(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::RadarUpdate))
        return std::nullopt;
    RadarUpdate msg;
    msg.tick = in.readU32();
    msg.jammed = in.readBool();
    const std::uint64_t count = in.readVarU64();
    if (!in.ok() || count > kMaxRadarContacts)
        return std::nullopt;
    msg.contacts.resize(static_cast<std::size_t>(count));
    for (RadarContact& c : msg.contacts) {
        c.id = static_cast<std::uint32_t>(in.readVarU64());
        c.x = static_cast<std::int16_t>(in.readU16());
        c.z = static_cast<std::int16_t>(in.readU16());
        c.heading = in.readU8();
        c.flags = in.readU8();
    }
    return finish(in, std::move(msg));
}

std::optional<LoadoutResult> decodeLoadoutResult(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::LoadoutResult))
        return std::nullopt;
    LoadoutResult msg;
    const std::uint8_t status = in.readU8();
    if (status > static_cast<std::uint8_t>(LoadoutResult::Status::Refused))
        return std::nullopt;
    msg.status = static_cast<LoadoutResult::Status>(status);
    msg.reason = in.readString(512);
    return finish(in, std::move(msg));
}

std::optional<Hello> decodeHello(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::Hello))
        return std::nullopt;
    Hello msg;
    msg.protocolVersion = in.readU32();
    msg.playerName = in.readString(kMaxPlayerNameLength);
    if (!readLoadout(in, msg.loadout))
        return std::nullopt;
    // Older clients send no room; they still learn the protocol doesn't match.
    if (!in.atEnd())
        msg.room = in.readString(kMaxRoomNameLength);
    if (!in.atEnd()) {
        const std::size_t ticketBytes = in.readU16();
        if (ticketBytes > kMaxHelloTicketBytes || ticketBytes > in.remaining())
            return std::nullopt;
        msg.ticket.resize(ticketBytes);
        in.readBytes(msg.ticket);
    }
    return finish(in, std::move(msg));
}

std::optional<Welcome> decodeWelcome(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::Welcome))
        return std::nullopt;
    Welcome msg;
    msg.clientId = in.readU32();
    msg.tickRate = in.readU16();
    msg.snapshotInterval = in.readU8();
    msg.mapName = in.readString(256);
    in.readBytes(msg.contentHash.bytes);
    const std::uint64_t entries = in.readVarU64();
    if (!in.ok() || entries > kMaxManifestEntries)
        return std::nullopt;
    msg.manifest.resize(static_cast<std::size_t>(entries));
    for (ManifestEntry& e : msg.manifest) {
        const std::uint8_t kind = in.readU8();
        if (kind > static_cast<std::uint8_t>(ManifestEntry::Kind::ModelSetup))
            return std::nullopt;
        e.kind = static_cast<ManifestEntry::Kind>(kind);
        e.name = in.readString(256);
        e.size = in.readU64();
        in.readBytes(e.hash.bytes);
        if (!in.ok())
            return std::nullopt;
    }
    msg.teams = in.readU8();
    msg.friendlyFire = in.readBool();
    msg.mode = in.readU8();
    msg.scoreLimit = in.readU16();
    msg.timeLimit = in.readF32();
    return finish(in, std::move(msg));
}

std::optional<Reject> decodeReject(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::Reject))
        return std::nullopt;
    Reject msg;
    msg.reason = in.readString(512);
    return finish(in, std::move(msg));
}

std::optional<InputMessage> decodeInput(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::Input))
        return std::nullopt;
    InputMessage msg;
    msg.ackSnapshotTick = in.readU32();
    msg.viewTick = in.readU32();
    msg.firstSeq = in.readU32();
    const std::uint8_t count = in.readU8();
    if (count > kMaxInputFramesPerMessage)
        return std::nullopt;
    msg.frames.resize(count);
    for (InputFrame& f : msg.frames) {
        f.forward = in.readInt<std::int8_t>();
        f.turn = in.readInt<std::int8_t>();
        f.aimYaw = in.readF32();
        f.aimPitch = in.readF32();
        f.buttons = in.readU8();
    }
    return finish(in, std::move(msg));
}

std::vector<std::uint8_t> encode(const ChatSend& msg)
{
    BinaryWriter out = begin(MessageType::ChatSend);
    out.writeU8(static_cast<std::uint8_t>(msg.channel));
    out.writeString(msg.to.substr(0, kMaxPlayerNameLength));
    out.writeString(msg.text.substr(0, kMaxChatBytes));
    return out.data();
}

std::optional<ChatSend> decodeChatSend(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::ChatSend))
        return std::nullopt;
    ChatSend msg;
    const std::uint8_t channel = in.readU8();
    if (channel > static_cast<std::uint8_t>(ChatChannel::Direct))
        return std::nullopt; // clients can't send system lines
    msg.channel = static_cast<ChatChannel>(channel);
    msg.to = in.readString(kMaxPlayerNameLength);
    msg.text = in.readString(kMaxChatBytes);
    return finish(in, std::move(msg));
}

std::vector<std::uint8_t> encode(const BlockList& msg)
{
    BinaryWriter out = begin(MessageType::BlockList);
    const std::size_t count = std::min(msg.accounts.size(), kMaxBlockList);
    out.writeU16(static_cast<std::uint16_t>(count));
    for (std::size_t i = 0; i < count; ++i)
        out.writeI64(msg.accounts[i]);
    return out.data();
}

std::optional<BlockList> decodeBlockList(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::BlockList))
        return std::nullopt;
    const std::uint16_t count = in.readU16();
    if (count > kMaxBlockList)
        return std::nullopt;
    BlockList msg;
    msg.accounts.reserve(count);
    for (std::uint16_t i = 0; i < count && in.ok(); ++i)
        msg.accounts.push_back(in.readI64());
    return finish(in, std::move(msg));
}

std::vector<std::uint8_t> encode(const ChatMessage& msg)
{
    BinaryWriter out = begin(MessageType::ChatMessage);
    out.writeU8(static_cast<std::uint8_t>(msg.channel));
    out.writeU32(msg.fromClient);
    out.writeString(msg.from.substr(0, kMaxPlayerNameLength));
    out.writeString(msg.to.substr(0, kMaxPlayerNameLength));
    out.writeU8(msg.team);
    out.writeString(msg.text.substr(0, kMaxChatBytes));
    out.writeBool(msg.filtered);
    return out.data();
}

std::optional<ChatMessage> decodeChatMessage(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::ChatMessage))
        return std::nullopt;
    ChatMessage msg;
    const std::uint8_t channel = in.readU8();
    if (channel > static_cast<std::uint8_t>(ChatChannel::System))
        return std::nullopt;
    msg.channel = static_cast<ChatChannel>(channel);
    msg.fromClient = in.readU32();
    msg.from = in.readString(kMaxPlayerNameLength);
    msg.to = in.readString(kMaxPlayerNameLength);
    msg.team = in.readU8();
    msg.text = in.readString(kMaxChatBytes);
    msg.filtered = in.readBool();
    return finish(in, std::move(msg));
}

namespace {
constexpr const char* kReportCategories[] = {"cheating", "chat", "name", "griefing", "other"};
}

const char* reportCategoryId(ReportCategory category)
{
    const auto i = static_cast<std::size_t>(category);
    return i < std::size(kReportCategories) ? kReportCategories[i] : "other";
}

std::optional<ReportCategory> parseReportCategory(std::string_view id)
{
    for (std::size_t i = 0; i < std::size(kReportCategories); ++i)
        if (id == kReportCategories[i])
            return static_cast<ReportCategory>(i);
    return std::nullopt;
}

std::vector<std::uint8_t> encode(const ReportPlayer& msg)
{
    BinaryWriter out = begin(MessageType::ReportPlayer);
    out.writeString(msg.name.substr(0, kMaxPlayerNameLength * 4));
    out.writeU8(static_cast<std::uint8_t>(msg.category));
    out.writeString(msg.details.substr(0, kMaxReportDetails));
    return out.data();
}

std::optional<ReportPlayer> decodeReportPlayer(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::ReportPlayer))
        return std::nullopt;
    ReportPlayer msg;
    msg.name = in.readString(kMaxPlayerNameLength * 4);
    const std::uint8_t category = in.readU8();
    if (category > static_cast<std::uint8_t>(ReportCategory::Other))
        return std::nullopt;
    msg.category = static_cast<ReportCategory>(category);
    msg.details = in.readString(kMaxReportDetails);
    return finish(in, std::move(msg));
}

} // namespace tg::net
