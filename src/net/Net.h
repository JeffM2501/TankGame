#pragma once

#include <cstddef>
#include <cstdint>

namespace tg::net {

inline constexpr std::uint16_t kDefaultPort = 27650;
inline constexpr std::uint32_t kProtocolVersion = 19; // 19: manifests list model setups (sidecars)

// ENet channels.
inline constexpr std::uint8_t kChannelReliable = 0;
inline constexpr std::uint8_t kChannelUnreliable = 1;
// Radar updates get their own channel: ENet drops an unreliable packet that
// arrives after a newer one on the same channel, so sharing one with
// snapshots would make them discard each other.
inline constexpr std::uint8_t kChannelRadar = 2;
// Content downloads: reliable, but on their own channel so a large transfer
// doesn't hold up the game's reliable messages behind it.
inline constexpr std::uint8_t kChannelContent = 3;
inline constexpr std::size_t kChannelCount = 4;

// Limits on what the other side may make us hold, enforced by ENet before a
// packet is buffered (its own defaults are 32 MB for each).
// A client's largest message is a ContentRequest for a full manifest (about 8 KB).
inline constexpr std::size_t kMaxClientPacketBytes = 16 * 1024;
inline constexpr std::size_t kMaxClientWaitingBytes = 64 * 1024; // received but not yet deliverable, per client
// A server's largest message is a Welcome with a full manifest.
inline constexpr std::size_t kMaxServerPacketBytes = 2 * 1024 * 1024;
inline constexpr std::size_t kMaxServerWaitingBytes = 4 * 1024 * 1024;
// Connections one IP address may hold at once: enough for a household or a
// few local test clients, too few to fill a server.
inline constexpr std::size_t kDefaultMaxPerAddress = 8;

// Reliable data the server holds for one client that isn't taking it (sent but
// not acknowledged); past this the client is dropped. Downloads wait well
// before it (see ServerRoom), so only a client that has stopped gets there.
inline constexpr std::size_t kMaxClientQueuedBytes = 4 * 1024 * 1024;

// RAII wrapper around enet_initialize / enet_deinitialize.
class EnetLibrary {
public:
    EnetLibrary();
    ~EnetLibrary();
    EnetLibrary(const EnetLibrary&) = delete;
    EnetLibrary& operator=(const EnetLibrary&) = delete;

    [[nodiscard]] bool ok() const { return m_ok; }

private:
    bool m_ok = false;
};

} // namespace tg::net
