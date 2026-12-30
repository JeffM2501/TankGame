#include "net/Messages.h"

#include "net/Net.h"

#include "core/BinaryStream.h"

#include <algorithm>

namespace tg::net
{

namespace
{

constexpr std::size_t MAX_ID_LENGTH = 32;

BinaryWriter begin(MessageType type)
{
    BinaryWriter out;
    out.WriteU8(static_cast<std::uint8_t>(type));
    return out;
}

bool ReadHeader(BinaryReader& in, MessageType expected)
{
    return in.ReadU8() == static_cast<std::uint8_t>(expected) && in.Ok();
}

template <class T>
std::optional<T> Finish(const BinaryReader& in, T&& value)
{
    if (!in.Ok() || !in.AtEnd())
    {
        return std::nullopt;
    }
    return std::forward<T>(value);
}

void WriteLoadout(BinaryWriter& out, const WireLoadout& l)
{
    out.WriteString(l.chassis);
    out.WriteString(l.main);
    out.WriteString(l.alt);
    out.WriteU8(static_cast<std::uint8_t>(std::min(l.passives.size(), std::size_t{255})));
    for (const std::string& p : l.passives)
    {
        out.WriteString(p);
    }
    out.WriteString(l.active);
}

bool ReadLoadout(BinaryReader& in, WireLoadout& l)
{
    l.chassis = in.ReadString(MAX_ID_LENGTH);
    l.main = in.ReadString(MAX_ID_LENGTH);
    l.alt = in.ReadString(MAX_ID_LENGTH);
    const std::uint8_t count = in.ReadU8();
    if (count > MAX_PASSIVES)
    {
        return false;
    }
    l.passives.resize(count);
    for (std::string& p : l.passives)
    {
        p = in.ReadString(MAX_ID_LENGTH);
    }
    l.active = in.ReadString(MAX_ID_LENGTH);
    return in.Ok();
}

} // namespace

std::optional<MessageType> PeekType(std::span<const std::uint8_t> packet)
{
    if (packet.empty())
    {
        return std::nullopt;
    }
    return static_cast<MessageType>(packet[0]);
}

std::vector<std::uint8_t> Encode(const Hello& msg)
{
    BinaryWriter out = begin(MessageType::HELLO);
    out.WriteU32(msg.protocolVersion);
    out.WriteString(msg.playerName);
    WriteLoadout(out, msg.loadout);
    out.WriteString(msg.room.substr(0, MAX_ROOM_NAME_LENGTH));
    const std::size_t ticketBytes = std::min(msg.ticket.size(), MAX_HELLO_TICKET_BYTES);
    out.WriteU16(static_cast<std::uint16_t>(ticketBytes));
    out.WriteBytes(std::span(msg.ticket).first(ticketBytes));
    return out.GetData();
}

std::vector<std::uint8_t> Encode(const Welcome& msg)
{
    BinaryWriter out = begin(MessageType::WELCOME);
    out.WriteU32(msg.clientId);
    out.WriteU16(msg.tickRate);
    out.WriteU8(msg.snapshotInterval);
    out.WriteString(msg.mapName);
    out.WriteBytes(msg.contentHash.bytes);
    out.WriteVarU64(msg.manifest.size());
    for (const ManifestEntry& e : msg.manifest)
    {
        out.WriteU8(static_cast<std::uint8_t>(e.kind));
        out.WriteString(e.name);
        out.WriteU64(e.size);
        out.WriteBytes(e.hash.bytes);
    }
    out.WriteU8(msg.teams);
    out.WriteBool(msg.friendlyFire);
    out.WriteU8(msg.mode);
    out.WriteU16(msg.scoreLimit);
    out.WriteF32(msg.timeLimit);
    out.WriteVarU64(msg.weapons.size());
    for (const WeaponOverride& w : msg.weapons)
    {
        out.WriteString(w.weapon);
        out.WriteString(w.field);
        out.WriteF32(w.value);
    }
    return out.GetData();
}

std::vector<std::uint8_t> Encode(const ContentRequest& msg)
{
    BinaryWriter out = begin(MessageType::CONTENT_REQUEST);
    out.WriteVarU64(msg.entries.size());
    for (const std::uint16_t e : msg.entries)
    {
        out.WriteU16(e);
    }
    return out.GetData();
}

std::vector<std::uint8_t> Encode(const ContentChunk& msg)
{
    BinaryWriter out = begin(MessageType::CONTENT_CHUNK);
    out.WriteU16(msg.entry);
    out.WriteVarU64(msg.offset);
    out.WriteVarU64(msg.data.size());
    out.WriteBytes(msg.data);
    return out.GetData();
}

std::vector<std::uint8_t> Encode(const Ready& msg)
{
    BinaryWriter out = begin(MessageType::READY);
    out.WriteBool(msg.waitToSpawn);
    return out.GetData();
}

std::vector<std::uint8_t> Encode(const Joined& msg)
{
    BinaryWriter out = begin(MessageType::JOINED);
    out.WriteU32(msg.tankId);
    out.WriteU32(msg.serverTick);
    return out.GetData();
}

std::optional<ContentRequest> DecodeContentRequest(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::CONTENT_REQUEST))
    {
        return std::nullopt;
    }
    const std::uint64_t count = in.ReadVarU64();
    if (!in.Ok() || count > MAX_MANIFEST_ENTRIES)
    {
        return std::nullopt;
    }
    ContentRequest msg;
    msg.entries.resize(static_cast<std::size_t>(count));
    for (std::uint16_t& e : msg.entries)
    {
        e = in.ReadU16();
    }
    return Finish(in, std::move(msg));
}

