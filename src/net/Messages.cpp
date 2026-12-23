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
        if (kind > static_cast<std::uint8_t>(ManifestEntry::Kind::Model))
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

} // namespace tg::net
