#pragma once

// Mbed TLS set-up shared by everything in the game that uses TLS (HTTPS to
// the central service, the friends WebSocket). The build turns on Mbed TLS
// threading; on Windows its locks are ours (Win32 SRW locks and condition
// variables) and must be installed before any other Mbed TLS call.

namespace tg::online {

// Safe to call many times, from any thread: the first call does the work.
void initTls();

} // namespace tg::online
