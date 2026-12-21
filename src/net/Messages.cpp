#include "net/Messages.h"

#include "core/BinaryStream.h"

namespace tg::net {

namespace {

bool readHeader(BinaryReader& in, MessageType expected)
{
    return in.readU8() == static_cast<std::uint8_t>(expected) && in.ok();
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
    BinaryWriter out;
    out.writeU8(static_cast<std::uint8_t>(MessageType::Hello));
    out.writeU32(msg.protocolVersion);
    out.writeString(msg.playerName);
    return out.data();
}

std::vector<std::uint8_t> encode(const Welcome& msg)
{
    BinaryWriter out;
    out.writeU8(static_cast<std::uint8_t>(MessageType::Welcome));
    out.writeU32(msg.clientId);
    out.writeU16(msg.tickRate);
    return out.data();
}

std::optional<Hello> decodeHello(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::Hello))
        return std::nullopt;
    Hello msg;
    msg.protocolVersion = in.readU32();
    msg.playerName = in.readString(kMaxPlayerNameLength);
    if (!in.ok() || !in.atEnd())
        return std::nullopt;
    return msg;
}

std::optional<Welcome> decodeWelcome(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (!readHeader(in, MessageType::Welcome))
        return std::nullopt;
    Welcome msg;
    msg.clientId = in.readU32();
    msg.tickRate = in.readU16();
    if (!in.ok() || !in.atEnd())
        return std::nullopt;
    return msg;
}

} // namespace tg::net