std::optional<ContentChunk> DecodeContentChunk(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::CONTENT_CHUNK))
    {
        return std::nullopt;
    }
    ContentChunk msg;
    msg.entry = in.ReadU16();
    msg.offset = in.ReadVarU64();
    const std::uint64_t size = in.ReadVarU64();
    if (!in.Ok() || size > CONTENT_CHUNK_BYTES || size > in.Remaining())
    {
        return std::nullopt;
    }
    msg.data.resize(static_cast<std::size_t>(size));
    in.ReadBytes(msg.data);
    return Finish(in, std::move(msg));
}

std::optional<Ready> DecodeReady(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::READY))
    {
        return std::nullopt;
    }
    Ready msg;
    msg.waitToSpawn = in.ReadBool();
    return Finish(in, std::move(msg));
}

std::optional<Joined> DecodeJoined(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::JOINED))
    {
        return std::nullopt;
    }
    Joined msg;
    msg.tankId = in.ReadU32();
    msg.serverTick = in.ReadU32();
    return Finish(in, std::move(msg));
}

std::vector<std::uint8_t> Encode(const HudMessage& msg)
{
    BinaryWriter out = begin(MessageType::HUD_MESSAGE);
    out.WriteString(msg.text.substr(0, MAX_HUD_MESSAGE_LENGTH));
    return out.GetData();
}

std::optional<HudMessage> DecodeHudMessage(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::HUD_MESSAGE))
    {
        return std::nullopt;
    }
    HudMessage msg;
    msg.text = in.ReadString(MAX_HUD_MESSAGE_LENGTH);
    return Finish(in, std::move(msg));
}

std::vector<std::uint8_t> Encode(const RoomListRequest& msg)
{
    BinaryWriter out = begin(MessageType::ROOM_LIST_REQUEST);
    out.WriteBool(msg.subscribe);
    return out.GetData();
}

std::optional<RoomListRequest> DecodeRoomListRequest(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::ROOM_LIST_REQUEST))
    {
        return std::nullopt;
    }
    RoomListRequest msg;
    msg.subscribe = in.ReadBool();
    return Finish(in, std::move(msg));
}

