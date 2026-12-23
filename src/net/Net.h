#pragma once

#include <cstddef>
#include <cstdint>

namespace tg::net {

inline constexpr std::uint16_t kDefaultPort = 27650;
inline constexpr std::uint32_t kProtocolVersion = 11;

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
