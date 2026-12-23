# libsodium (vendored)

- Version: 1.0.23 (https://download.libsodium.org/libsodium/releases/libsodium-1.0.23.tar.gz,
  sha256 7a43b97568d3a6b6dbfe1ccef8f13a7a0a04d8ec06499c0353014d5bfe47adf4); its minisign
  signature checked against the project key
  RWQf6LRCGA9i53mlYecO4IzT51TGPpvWucNSCh1CBM0QTaLn73Y7GFO3.
- Kept: `src/libsodium` (C sources and headers only) as `src/`, and
  `builds/msvc/version.h` as `src/include/sodium/version.h` (the release only
  ships it as a template for autotools). No assembly: the x86-64 `.S` files are left
  out, and the C code picks SSE/AVX paths at run time. Built by premake as a static
  library with the defines of libsodium's own MSVC project (Windows) and build.zig (Linux).
- License: ISC (`LICENSE`).