std::vector<std::uint8_t> Encode(const RoomList& msg)
{
    BinaryWriter out = begin(MessageType::ROOM_LIST);
    out.WriteU32(msg.yourRoom);
    const std::size_t count = std::min(msg.rooms.size(), MAX_ROOMS);
    out.WriteVarU64(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        const RoomInfo& r = msg.rooms[i];
        out.WriteU32(r.id);
        out.WriteString(r.name.substr(0, MAX_ROOM_NAME_LENGTH));
        out.WriteString(r.mapName.substr(0, MAX_ROOM_NAME_LENGTH * 2));
        out.WriteU8(r.mode);
        out.WriteU8(r.teams);
        out.WriteU8(r.players);
        out.WriteU8(r.bots);
        out.WriteU8(r.maxPlayers);
        out.WriteU16(r.scoreLimit);
        out.WriteF32(r.timeLimit);
        out.WriteF32(r.elapsed);
        out.WriteU8(static_cast<std::uint8_t>((r.intermission ? 1 : 0) | (r.permanent ? 2 : 0)));
        const std::size_t scores = std::min<std::size_t>(r.scores.size(), 4);
        out.WriteU8(static_cast<std::uint8_t>(scores));
        for (std::size_t s = 0; s < scores; ++s)
        {
            out.WriteVarI64(r.scores[s]);
        }
    }
    const PlayerRoomOffer& o = msg.offer;
    out.WriteBool(o.enabled);
    const auto writeNames = [&](const std::vector<std::string>& names)
    {
        const std::size_t n = std::min(names.size(), MAX_OFFERED_ITEMS);
        out.WriteU8(static_cast<std::uint8_t>(n));
        for (std::size_t i = 0; i < n; ++i)
        {
            out.WriteString(names[i].substr(0, MAX_SCRIPT_NAME_LENGTH));
        }
    };
    writeNames(o.maps);
    const std::size_t modes = std::min(o.modes.size(), MAX_OFFERED_ITEMS);
    out.WriteU8(static_cast<std::uint8_t>(modes));
    for (std::size_t i = 0; i < modes; ++i)
    {
        out.WriteU8(o.modes[i]);
    }
    writeNames(o.scripts);
    out.WriteU8(o.maxBots);
    out.WriteU16(o.maxScoreLimit);
    out.WriteF32(o.maxTimeLimit);
    return out.GetData();
}

std::optional<RoomList> DecodeRoomList(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::ROOM_LIST))
    {
        return std::nullopt;
    }
    RoomList msg;
    msg.yourRoom = in.ReadU32();
    const std::uint64_t count = in.ReadVarU64();
    if (count > MAX_ROOMS)
    {
        return std::nullopt;
    }
    for (std::uint64_t i = 0; i < count && in.Ok(); ++i)
    {
        RoomInfo r;
        r.id = in.ReadU32();
        r.name = in.ReadString(MAX_ROOM_NAME_LENGTH);
        r.mapName = in.ReadString(MAX_ROOM_NAME_LENGTH * 2);
        r.mode = in.ReadU8();
        r.teams = in.ReadU8();
        r.players = in.ReadU8();
        r.bots = in.ReadU8();
        r.maxPlayers = in.ReadU8();
        r.scoreLimit = in.ReadU16();
        r.timeLimit = in.ReadF32();
        r.elapsed = in.ReadF32();
        const std::uint8_t flags = in.ReadU8();
        r.intermission = (flags & 1) != 0;
        r.permanent = (flags & 2) != 0;
        const std::uint8_t scores = in.ReadU8();
        if (scores > 4)
        {
            return std::nullopt;
        }
        for (std::uint8_t s = 0; s < scores; ++s)
        {
            r.scores.push_back(static_cast<std::int32_t>(in.ReadVarI64()));
        }
        msg.rooms.push_back(std::move(r));
    }
    PlayerRoomOffer& o = msg.offer;
    o.enabled = in.ReadBool();
    const auto readNames = [&](std::vector<std::string>& names)
    {
        const std::uint8_t n = in.ReadU8();
        if (n > MAX_OFFERED_ITEMS)
        {
            return false;
        }
        for (std::uint8_t i = 0; i < n && in.Ok(); ++i)
        {
            names.push_back(in.ReadString(MAX_SCRIPT_NAME_LENGTH));
        }
        return true;
    };
    if (!readNames(o.maps))
    {
        return std::nullopt;
    }
    const std::uint8_t modes = in.ReadU8();
    if (modes > MAX_OFFERED_ITEMS)
    {
        return std::nullopt;
    }
    for (std::uint8_t i = 0; i < modes; ++i)
    {
        o.modes.push_back(in.ReadU8());
    }
    if (!readNames(o.scripts))
    {
        return std::nullopt;
    }
    o.maxBots = in.ReadU8();
    o.maxScoreLimit = in.ReadU16();
    o.maxTimeLimit = in.ReadF32();
    return Finish(in, std::move(msg));
}

std::vector<std::uint8_t> Encode(const JoinRoom& msg)
{
    BinaryWriter out = begin(MessageType::JOIN_ROOM);
    out.WriteU32(msg.roomId);
    return out.GetData();
}

