# Tank Game — Implementation Plan

Source: "BZFlag Remake — Game Design Document" (Google Doc). This plan assumes a clean-room build from an empty repo, as the GDD describes.

## 1. Proposed tech stack (pending answers in §4)

| Area | Choice | Notes |
|---|---|---|
| Language | C++20 | Client and server share the same simulation code |
| Build | Premake5, all third-party code vendored under `vendor/` | Emscripten toolchain for the web target |
| Window/input/platform | SDL3 | Works on desktop and under Emscripten |
| GPU | **SDL_GPU only** (Vulkan / D3D12 / Metal), behind a thin renderer layer. Shaders written in HLSL and cross-compiled with SDL_shadercross | **Decided.** The web build waits for SDL's WebGPU backend (libsdl-org/SDL#10768). Web is a minority platform |
| UI | RmlUi with a custom render interface on the RHI | |
| Desktop transport | ENet (UDP, reliable + unreliable channels) | |
| Web transport | WebSockets (server: e.g. uWebSockets / IXWebSocket; client: Emscripten WebSocket API) | One transport interface, two implementations |
| Physics/collision | **Decided:** custom arcade kinematic controller (instant accel/turn, wall sliding, simple jumps). Jolt not needed for the MVP | Must run on the server and be repeatable for prediction and rewind |
| Data | JSON (nlohmann/json or simdjson) → custom binary for the network | |
| Models | glTF 2.0 (cgltf) | Collision volumes stored as glTF extras or sidecar data |
| Hashing | BLAKE3 or SHA-256 | Content-addressed asset cache |
| Misc | glm, spdlog, stb_image, doctest | |

### Repository layout
```
premake5.lua
vendor/            third-party, vendored
src/core/          math, logging, GUID, serialization, hashing, jobs
src/sim/           shared game simulation (movement, collision, weapons, components)
src/script/        node-graph runtime (server) + graph format
src/net/           protocol, transports (ENet/WebSocket), snapshot/delta encoding
src/server/        room manager, lobby, auth verification, chat routing
src/client/        game client, prediction/interpolation, input
src/render/        RHI + PBR renderer, shadows
src/ui/            RmlUi integration, HUD, menus
src/editor/        map editor, model inspector, node-graph editor
tools/             map compiler (JSON→binary), asset packer
data/              default maps, models, scripts, UI
```

## 2. Phased roadmap

Each phase ends with something playable or testable.

**Phase 0 — Foundations** ✅ done (Windows verified; Linux verified under WSL2 Ubuntu 24.04)
- Premake workspace with targets for client, server, editor, tools and tests. Win/Linux/macOS desktop plus an Emscripten config.
- Vendor the libraries. CI builds all targets.
- Core library: GUIDs, logging, binary read/write streams, JSON helpers, fixed-timestep loop.

**Phase 1 — Offline vertical slice** ✅ done (Windows: D3D12 and Vulkan verified; Linux verified under WSL2 Ubuntu 24.04)
- SDL3 window and RHI bring-up. Draw an unlit glTF tank on a ground plane with box/wall geometry.
- Auto-repeating (world-space UV) material shader for boxes and walls.
- Tank movement and collision in `sim/`, at a fixed tick (e.g. 60 Hz).
- One weapon (Blaster) firing projectiles that hit walls and targets.
- First version of the JSON map loader (entities + components).

**Phase 2 — Authoritative networking core** ✅ done (Windows verified, including a lossy-link end-to-end run; Linux verified under WSL2 Ubuntu 24.04)
- Protocol: connect/handshake, versioning, input commands, snapshots with delta compression.
- ENet transport. The server runs `sim/` authoritatively.
- Client: input prediction, reconciliation, and interpolation of remote entities.
- Server-side ballistics plus lag compensation: rewind history buffer, hit validation. **Decided:** "rollback" means prediction plus lag compensation, not full resimulation, so the sim doesn't need to be bit-deterministic.
- Headless bots and a network-condition simulator (latency, loss, jitter) for testing.

