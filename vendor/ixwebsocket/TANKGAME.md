# IXWebSocket (vendored)

- Version: 13.0.0 (https://github.com/machinezone/IXWebSocket/archive/refs/tags/v13.0.0.tar.gz,
  sha256 39620f5b7f85f806e8189cffde9c3ffbb37f8374fccf57d3e5aaced929690ea3).
- Kept: `ixwebsocket/*.cpp` and `*.h` without the Apple and OpenSSL TLS back ends.
  `IXWebSocketCodecConfig.h` is written by hand (its CMake template, with zlib off).
- Built by premake with `IXWEBSOCKET_USE_TLS` and `IXWEBSOCKET_USE_MBED_TLS`, against
  `vendor/mbedtls`; no zlib, so the game never asks for compressed responses.
- On Windows it reads the trusted certificates from the system store; on Linux the game passes
  the system's CA bundle file (`online/CentralClient.cpp`).
- Local change: `WebSocket::setBlockingSend` (in `IXWebSocket.h`, `IXWebSocket.cpp` and
  `IXWebSocketTransport.h`, marked "TankGame"). A server's sends otherwise wait for the client to
  take them, which would let one slow browser stop the game server (`online/WebServerTransport.cpp`).
- License: BSD-3-Clause (`LICENSE.txt`).