std::optional<JoinRoom> DecodeJoinRoom(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::JOIN_ROOM))
    {
        return std::nullopt;
    }
    JoinRoom msg;
    msg.roomId = in.ReadU32();
    return Finish(in, std::move(msg));
}

std::vector<std::uint8_t> Encode(const LeaveRoom&)
{
    return begin(MessageType::LEAVE_ROOM).GetData();
}

std::optional<LeaveRoom> DecodeLeaveRoom(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::LEAVE_ROOM))
    {
        return std::nullopt;
    }
    return Finish(in, LeaveRoom{});
}

std::vector<std::uint8_t> Encode(const RoomResult& msg)
{
    BinaryWriter out = begin(MessageType::ROOM_RESULT);
    out.WriteU8(static_cast<std::uint8_t>(msg.status));
    out.WriteU32(msg.roomId);
    out.WriteString(msg.reason.substr(0, MAX_HUD_MESSAGE_LENGTH));
    return out.GetData();
}

std::optional<RoomResult> DecodeRoomResult(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::ROOM_RESULT))
    {
        return std::nullopt;
    }
    RoomResult msg;
    const std::uint8_t status = in.ReadU8();
    if (status > 1)
    {
        return std::nullopt;
    }
    msg.status = static_cast<RoomResult::Status>(status);
    msg.roomId = in.ReadU32();
    msg.reason = in.ReadString(MAX_HUD_MESSAGE_LENGTH);
    return Finish(in, std::move(msg));
}

std::vector<std::uint8_t> Encode(const CreateRoom& msg)
{
    BinaryWriter out = begin(MessageType::CREATE_ROOM);
    out.WriteString(msg.name.substr(0, MAX_ROOM_NAME_LENGTH));
    out.WriteString(msg.map.substr(0, MAX_SCRIPT_NAME_LENGTH));
    out.WriteU8(msg.mode);
    out.WriteU8(msg.teams);
    out.WriteBool(msg.friendlyFire);
    out.WriteI32(msg.scoreLimit);
    out.WriteF32(msg.timeLimit);
    out.WriteU8(msg.bots);
    out.WriteU8(msg.botSkill);
    const std::size_t scripts = std::min(msg.scripts.size(), MAX_ROOM_SCRIPTS);
    out.WriteU8(static_cast<std::uint8_t>(scripts));
    for (std::size_t i = 0; i < scripts; ++i)
    {
        out.WriteString(msg.scripts[i].substr(0, MAX_SCRIPT_NAME_LENGTH));
    }
    return out.GetData();
}

std::optional<CreateRoom> DecodeCreateRoom(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::CREATE_ROOM))
    {
        return std::nullopt;
    }
    CreateRoom msg;
    msg.name = in.ReadString(MAX_ROOM_NAME_LENGTH);
    msg.map = in.ReadString(MAX_SCRIPT_NAME_LENGTH);
    msg.mode = in.ReadU8();
    msg.teams = in.ReadU8();
    msg.friendlyFire = in.ReadBool();
    msg.scoreLimit = in.ReadI32();
    msg.timeLimit = in.ReadF32();
    msg.bots = in.ReadU8();
    msg.botSkill = in.ReadU8();
    const std::uint8_t scripts = in.ReadU8();
    if (scripts > MAX_ROOM_SCRIPTS)
    {
        return std::nullopt;
    }
    for (std::uint8_t i = 0; i < scripts; ++i)
    {
        msg.scripts.push_back(in.ReadString(MAX_SCRIPT_NAME_LENGTH));
    }
    return Finish(in, std::move(msg));
}

std::vector<std::uint8_t> Encode(const Reject& msg)
{
    BinaryWriter out = begin(MessageType::REJECT);
    out.WriteString(msg.reason);
    return out.GetData();
}

std::vector<std::uint8_t> Encode(const InputMessage& msg)
{
    BinaryWriter out = begin(MessageType::INPUT);
    out.WriteU32(msg.ackSnapshotTick);
    out.WriteU32(msg.viewTick);
    out.WriteU32(msg.firstSeq);
    out.WriteU8(static_cast<std::uint8_t>(msg.frames.size()));
    for (const InputFrame& f : msg.frames)
    {
        out.WriteInt(f.forward);
        out.WriteInt(f.turn);
        out.WriteF32(f.aimYaw);
        out.WriteF32(f.aimPitch);
        out.WriteU8(f.buttons);
    }
    return out.GetData();
}

