#pragma once

// Shared simulation constants. Code in sim/ runs on both client (prediction)
// and server (authority), so it must stay free of rendering and platform code.

namespace tg::sim {

inline constexpr double kTickRate = 60.0; // simulation ticks per second
inline constexpr int kMaxPlayersPerRoom = 32;

const char* buildInfo();

} // namespace tg::sim
