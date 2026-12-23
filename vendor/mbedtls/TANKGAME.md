# Mbed TLS (vendored)

- Version: 4.3.0 (https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.3.0/mbedtls-4.3.0.tar.bz2,
  sha256 1c87cba094cb40f097ebe0eba440a74939b71dab4e1d0d566bc90749ff381d18, matching the release's
  `mbedtls-4.3.0-sha256sum.txt`).
- Kept: `include/`, `library/`, and from `tf-psa-crypto/` the `include/`, `core/`, `dispatch/`,
  `extras/`, `platform/`, `utilities/` and `drivers/` (builtin, everest, p256-m, pqcp; of pqcp's
  `mldsa-native` only `mldsa/`), C sources and headers only. The release already holds the
  generated files (driver wrappers, config checks, `error.c`, `version_features.c`,
  `ssl_debug_helpers_generated.c`), so no Python step is needed. Built by premake from the
  source lists of its CMake files, with the default configuration.
- Threading: changed from the default. `tf-psa-crypto/include/psa/crypto_config.h` turns on
  `MBEDTLS_THREADING_C`, with `MBEDTLS_THREADING_PTHREAD` on Linux and `MBEDTLS_THREADING_ALT` on
  Windows, whose types are in our `tf-psa-crypto/include/mbedtls/threading_alt.h` (not part of the
  release) and whose functions (Win32 SRW locks and condition variables) `tg::online::initTls()`
  installs before the first TLS use. The friends WebSocket runs on its own thread beside the
  HTTPS worker.
- License: Apache-2.0 OR GPL-2.0-or-later (`LICENSE`), used under Apache-2.0.
