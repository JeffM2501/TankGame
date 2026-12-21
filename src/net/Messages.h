#pragma once

// Wire messages. Every packet starts with a one-byte MessageType.
// Phase 0 only has the connection handshake; gameplay messages come in Phase 2.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tg::net {

enum class MessageType : std::uint8_t {
    Hello = 1,   // client -> server, first message after connecting
    Welcome = 2, // server -> client, handshake accepted
};

struct Hello {
    std::uint32_t protocolVersion = 0;
    std::string playerName;
};

struct Welcome {
    std::uint32_t clientId = 0;
    std::uint16_t tickRate = 0;
};

inline constexpr std::size_t kMaxPlayerNameLength = 32;

std::optional<MessageType> peekType(std::span<const std::uint8_t> packet);

std::vector<std::uint8_t> encode(const Hello& msg);
std::vector<std::uint8_t> encode(const Welcome& msg);

// Return nullopt if the packet is the wrong type, truncated, or has trailing bytes.
std::optional<Hello> decodeHello(std::span<const std::uint8_t> packet);
std::optional<Welcome> decodeWelcome(std::span<const std::uint8_t> packet);

} // namespace tg::net