std::vector<std::uint8_t> Encode(const LoadoutRequest& msg)
{
    BinaryWriter out = begin(MessageType::LOADOUT_REQUEST);
    WriteLoadout(out, msg.loadout);
    return out.GetData();
}

std::vector<std::uint8_t> Encode(const LoadoutResult& msg)
{
    BinaryWriter out = begin(MessageType::LOADOUT_RESULT);
    out.WriteU8(static_cast<std::uint8_t>(msg.status));
    out.WriteString(msg.reason);
    return out.GetData();
}

std::optional<LoadoutRequest> DecodeLoadoutRequest(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::LOADOUT_REQUEST))
    {
        return std::nullopt;
    }
    LoadoutRequest msg;
    if (!ReadLoadout(in, msg.loadout))
    {
        return std::nullopt;
    }
    return Finish(in, std::move(msg));
}

std::vector<std::uint8_t> Encode(const RadarUpdate& msg)
{
    BinaryWriter out = begin(MessageType::RADAR_UPDATE);
    out.WriteU32(msg.tick);
    out.WriteBool(msg.jammed);
    const std::size_t count = std::min(msg.contacts.size(), MAX_RADAR_CONTACTS);
    out.WriteVarU64(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        const RadarContact& c = msg.contacts[i];
        out.WriteVarU64(c.id);
        out.WriteU16(static_cast<std::uint16_t>(c.x));
        out.WriteU16(static_cast<std::uint16_t>(c.z));
        out.WriteU8(c.heading);
        out.WriteU8(c.flags);
    }
    return out.GetData();
}

std::optional<RadarUpdate> DecodeRadarUpdate(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::RADAR_UPDATE))
    {
        return std::nullopt;
    }
    RadarUpdate msg;
    msg.tick = in.ReadU32();
    msg.jammed = in.ReadBool();
    const std::uint64_t count = in.ReadVarU64();
    if (!in.Ok() || count > MAX_RADAR_CONTACTS)
    {
        return std::nullopt;
    }
    msg.contacts.resize(static_cast<std::size_t>(count));
    for (RadarContact& c : msg.contacts)
    {
        c.id = static_cast<std::uint32_t>(in.ReadVarU64());
        c.x = static_cast<std::int16_t>(in.ReadU16());
        c.z = static_cast<std::int16_t>(in.ReadU16());
        c.heading = in.ReadU8();
        c.flags = in.ReadU8();
    }
    return Finish(in, std::move(msg));
}

std::optional<LoadoutResult> DecodeLoadoutResult(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::LOADOUT_RESULT))
    {
        return std::nullopt;
    }
    LoadoutResult msg;
    const std::uint8_t status = in.ReadU8();
    if (status > static_cast<std::uint8_t>(LoadoutResult::Status::REFUSED))
    {
        return std::nullopt;
    }
    msg.status = static_cast<LoadoutResult::Status>(status);
    msg.reason = in.ReadString(512);
    return Finish(in, std::move(msg));
}

std::optional<Hello> DecodeHello(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::HELLO))
    {
        return std::nullopt;
    }
    Hello msg;
    msg.protocolVersion = in.ReadU32();
    msg.playerName = in.ReadString(MAX_PLAYER_NAME_LENGTH);
    if (!ReadLoadout(in, msg.loadout))
    {
        return std::nullopt;
    }
    // Older clients send no room; they still learn the protocol doesn't match.
    if (!in.AtEnd())
    {
        msg.room = in.ReadString(MAX_ROOM_NAME_LENGTH);
    }
    if (!in.AtEnd())
    {
        const std::size_t ticketBytes = in.ReadU16();
        if (ticketBytes > MAX_HELLO_TICKET_BYTES || ticketBytes > in.Remaining())
        {
            return std::nullopt;
        }
        msg.ticket.resize(ticketBytes);
        in.ReadBytes(msg.ticket);
    }
    return Finish(in, std::move(msg));
}

