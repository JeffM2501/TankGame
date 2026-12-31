#pragma once

namespace tg
{

inline constexpr const char* GAME_NAME = "TankGame"; // working codename
inline constexpr const char* VERSION_STRING = "0.0.1";

// The master server (account service) a client uses unless --central or its
// settings name another. Debug builds have none, so development stays local.
#ifdef NDEBUG
inline constexpr const char* DEFAULT_CENTRAL_URL = "https://tanks.realmsofslop.com";
#else
inline constexpr const char* DEFAULT_CENTRAL_URL = "";
#endif

} // namespace tg