**Phase 3 — Web target (deferred until SDL_GPU supports WebGPU, libsdl-org/SDL#10768)**
- Meanwhile: keep platform-specific code out of `sim/` and `net/`, and keep the transport layer behind an interface.
- Once SDL supports it: an Emscripten build of the client on SDL_GPU's WebGPU backend.
- WebSocket transport on the server, so mixed desktop and web players share a room.
- Asset fetching over HTTP for the web build.

**Phase 4 — Modular combat (data-driven)** ✅ done (Windows verified; Linux verified under WSL2 Ubuntu 24.04). RmlUi 6.3 and FreeType 2.15.0 are vendored; the RmlUi HUD panel and loadout screen run on RmlUi's own SDL_GPU renderer.
- Chassis, weapon and accessory definitions in JSON data files, not code.
- Capacitor (capacity/recharge), HP, special ammo, respawn timers.
- All 15 weapons and 13 accessories, behind a shared weapon/effect framework (projectile, hitscan, beam, area, deployable).
- Loadout validation on the server: slot rules and chassis compatibility.
- Default loadouts, role presets, armor and ammo drops on death, Scavenger pickup radius.
- Loadout UI in RmlUi and a combat HUD.

**Phase 5 — Visibility and radar**
- Server-side line-of-sight occlusion for radar contacts, sent on their own message channel.
- Interest management: clients don't receive state for entities they shouldn't know about.
- Enhanced Sensors, Jamming and Target Designator built on that system.

**Phase 6 — Maps, prefabs and assets**
- Full entity-component map schema: GUIDs, mesh references, collision volumes, prefabs (nested).
- Map compiler (JSON → binary) and a map header (name, author, license, URL).
- Content-hash asset cache on the client, with on-demand download when joining a room.
- Dynamic map elements: triggers, animated/moving geometry (server authoritative).

**Phase 7 — Node-graph scripting**
- Graph format (JSON), compiled to a compact server-side VM/interpreter.
- Node API: events/hooks (on spawn, on hit, on death, on pickup, on tick, on trigger), queries, actions.
- Move the default game rules into the shipped scripts. Rooms can load override scripts.
- Sandboxing: instruction/time budgets per tick.

**Phase 8 — Multi-room server**
- Room manager: lobby room, rooms created dynamically from a map plus a rules config, each room ticking independently.
- Room browser in the UI, and moving players between rooms.

**Phase 9 — Identity, chat and social**
- OAuth (Google/GitHub). Desktop uses a loopback-redirect browser flow; web uses the standard redirect.
- **Decided: a central service** for accounts/identity, the server list, friends, cross-server chat and seasons. Game servers authenticate to it and verify player tokens through it. Its tech stack and hosting are still open.
- Chat tiers: room, in-room DM, seasonal server DM, cross-server friends.
- Profanity filter, blocking, basic moderation and admin tools.

**Phase 10 — Integrated editor**
- Map editor: place, transform and edit entities and prefabs; edit components; play-test.
- Model inspector and setup: collision volumes, attachment points (turret, muzzle).
- Visual node-graph editor with validation and debugging against a local server.

**Phase 11 — Visual polish and release**
- Full PBR, shadows (cascaded shadow maps), post-processing.
- Audio. This isn't in the GDD (still open).
- Performance passes, packaging, server deployment.

### First milestone (decided): Desktop MVP
Phases 0, 1, 2 and 4, with a subset: 3 chassis, about 4 weapons, about 3 accessories, and one hand-written JSON map. Desktop only, ENet only. ✅ done on Windows and Linux (WSL2 Ubuntu 24.04: builds warning-free with GCC 13, all tests pass, server and client run). Beyond Phases 0, 1, 2 and 4 it includes the three MVP game modes (free-for-all, team deathmatch, capture the flag with flags, team spawns, score and time limits, intermission and restart, a scoreboard and match bar), bots that play the objective, the `twin_bases` capture-the-flag map, and basic positional sound effects (synthesized placeholders on an SDL3 audio stream).

## 3. Decisions log
| Topic | Decision |
|---|---|
| GPU API | SDL_GPU only. The web build waits for SDL's WebGPU backend (libsdl-org/SDL#10768) |
| Netcode | Client prediction plus server lag compensation (no full resimulation) |
| Backend | A central service for accounts, server list, friends, cross-server chat and seasons |
| First milestone | Desktop MVP (Phases 0, 1, 2, 4) |
| Movement | Arcade kinematic: instant accel/turn, slide along walls, simple jumps. Custom controller; Jolt not needed for the MVP |
| Game modes (MVP) | Free-for-all, Team deathmatch, Capture the flag. So teams, flags and team spawns are in the MVP |
| Room size | Up to 32 players |
| Stats | Claude drafts starting numbers in `data/` JSON; the user tunes them in playtests |
| Sniper preset | Medium, Laser + **Grenade**, Improved Generator, Zoom |
| Shields | Directional Shield (weapon) = frontal arc that blocks while held. Shield Projector (accessory) = 360° bubble, drains the capacitor while active |
| Seasons | A fixed time window. Stats/ranks and the seasonal DM contact list reset at the end of each season |
| Platforms | Client on Windows + Linux at launch (macOS later). Dedicated server on Linux; a Windows server build for local testing |
| Teams | 2–4 teams, set per room in the rules config. Friendly fire is a per-room option |
| Loadout changes | Inside your team's spawn zones (and on respawn) |
| Progression | None: all parts are available from the start. Seasons only track stats and ranks |
| Repair | Repair Beam heals a targeted ally (not self). Repair Field heals self + allies in a radius |
| Target Designator | Marks a target for a few seconds: visible to the team through walls and on radar, and lets Missiles/Rockets lock on |
| Audio | Basic positional SFX in the MVP (SDL3 audio + a small mixer, placeholder sounds). No music yet |
| Script format | Node graphs saved as readable JSON files, edited visually. No separate text language |
| Hosting | Self-hosted Linux VPS for official game servers and the central service, deployed as Docker images |
| Central service stack | To be decided at Phase 9 |
| Pickups | Defeated tanks drop armor/ammo (drop rates drafted with the other stats). Maps can also place pickup spawners with per-spawner respawn timers |
| Team / timeline | Solo developer (plus Claude), no deadline: phases are ordered, not dated |
| Client scripting | None for now; node-graph scripts run on the server only |
| Name & art | A working codename (`TankGame`) with simple placeholder models; the real name and art come later |

## 4. Remaining issues in the GDD
1. **Scout preset**: Improved Motors is in the Active column but is a Passive accessory. Plan: treat it as Scout's one Light slot.
2. **Light chassis** has one slot ("Passive or Active"); preset tables should show a single accessory column for Light.
3. Section numbering has two "2.2" sections.

## 5. Still open
- Central service language/stack: decide at Phase 9.