std::optional<Welcome> DecodeWelcome(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::WELCOME))
    {
        return std::nullopt;
    }
    Welcome msg;
    msg.clientId = in.ReadU32();
    msg.tickRate = in.ReadU16();
    msg.snapshotInterval = in.ReadU8();
    msg.mapName = in.ReadString(256);
    in.ReadBytes(msg.contentHash.bytes);
    const std::uint64_t entries = in.ReadVarU64();
    if (!in.Ok() || entries > MAX_MANIFEST_ENTRIES)
    {
        return std::nullopt;
    }
    msg.manifest.resize(static_cast<std::size_t>(entries));
    for (ManifestEntry& e : msg.manifest)
    {
        const std::uint8_t kind = in.ReadU8();
        if (kind > static_cast<std::uint8_t>(ManifestEntry::Kind::MODEL_SETUP))
        {
            return std::nullopt;
        }
        e.kind = static_cast<ManifestEntry::Kind>(kind);
        e.name = in.ReadString(256);
        e.size = in.ReadU64();
        in.ReadBytes(e.hash.bytes);
        if (!in.Ok())
        {
            return std::nullopt;
        }
    }
    msg.teams = in.ReadU8();
    msg.friendlyFire = in.ReadBool();
    msg.mode = in.ReadU8();
    msg.scoreLimit = in.ReadU16();
    msg.timeLimit = in.ReadF32();
    const std::uint64_t weapons = in.ReadVarU64();
    if (!in.Ok() || weapons > MAX_WEAPON_OVERRIDES)
    {
        return std::nullopt;
    }
    msg.weapons.resize(static_cast<std::size_t>(weapons));
    for (WeaponOverride& w : msg.weapons)
    {
        w.weapon = in.ReadString(MAX_ID_LENGTH);
        w.field = in.ReadString(MAX_ID_LENGTH);
        w.value = in.ReadF32();
        if (!in.Ok())
        {
            return std::nullopt;
        }
    }
    return Finish(in, std::move(msg));
}

std::optional<Reject> DecodeReject(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::REJECT))
    {
        return std::nullopt;
    }
    Reject msg;
    msg.reason = in.ReadString(512);
    return Finish(in, std::move(msg));
}

std::optional<InputMessage> DecodeInput(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::INPUT))
    {
        return std::nullopt;
    }
    InputMessage msg;
    msg.ackSnapshotTick = in.ReadU32();
    msg.viewTick = in.ReadU32();
    msg.firstSeq = in.ReadU32();
    const std::uint8_t count = in.ReadU8();
    if (count > MAX_INPUT_FRAMES_PER_MESSAGE)
    {
        return std::nullopt;
    }
    msg.frames.resize(count);
    for (InputFrame& f : msg.frames)
    {
        f.forward = in.ReadInt<std::int8_t>();
        f.turn = in.ReadInt<std::int8_t>();
        f.aimYaw = in.ReadF32();
        f.aimPitch = in.ReadF32();
        f.buttons = in.ReadU8();
    }
    return Finish(in, std::move(msg));
}

std::vector<std::uint8_t> Encode(const ChatSend& msg)
{
    BinaryWriter out = begin(MessageType::CHAT_SEND);
    out.WriteU8(static_cast<std::uint8_t>(msg.channel));
    out.WriteString(msg.to.substr(0, MAX_PLAYER_NAME_LENGTH));
    out.WriteString(msg.text.substr(0, MAX_CHAT_BYTES));
    return out.GetData();
}

std::optional<ChatSend> DecodeChatSend(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::CHAT_SEND))
    {
        return std::nullopt;
    }
    ChatSend msg;
    const std::uint8_t channel = in.ReadU8();
    if (channel > static_cast<std::uint8_t>(ChatChannel::DIRECT))
    {
        return std::nullopt; // clients can't send system lines
    }
    msg.channel = static_cast<ChatChannel>(channel);
    msg.to = in.ReadString(MAX_PLAYER_NAME_LENGTH);
    msg.text = in.ReadString(MAX_CHAT_BYTES);
    return Finish(in, std::move(msg));
}

std::vector<std::uint8_t> Encode(const BlockList& msg)
{
    BinaryWriter out = begin(MessageType::BLOCK_LIST);
    const std::size_t count = std::min(msg.accounts.size(), MAX_BLOCK_LIST);
    out.WriteU16(static_cast<std::uint16_t>(count));
    for (std::size_t i = 0; i < count; ++i)
    {
        out.WriteI64(msg.accounts[i]);
    }
    return out.GetData();
}

