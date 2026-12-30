#pragma once

#include <cstddef>
#include <cstdint>

namespace tg::net
{

inline constexpr std::uint16_t DEFAULT_PORT = 27650;
inline constexpr std::uint16_t DEFAULT_WEB_PORT = DEFAULT_PORT + 1; // TCP, for players in browsers
inline constexpr std::uint32_t PROTOCOL_VERSION = 21; // 21: Ready says whether to wait for the player to fire

// ENet channels.
inline constexpr std::uint8_t CHANNEL_RELIABLE = 0;
inline constexpr std::uint8_t CHANNEL_UNRELIABLE = 1;
// Radar updates get their own channel: ENet drops an unreliable packet that
// arrives after a newer one on the same channel, so sharing one with
// snapshots would make them discard each other.
inline constexpr std::uint8_t CHANNEL_RADAR = 2;
// Content downloads: reliable, but on their own channel so a large transfer
// doesn't hold up the game's reliable messages behind it.
inline constexpr std::uint8_t CHANNEL_CONTENT = 3;
inline constexpr std::size_t CHANNEL_COUNT = 4;

// Limits on what the other side may make us hold, enforced by ENet before a
// packet is buffered (its own defaults are 32 MB for each).
// A client's largest message is a ContentRequest for a full manifest (about 8 KB).
inline constexpr std::size_t MAX_CLIENT_PACKET_BYTES = 16 * 1024;
inline constexpr std::size_t MAX_CLIENT_WAITING_BYTES = 64 * 1024; // received but not yet deliverable, per client
// A server's largest message is a Welcome with a full manifest.
inline constexpr std::size_t MAX_SERVER_PACKET_BYTES = 2 * 1024 * 1024;
inline constexpr std::size_t MAX_SERVER_WAITING_BYTES = 4 * 1024 * 1024;
// Connections one IP address may hold at once: enough for a household or a
// few local test clients, too few to fill a server.
inline constexpr std::size_t DEFAULT_MAX_PER_ADDRESS = 8;

// Reliable data the server holds for one client that isn't taking it (sent but
// not acknowledged); past this the client is dropped. Downloads wait well
// before it (see ServerRoom), so only a client that has stopped gets there.
inline constexpr std::size_t MAX_CLIENT_QUEUED_BYTES = 4 * 1024 * 1024;

// RAII wrapper around enet_initialize / enet_deinitialize.
class EnetLibrary
{
public:
    EnetLibrary();
    ~EnetLibrary();
    EnetLibrary(const EnetLibrary&) = delete;
    EnetLibrary& operator=(const EnetLibrary&) = delete;

    [[nodiscard]] bool Ok() const
    {
        return m_ok;
    }

private:
    bool m_ok = false;
};

} // namespace tg::net
