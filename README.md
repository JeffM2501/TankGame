# TankGame

Working codename for a modern multiplayer 3D tank combat game. See [PLAN.md](PLAN.md) for the roadmap and design decisions.

## Requirements
- **Windows:** Visual Studio 2026 (C++ workload), CMake 3.24+, Python 3.
- **Linux:** GCC 13+ or Clang 17+, CMake, Ninja, Python 3, SDL3's [build dependencies](.github/workflows/ci.yml), and `premake5` on PATH or in `tools/bin/linux/`.

All libraries are vendored in `vendor/`. Premake for Windows is in `tools/bin/windows/`.

## Build
```
python tools/bootstrap.py          # builds SDL3 once, then generates build/TankGame.slnx (Windows) or makefiles (Linux)
```
- **Windows:** open `build/TankGame.slnx` in Visual Studio, or run `msbuild build/TankGame.slnx /p:Configuration=Debug /p:Platform=x64`.
- **Linux:** `make -C build config=debug -j$(nproc)`.

Binaries go to `bin/<system>-<config>/`.

## Run
```
server [--port 27650] [--ticks N] [-v]
client [--connect host[:port]] [--name NAME] [--frames N] [-v]
editor file.json ...               # placeholder: validates JSON files
tests                              # doctest unit tests
```

## Layout
| Path | Contents |
|---|---|
| `src/core` | Logging, GUIDs, binary streams, JSON helpers, BLAKE3 content hashes, fixed timestep |
| `src/sim` | Shared simulation (client prediction and server authority) |
| `src/net` | Protocol messages and the ENet wrapper |
| `src/server`, `src/client`, `src/editor` | Applications |
| `tests/` | Unit tests |
| `vendor/` | SDL 3.4.22, ENet 1.3.18, nlohmann/json 3.12.0, GLM 1.0.3, spdlog 1.17.0, doctest 2.5.3, BLAKE3 1.8.9 |