std::optional<BlockList> DecodeBlockList(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::BLOCK_LIST))
    {
        return std::nullopt;
    }
    const std::uint16_t count = in.ReadU16();
    if (count > MAX_BLOCK_LIST)
    {
        return std::nullopt;
    }
    BlockList msg;
    msg.accounts.reserve(count);
    for (std::uint16_t i = 0; i < count && in.Ok(); ++i)
    {
        msg.accounts.push_back(in.ReadI64());
    }
    return Finish(in, std::move(msg));
}

std::vector<std::uint8_t> Encode(const ChatMessage& msg)
{
    BinaryWriter out = begin(MessageType::CHAT_MESSAGE);
    out.WriteU8(static_cast<std::uint8_t>(msg.channel));
    out.WriteU32(msg.fromClient);
    out.WriteString(msg.from.substr(0, MAX_PLAYER_NAME_LENGTH));
    out.WriteString(msg.to.substr(0, MAX_PLAYER_NAME_LENGTH));
    out.WriteU8(msg.team);
    out.WriteString(msg.text.substr(0, MAX_CHAT_BYTES));
    out.WriteBool(msg.filtered);
    return out.GetData();
}

std::optional<ChatMessage> DecodeChatMessage(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::CHAT_MESSAGE))
    {
        return std::nullopt;
    }
    ChatMessage msg;
    const std::uint8_t channel = in.ReadU8();
    if (channel > static_cast<std::uint8_t>(ChatChannel::SYSTEM))
    {
        return std::nullopt;
    }
    msg.channel = static_cast<ChatChannel>(channel);
    msg.fromClient = in.ReadU32();
    msg.from = in.ReadString(MAX_PLAYER_NAME_LENGTH);
    msg.to = in.ReadString(MAX_PLAYER_NAME_LENGTH);
    msg.team = in.ReadU8();
    msg.text = in.ReadString(MAX_CHAT_BYTES);
    msg.filtered = in.ReadBool();
    return Finish(in, std::move(msg));
}

namespace
{
constexpr const char* REPORT_CATEGORIES[] = {"cheating", "chat", "name", "griefing", "other"};
}

const char* ReportCategoryId(ReportCategory category)
{
    const auto i = static_cast<std::size_t>(category);
    return i < std::size(REPORT_CATEGORIES) ? REPORT_CATEGORIES[i] : "other";
}

std::optional<ReportCategory> ParseReportCategory(std::string_view id)
{
    for (std::size_t i = 0; i < std::size(REPORT_CATEGORIES); ++i)
    {
        if (id == REPORT_CATEGORIES[i])
        {
            return static_cast<ReportCategory>(i);
        }
    }
    return std::nullopt;
}

std::vector<std::uint8_t> Encode(const ReportPlayer& msg)
{
    BinaryWriter out = begin(MessageType::REPORT_PLAYER);
    out.WriteString(msg.name.substr(0, MAX_PLAYER_NAME_LENGTH * 4));
    out.WriteU8(static_cast<std::uint8_t>(msg.category));
    out.WriteString(msg.details.substr(0, MAX_REPORT_DETAILS));
    return out.GetData();
}

std::optional<ReportPlayer> DecodeReportPlayer(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!ReadHeader(in, MessageType::REPORT_PLAYER))
    {
        return std::nullopt;
    }
    ReportPlayer msg;
    msg.name = in.ReadString(MAX_PLAYER_NAME_LENGTH * 4);
    const std::uint8_t category = in.ReadU8();
    if (category > static_cast<std::uint8_t>(ReportCategory::OTHER))
    {
        return std::nullopt;
    }
    msg.category = static_cast<ReportCategory>(category);
    msg.details = in.ReadString(MAX_REPORT_DETAILS);
    return Finish(in, std::move(msg));
}

std::uint8_t ChannelFor(std::span<const std::uint8_t> bytes, bool reliable)
{
    if (reliable)
    {
        return PeekType(bytes) == MessageType::CONTENT_CHUNK ? CHANNEL_CONTENT : CHANNEL_RELIABLE;
    }
    if (PeekType(bytes) == MessageType::RADAR_UPDATE)
    {
        return CHANNEL_RADAR;
    }
    return CHANNEL_UNRELIABLE;
}

} // namespace tg::net
