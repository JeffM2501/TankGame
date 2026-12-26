#pragma once

// Shared simulation constants. Code in sim/ runs on both client (prediction)
// and server (authority), so it must stay free of rendering and platform code.

namespace tg::sim
{

inline constexpr double TICK_RATE = 60.0; // simulation ticks per second
inline constexpr int MAX_PLAYERS_PER_ROOM = 32;

const char* BuildInfo();

} // namespace tg::sim
