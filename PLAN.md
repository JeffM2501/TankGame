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

**Phase 5 — Visibility and radar** ✅ done (details below)
- Server-side line-of-sight occlusion for radar contacts, sent on their own message channel.
- Interest management: clients don't receive state for entities they shouldn't know about.
- Enhanced Sensors, Jamming and Target Designator built on that system.

*Where it starts:* every client gets the same snapshot with every tank's position,
and also every enemy's capacitor charge, cooldowns and ammo. Sensor contacts and
designator marks are worked out by the client from that full list, so a modified
client sees everything. There is no radar on screen yet. Bots already check line of
sight before shooting.

*Rules (decided):*
- **Seen** (drawn in the world, full state): an enemy you have line of sight to.
- **On your radar**: enemies seen by you or any teammate; your teammates; enemies
  marked by your team's Target Designator; enemies your Enhanced Sensors pick up;
  in capture the flag, every flag carrier.
- **Jamming**: you and teammates inside your jamming radius are left off enemy radar
  unless an enemy sees you directly; enemies inside it lose sensors and lock-ons
  (as now) and their radar shows static.
- **Enhanced Sensors**: enemies within its radius, through walls, go on your radar
  and are outlined in the world (positions come from the radar message, not the
  snapshot). Jammed sensors see nothing.
- **Target Designator**: a marked enemy is on your whole team's radar and outlined
  through walls; Missiles and Rockets can lock on (as now).
- **Firing gives you away**: firing puts you on every enemy's radar for about 2 s,
  and enemies within about 60 m hear the shot (its sound event is sent to them even
  without line of sight; since the radar already shows the shooter, that leaks
  nothing extra). The shots themselves are drawn once they come into view.

*Milestones:*
1. **Visibility module** (`sim/Visibility`): line of sight from two eye points per
   viewer (the turret and where the third-person camera sits, since the camera sees
   over low walls) to several points on each target's hitbox, against the map's
   static boxes. A short grace period (about 0.3 s) keeps a target known after it
   ducks out of sight and covers the interpolation delay, so enemies don't pop
   around corners. Computes per viewer: *seen* and *radar contact*, applying team
   sharing, jamming, sensors, marks and flag carriers. Deterministic and run at
   the snapshot rate, not every tick. Bots switch to it, so they know only what a
   player on their team would.
   ✅ Done (Windows and Linux). `sim/Visibility` runs in `ServerRoom` at the
   snapshot rate; the client's camera placement moved into it
   (`ThirdPersonCamera`) so both use the same eye. Bots pick targets from it and
   prefer ones they have a clear shot at (seeing over a wall is not a shot).
   Details settled while building it: Target Designator marks, flag carriers and
   firing still show on radar through enemy jamming (jamming hides from spotting
   and sensors only); a jammed viewer's radar keeps teammates, what it sees itself
   and flag carriers; a dead tank still looks out from its wreck but does not spot
   for its team. Tests in `tests/test_visibility.cpp`.
2. **Per-client snapshots**: the server builds one filtered snapshot per client,
   with a delta baseline history per client. A *roster* (id, name, team, score,
   kills, deaths, alive) is always sent for every tank, so the scoreboard keeps
   working; position and motion only for tanks the client sees; capacitor charge,
   cooldowns and ammo only for your own tank. Drones like tanks; projectiles when
   in view or owned by your team; events (shots, beams, hits, explosions) only
   when their position is in view. Pickups and flags stay public. The client
   handles tanks appearing and disappearing (no interpolation from nowhere).
   Protocol version 5.
   ✅ Done (Windows and Linux). `game/Interest` filters the snapshot per client;
   each client has its own baseline history (64 snapshots). Hidden enemies stay
   on the roster flagged `hidden` (no position, motion or health). A kill out of
   sight still reaches the kill list, flagged so the client draws no explosion.
   Shots and explosions are also delivered within hearing range. Until milestone
   3, marked and sensed enemies keep their positions in the snapshot so their
   outlines still draw (walls hide the tanks themselves); milestone 3 moves them
   to radar data. Tests in `tests/test_interest.cpp`, including a wall-hack test
   that decodes every snapshot of a 40 s bot match as a modified client would.
3. **Radar channel**: a `RadarUpdate` message about 10 times a second on its own
   unreliable ENet channel: quantized 2D contacts (id, x, z, heading, kind flags:
   seen / teammate / marked / sensed / carrier), jam state. The client interpolates
   contacts and draws a radar in the bottom-right corner: the map's walls from the
   static map, contacts in team colours, marks and carriers highlighted, static
   when jammed. Through-wall outlines for marks and sensors move to radar data.
   ✅ Done (Windows and Linux). `RadarUpdate` (0.25 m positions, 1/256-turn
   headings, ContactFlags) every 6 ticks on ENet channel 2; the transport picks
   the channel from the message type. The radar is heading-up (the turret points
   up), 100 m to the edge, with walls and flags from the map; reported-only
   contacts are dimmer, carriers ringed yellow, marks orange, recent shooters
   flash. Marked and sensed enemies no longer keep positions in the snapshot.
   The renderer gained clipped screen-space quads. Offline play builds its radar
   locally. The wall-hack test also checks every radar packet against the rules.
4. **Accessories on the new system**: Enhanced Sensors, Jamming and Target
   Designator as in the rules above, replacing the client-side stand-ins.
   ✅ Done along the way: contacts, jamming and outlines follow the rules. A test
   follows a jammed client's radar from the server's visibility through the wire
   to the client's radar view (static, and only teammates and what it sees
   itself). A playtest confirmed the accessories feel right.
5. **Hardening**: extend the wall-hack test (done in milestone 2) to the radar
   message and to marks and sensors; bandwidth and
   CPU measurements with 32 players (line-of-sight checks per snapshot; a spatial
   grid for the map if needed, which Phase 6 needs anyway); tests for the grace
   period, jamming, sensors, marks and flag carriers; a playtest.
   ✅ Done, playtested. `tests/test_load.cpp` runs a full 32-tank
   capture-the-flag room (16 clients, 16 bots) for a minute; it is skipped by
   default (run `tests --test-case="*32 players*" --no-skip` in Release). On
   this machine a server tick averages 0.85 ms (p99 2.7 ms) and the visibility
   update 1 ms every second tick, so no spatial grid is needed yet. Bandwidth
   was 38 KB/s a client; snapshots are now *compact*: other tanks' and
   projectiles' positions, motion, angles and lifetimes go as fixed-point deltas
   (4 mm, 0.25 mrad, power-of-two scales so client and server agree on every
   baseline), while the client's own tank and projectiles stay bit-exact for
   prediction. That halved it to about 20 KB/s (delta snapshots 600 bytes on
   average, radar 190 bytes ten times a second). Protocol version 6. The grace
   period, jamming, sensors, marks and carriers are covered in
   `tests/test_visibility.cpp`; the wall-hack test checks every radar packet.

*Not in Phase 5:* spectators who see everything, hearing hidden tanks' engines,
fog or night lighting, a view-frustum cut (turning the camera is too fast for it).

**Phase 6 — Maps, prefabs and assets** ✅ done (Windows and Linux; details below)
- Full entity-component map schema: GUIDs, mesh references, collision volumes, prefabs (nested).
- Map compiler (JSON → binary) and a map header (name, author, license, URL).
- Content-hash asset cache on the client, with on-demand download when joining a room.
- Dynamic map elements: triggers, animated/moving geometry (server authoritative).

*Decisions:* maps keep boxes for blockout and add props: glTF models whose
collision is a few authored primitives, never the render mesh. Collision shapes
are yawed boxes, ramps (wedges tanks drive up) and cylinders. Missing content
downloads from the game server itself over ENet. Dynamic elements are movers
(doors, lifts, platforms on fixed paths) and trigger zones; no teleporters yet.

*Rules:*
- **Source and compiled forms**: maps and prefabs are written as readable JSON
  (the editor in Phase 10 writes the same files). The server compiles a map to
  one binary file with prefabs expanded and every referenced asset listed by
  content hash; that file is what clients download and load.
- **Prefabs**: a prefab is a JSON file of entities, placed in a map (or another
  prefab) by an instance with its own transform and optional per-field
  overrides. Expanded entities get GUIDs derived from the instance and child
  GUIDs, so they stay stable when a prefab is edited. Cycles are an error.
- **Collision is simple and repeatable**: every solid shape is a box, ramp or
  cylinder with a yaw. Movement, projectiles, line of sight and bots use the
  same shapes on server and client, so prediction stays exact. A model's
  collision comes from primitives authored in the glTF (named nodes or extras)
  or from shapes in its prefab.
- **Content by hash**: the server announces a manifest (map, defs and each
  model or texture: BLAKE3 hash and size). The client loads what its cache
  already has, downloads the rest from the server, checks every hash, and only
  then joins. Clients no longer need identical data folders to play.
- **Movers are functions of time**: a mover's pose is computed from the tick
  (and, for triggered movers, the tick it started), so the snapshot carries
  only when a mover starts, and prediction places it exactly. Tanks ride
  platforms and are pushed by movers; a mover never crushes (it stops).
- **Triggers** are zones (any shape) that raise enter and leave events with
  the tank and its team. In Phase 6 they can start movers (a door opens for its
  own team); Phase 7 scripts get the same events.

*Milestones:*
1. **Map format v2 and prefabs**: component-based schema (transform, shape,
   model, spawn, flag, pickup, target, mover, trigger), the map header, prefab
   files under `data/prefabs/`, nested instances with overrides, stable derived
   GUIDs, and an upgrade path that loads v1 maps. Tests for expansion, GUIDs,
   overrides and cycles.
   ✅ Done (Windows and Linux). `sim/Map` reads format 2 (a `header`, `shape`
   components) and still reads format 1. Prefab instances (`"prefab": {"name",
   "overrides"}`) expand at load: children are placed by the instance's
   transform (quarter turns exact, so mirrored copies line up to the bit), get
   GUIDs derived from instance and child, and names "instance/child".
   Overrides are JSON merge patches keyed by the child's id, so they reach
   nested prefabs too. Cycles, missing prefabs, unknown override targets, bad
   names (no paths out of `data/prefabs/`) and nesting deeper than 8 are
   errors. The content hash covers the prefabs a map uses. Both shipped maps
   are format 2; Twin Bases is now one base prefab (`twin_bases/base`) placed
   twice, the blue copy turned and overridden to team 1, which makes the map
   exactly point-symmetric (the blue base's armor and ammo swapped sides).
   Tests in `tests/test_map.cpp`.
2. **Ramps and cylinders**: the movement controller takes its floor from the
   surface height under the tank (ramps give a slope, with a maximum climbable
   angle), pushes out of cylinders and the high sides of ramps; projectile
   sweeps, line of sight and visibility handle all three shapes. A spatial grid
   for the static shapes, since props multiply them. Movement and prediction
   tests on slopes; bots learn to drive up ramps (or route around them).
   ✅ Done (Windows and Linux). Shapes are `sim::CollisionShape` (box, ramp,
   cylinder; maps say `"type": "ramp"` with a `size`, or `"cylinder"` with a
   `radius` and `height`). A ramp rises from nothing at its back to its full
   height at its front, facing its yaw. Tanks climb a ramp up to
   `movement.maxSlope` (35 degrees) from its low end; steeper ramps and their
   sides are walls. On a ramp a tank's floor is the surface under its centre,
   the step check uses the highest point under its hull (so it can roll off the
   top onto a platform), and grounded tanks stay glued to the slope going down
   instead of hopping. Cylinders push tanks out radially, so they slide round
   them. Shots, rays, line of sight and visibility sweep all three shapes.
   `sim::SolidGrid` is a uniform grid (8 m cells or more) over the static
   shapes; queries return exactly what a scan of every shape would, in the
   same order, so behaviour is unchanged (the 5-minute bot CTF game gives the
   same result as before). Bots' steering feelers treat walkable ramps as
   open ground, so they drive up them. The renderer has wedge and cylinder
   meshes; the radar draws ramps a little dimmer and cylinders as octagons.
   Proving Ground has a ramp up to its platform and two pillars. Tests in
   `tests/test_shapes.cpp`: the shape primitives, driving up and back down a
   ramp, steep and side-on ramps blocking, sliding round a cylinder, the grid
   against a brute-force scan (300 random shapes, 4000 rays), and a bot
   climbing a ramp to take a flag. The 32-player load test is unchanged
   (server tick mean 1.4 ms).
3. **Props**: a `model` component (a glb plus tint), collision primitives read
   from the glTF, and the renderer drawing static props, instanced. A small set
   of placeholder props (crates, barriers, a tower, a ramp) made in Blender.
   ✅ Done (Windows and Linux). Map entities take a `model` component (`name`
   under `data/models/`, `tint`, `collision`, `material`). A model's collision
   is authored as nodes named `col_box*`, `col_ramp*` or `col_cyl*`: the unit
   primitive under the node's transform, which may only scale, turn about the
   vertical and move (anything else, an oval cylinder or an unknown `col_`
   kind, is an error). `sim/ModelCollision` reads them with cgltf (now built
   once, in `sim`, so the server needs no renderer), rounding exporter noise
   to 0.1 mm and 0.001 degrees. Loading places a model's colliders by the
   entity's transform (quarter turns exact); they become solids that are not
   drawn. Each model is read once per map, `Map::models` lists them, and the
   content hash covers their files. The renderer is now instanced throughout:
   every draw is a per-instance record (matrix, colour, material) in one
   buffer uploaded per frame, and opaque draws of the same mesh are one draw
   call (every crate, every wall box, every tank part of a kind). Props
   (`data/models/props/`: crate, crate stack, jersey barrier, watch tower,
   ramp, pillar) are built by `tools/blender/make_props.py`, run headless in
   Blender; colliders are empties drawn as unit cubes so they show their
   shape. Proving Ground places nine. Tests in `tests/test_props.cpp`:
   colliders from glTF nodes (hierarchy, yaw, scale), bad colliders, map
   placement and errors, the shipped props, and tanks, rays and sight meeting
   props. The 32-player load test is unchanged.
4. **Map compiler**: `tools/mapc` (and the same code in the server at start-up)
   turns map JSON into the binary map: expanded, validated, with the asset
   manifest. The client and tests load the binary form.
   ✅ Done (Windows and Linux). `sim/MapBinary` encodes a parsed map (header,
   size, prefabs used, every entity and component, model colliders already
   placed) after a manifest of the model files it uses (kind, name, size,
   BLAKE3 hash). Compiling decodes its own output, so servers, clients and
   tests always run the map as read back from its bytes. Decoding treats the
   bytes as hostile: limits on every count and string, no trailing bytes, and
   `sim::ValidateMap` (finite, in-range values, unique ids, teams 0-3, round
   cylinders, targets only on boxes, models only from the manifest), which
   JSON parsing now ends with too. Compiling is deterministic across
   platforms: placement off quarter turns rounds to 0.1 mm, since C libraries
   differ in the last bit of sin and cos (both shipped maps compile to the
   same bytes on Windows and Linux). The content hash is now the defs files
   plus the compiled map, which carries each model's hash, so prefab files no
   longer need hashing. `mapc` compiles (`mapc twin_bases` writes
   `twin_bases.tgmap`), checks (`--check`) and prints maps (`--info`); the
   server and client take a `.tgmap` for `--map`, and the client warns when
   its model files differ from the manifest. Proving Ground compiles to
   3.5 KB, Twin Bases to 2.6 KB. Tests in `tests/test_mapbinary.cpp`: every
   component round-trips, both shipped maps compile to what the JSON loader
   gives (the same world, a manifest matching the files, the same bytes
   twice), `.tgmap` files load as they are, and truncated, padded, corrupted
   (every byte flipped three ways) and out-of-range input is rejected.
5. **Content download and cache**: the manifest in the welcome message, a cache
   folder keyed by hash, chunked transfer on its own reliable ENet channel with
   a rate limit so it can't starve snapshots, hash checks, size limits, and a
   loading screen with progress. Protocol version bump. Tests over a lossy fake
   link, including a corrupt or oversized file.
   ✅ Done (Windows and Linux). Protocol 7. Joining is now Hello -> Welcome
   (with the manifest) -> the client fetches content -> Ready -> Joined (its
   tank): a loading client has no tank, gets no snapshots, keeps its place in
   the room and is dropped after two minutes. The manifest is the compiled
   map (entry 0) and each model it places, with size and BLAKE3 hash
   (`game::ContentPackage`, built by the server at start-up; a model file that
   isn't the one the map was compiled with stops the server). The client
   (`game::ContentDownload`) takes each entry from its own `data/` when the
   hash matches (a stock map is compiled locally), then from its cache
   (`game::ContentCache`: `<hash>.tgmap` / `<hash>.glb` in the user's app data
   folder or `--cache DIR`, checked on every read, written via a temporary
   file), and requests the rest. The server sends 8 KB chunks on a fourth
   ENet channel (reliable, so they never hold up the game's other reliable
   messages) from a per-client token bucket (`--content-rate`, default
   256 KB/s); asking for more than twice the manifest is refused. The client
   refuses manifests over 64 MB a file or 256 MB in all, bad names or
   duplicates, and fails a download on a chunk out of order, past the
   declared size or not requested, or a file whose hash differs (nothing
   unverified is cached). Downloaded props are drawn from memory; a glb that
   refers to an outside buffer is refused. The loading screen shows the
   progress. *Change from the plan:* the defs are not downloaded; they are
   the game's rules, part of the build, and must match the server's (the
   content hash still covers them). Checked over ENet with a client whose
   data has no props: 7 files (92 KB) downloaded in 0.35 s, the next join
   came from the cache, a `.tgmap` only the server had downloaded alone, and
   at 8 KB/s the download took 11 s. Tests in `tests/test_content.cpp`: the
   package and manifest checks, a download over a lossy link at a limited
   rate (worst second within the limit) then a join, own data counting only
   when identical, corrupt, oversized, out-of-order, unrequested and
   malformed chunks, damaged cache files, and the server refusing bad
   requests, repeated requests and clients that never load. The 32-player
   load test is unchanged (server tick mean 1.45 ms).
6. ✅ **Movers and triggers**: paths of keyframes (position and yaw, looping,
   ping-pong or triggered), riding and pushing, movers in line of sight,
   projectiles and the radar's map drawing; trigger zones with team filters
   that start movers. Snapshot support and prediction tests.
   *Done:* a `mover` component moves its entity's shape and model colliders
   along keyframes (seconds, offset and yaw from the rest pose, linear
   between keys); a triggered mover runs to the end, holds, and returns. A
   mover's state is its start tick and whether it runs, and its pose is a
   function of that and the tick, so snapshots carry the state only when it
   changes (a start, a stop, a held-open door re-arming once per hold, a
   blocked tick). Each tick, before tanks move, movers carry the tanks
   standing on them (turning them too) and push or lift the ones in their
   way; if a tank it moves would not fit, the mover waits that tick (its
   start tick moves on one), so it never crushes. Moving solids stay out of
   the static grid and are tested directly, so shots, sight, visibility and
   the radar (movers tinted) all see them where they are. A `trigger`
   component is a box zone with a team filter (-1 any) naming triggered
   movers by id (prefab ids are derived like any other); while a tank it
   accepts is inside it keeps them open, and it raises enter and leave
   events, kept on the server for Phase 7 scripts. Clients predict their
   own tank with the movers going from tick to tick before each input, as
   the server does, and draw movers at the predicted tick so a lift and the
   tank on it agree. Compiled maps are version 2 and protocol 8. Tests in
   `tests/test_movers.cpp`: poses for each mode, riding a lift and a
   turntable, pushing against a wall without crushing, a team-filtered
   door with enter and leave events, held open, closing and reopening, the
   map and compiled formats with bad movers and triggers refused, mover
   state in full and delta snapshots, and a client on a lossy link driving
   onto a moving, turning lift: its prediction matches the server's tank at
   every compared tick. The 32-player load test: server tick mean 1.15 ms.
7. ✅ **Content and playtest**: rework `twin_bases` with ramps and props and add a
   map that uses lifts, doors and triggers; check the 32-player load test still
   holds (it now includes the grid and movers); a playtest.
   *Done, and playtested:* Twin Bases now has ramped overlooks past each
   base's lane walls, ramps onto the centre bunkers (perches over the middle),
   a watch tower, barriers, crate stacks and pillars (67 entities, still
   point-symmetric). Gatehouse (`gatehouse`, 140x100) is the mover map: each
   base is a walled yard whose front door slides open only for its own team
   (a team-filtered trigger on both sides), and whose north wall is a rampart
   reached from the yard by a ramp and from outside by a lift anyone can take,
   so raiders come over the wall. The middle has a plateau with lifts on two
   sides and armor on top, two sliding cover walls and two turntables with
   ammo on them. Shapes gain `metal` (doors, sliders) and `hazard` (lift
   pads) colours. Both maps compile to the same bytes on Windows and Linux.
   Tests: doors open for their team only, lifts carry a tank of either team
   onto the rampart and the plateau and come back down, and 3 minutes of
   8-bot CTF on Gatehouse (18 flags taken, 99 kills, 218 trigger entries, no
   mover ever blocked). The load test now runs on both maps: server tick
   mean 1.70 ms (Twin Bases) and 1.77 ms (Gatehouse), p99 under 4.2 ms,
   19.3 and 15.1 KB/s a client. *Known limit:* bots don't plan routes, so
   they reach the enemy yard through a teammate-opened door or by chance on
   a lift, not on purpose.

*Not in Phase 6:* teleporters, collision from render meshes, terrain
(heightmaps), destructible map geometry beyond today's practice targets,
downloads over HTTP, and the map editor (Phase 10).

**Phase 7 — Node-graph scripting** (planned in detail below)
- Graph format (JSON), compiled to a compact server-side VM/interpreter.
- Node API: events/hooks (on spawn, on hit, on death, on pickup, on tick, on trigger), queries, actions.
- Move the default game rules into the shipped scripts. Rooms can load override scripts.
- Sandboxing: instruction/time budgets per tick.

*Decisions:* all of the game rules move into script, CTF flags included:
scoring, team scores, taking, dropping, returning and capturing flags, and
when a match ends. Scripts come from three places: the shipped mode scripts
(`data/scripts/modes/`), a map's own script, and room override scripts the
server config loads. Scripts get rules, world and tank hooks (below); custom
weapon behaviour stays data in `weapons.json` for now. Until the Phase 10
editor, graphs are hand-written JSON checked by a command-line tool.

*Rules:*
- **Blueprint-style graphs**: nodes with typed pins. Exec pins (white) give
  the order things happen in; data pins carry values (bool, int, float,
  vec3, string, tank, team, flag, entity, and lists of these). Event nodes
  start a chain; action nodes do something and pass control on; pure nodes
  (queries, maths, comparisons) have no exec pins and are worked out when a
  node needs their value. Flow nodes: branch, sequence, for-each over a list,
  delay, and gate.
- **The API is the node registry**: every node type is declared once in C++
  (pins, types, defaults, a description). The checker, the compiler and the
  Phase 10 editor all read the same registry, which can be exported as JSON.
- **The file format** (`data/scripts/**.json`, format 1): a name, variables
  (room or per-tank scope, typed, with defaults), the nodes (id, type,
  literal pin values, an editor position) and the links (node.pin to
  node.pin). Unknown fields are kept, so the editor can add its own.
- **Compiled, then interpreted**: the server compiles each graph at load into
  bytecode for a small register VM (one code block per event, pure nodes
  inlined where used and worked out once per run). Graphs that don't type
  check, have exec cycles or wire a pin wrong are refused with the node id
  and pin. Nothing in a script can touch files, the network or memory
  beyond its own variables.
- **Sandboxing**: each event run has an instruction budget (default 20,000)
  and each room a per-tick budget (default 200,000, about a millisecond).
  Going over aborts that run, logs the script, node and event, and counts
  it; lists and strings have size limits. Scripts run inside the sim tick,
  deterministically (random numbers come from the world's own generator),
  so the same inputs give the same game.
- **The engine keeps the mechanics, scripts make the decisions**: flags stay
  native entities (position, state, carrier, snapshots, radar, bots read
  them), and so do tanks, damage and the match clock. The engine raises
  events (a tank touched a flag or a flag base, a tank was destroyed, the
  time ran out, a trigger was entered...) and offers actions (attach a flag
  to a tank, drop it, send it home, add score, end the match with a winner).
  The scripts say what those events mean.
- **Events and hooks**: events (spawned, destroyed, damaged, picked up,
  flag touched, flag base touched, trigger entered or left, timer, match
  started or ended, player joined or left, every tick) go to every loaded
  script in order: mode, then map, then overrides. Hooks return a decision
  (scale or cancel damage, allow a pickup, allow a loadout change, the score
  for a kill); the last loaded script that handles a hook wins, and a
  "call previous" node runs the one it replaced, so an override can adjust
  the stock rule instead of rewriting it.
- **Actions**: scores (tank and team), end the match, messages to a player,
  a team or everyone (shown on the HUD), start and stop movers, spawn
  pickups, heal, damage or destroy a tank, give armor or ammo, flag
  actions, timers, and reading and writing variables.
- **Behaviour must not change**: porting the stock modes to script keeps
  every existing match test passing as it is, and the 32-player load test
  within about 10% of today's tick time.

*Milestones:*
1. **Graph format, node registry and checker**: the JSON format, the C++
   node registry with types and descriptions, loading and validation (types,
   missing links, exec cycles, unknown nodes and pins, limits), and the
   `scriptc` tool: check a script, print it readably, export the registry,
   and draw a graph as an HTML/SVG diagram. Tests for good and bad graphs.
   ✅ Done (Windows and Linux). A new `script` library (`src/script`):
   value types (`Types.h`: bool, int, float, vec3, string, tank, team, flag,
   entity and lists; ints go into floats and teams), the node registry
   (`Nodes.h`, 113 node types: 15 events, 3 hooks with hook.return and
   hook.call_previous, branch, sequence, for-each, delay, gate and do-once,
   variables, maths, comparisons, logic, text, lists, tank, team, flag, match
   and map queries, and actions for scores, the match, messages, flags,
   movers, pickups, tanks and timers), and loading and checking (`Graph.h`).
   A node may have one wildcard type T, bound from its links (an int and a
   float meet as float), its literals, its variable or the hook it answers.
   Checking reports every problem with its node and pin: the file structure
   and limits, unknown nodes and pins, bad literals (including string
   options and, with a map, entity ids that aren't in it), links between
   exec and data pins or into a data input twice, an exec output wired
   twice, type mismatches, inputs left without a value, per-tank variables
   without a tank (and room ones with one), hooks handled twice, answers
   outside a hook, exec loops that don't pass through a delay, values that
   depend on themselves, and an event's values used by a node another event
   runs; it warns about nodes no event runs and hooks that never answer.
   Unknown fields are kept for the editor. `Describe.h` lists a script as
   text (each event's chain, values written as expressions) and draws it as
   an HTML page (SVG, coloured by node kind and value type, laid out from
   the file's positions or by link depth). `scriptc` checks, prints, draws
   and exports the registry. `data/scripts/examples/kill_streak` is the
   first script. Tests in `tests/test_script.cpp`: types and literals, the
   registry's consistency, wildcard typing, variables, hooks and delays,
   each mistake above reported on the right node, entity ids checked against
   a map, the shipped scripts checking without warnings, the listing and
   diagram, and 3000 randomly damaged scripts (none crash the checker).
2. ✅ **Compiler and VM**: bytecode, registers, events with arguments, pure
   nodes, branch, sequence, for-each, delay and gate, room and per-tank
   variables, the budgets, and deterministic random numbers. Tests for
   evaluation, budgets (an infinite loop aborts cleanly), variables, and
   damaged graphs (refused, never crashing the server).
   *Done:* `Program.h` compiles a checked graph to bytecode: every data
   output has a register, unlinked inputs get constant registers (literal,
   default or zero, entity ids resolved to the map's indices), and each exec
   node is a block that first works out the pure nodes it needs (afresh each
   time, so they see current values) and then jumps on. Int-to-float links
   get a conversion; sequences and for-each push return addresses so a
   chain's end comes back to them. `Runtime.h` runs programs in layers:
   events run in every layer in order, hooks ask the top handler and
   `hook.call_previous` the next one down, ending at the host's default.
   It keeps room and per-tank variables, gate and do-once state (reset per
   match), delays (the run's registers and return stack are kept and
   resumed by `update`), named timers (one-shot or repeating, raising
   `event.timer`). Limits: 20,000 instructions a run, 200,000 a tick, runs
   nested 8 deep, 256 waiting delays and 64 timers per script; each overrun
   stops that run and is reported through `onError`. Arithmetic never
   traps (ints wrap, division by zero gives 0, floats stay finite). Game
   queries and actions go to a `Host` interface, which milestone 3 connects
   to `World`. Tests in `tests/test_script_vm.cpp` run against a fake host:
   the kill-streak example, maths/logic/text/lists, every flow node, delays
   and timers, layered hooks, each budget and limit, determinism, entity
   ids, and 2000 damaged scripts that still check (none crash the VM).
3. ✅ **The game API**: the events, hooks and actions wired into `World` and
   `ServerRoom`, script loading in layers (mode, map, `server --script
   NAME`), the HUD message (a new network message, protocol bump), and
   server logging for script errors. Tests for each event, hook override
   with "call previous", and messages reaching clients.
   *Done:* `sim/WorldScripts` is the game side of the script host: every
   query and action node works on the `World`, which owns it once
   `SetScripts` is called (the sim now links the script library). The World
   queues events as a step goes (joins and spawns, damage after the hook,
   kills, pickups, trigger zones, flag and flag-base touches every tick,
   the time limit, match start and end) and runs them at safe points: the
   start of the step, after the flags, after timers, delays and
   `event.tick`, and at the end; `player_left` runs at once, while the tank
   still exists. Hooks are asked on the spot (`hook.damage` in
   `ApplyDamage`, `hook.allow_pickup` before collecting,
   `hook.allow_loadout` in `RequestLoadout`, which can now answer
   `Refused`), so actions that could disturb a loop wait: `match.end`
   applies at the next safe point. Scripts draw on the World's random
   numbers. Limits per tick: 8 messages, 16 log lines, 10,000 queued
   events; each distinct error is logged at most every 10 s with a count of
   repeats. `sim/RoomScripts` loads the layers (`data/scripts/modes/<mode>`,
   `data/scripts/maps/<map>`, then overrides) against the room's map;
   `server --script NAME` adds overrides, and offline play loads the mode
   and map layers. Script messages go to the players they address in a new
   reliable `HudMessage` (protocol 9) and show in the message feed. Map
   triggers may now name no movers (zones only scripts listen to). Fixed on
   the way: a triggered mover reversed in a room's first seconds got a start
   tick "before 0", which wrapped and froze it; mover timing now counts
   ticks with the 32-bit counter's wrap. Tests in
   `tests/test_world_scripts.cpp`: every event, the three hooks layered
   with `call_previous` (scripted and real damage), every action, triggers
   and movers, error and message limits, the World's random numbers,
   loading, and messages reaching the right clients through a
   `ServerRoom`. The 32-player load test is unchanged (1.66 and 1.70 ms
   mean tick on Twin Bases and Gatehouse).
4. ✅ **Stock modes in script**: `ffa`, `tdm` and `ctf` graphs replace the C++
   scoring, flag rules and match end (the native code keeps the mechanics);
   `modes.json` values become script variables with the same defaults.
   Every existing test passes unchanged; bot CTF still takes and captures
   flags; the load test stays within budget.
   *Done:* `data/scripts/modes/{ffa,tdm,ctf}.json` hold the rules: kills,
   deaths and self or team-kill penalties (and team points in team
   deathmatch); in capture the flag, taking an enemy flag, returning your
   own dropped flag, capturing at your base while your flag is home,
   dropping the flag when its carrier dies or leaves, and sending a dropped
   flag home after `returnTime`; and in every mode, ending the match at the
   score limit or, when the clock runs out, with the leader as winner (a
   shared lead is a draw). The capture, return and drop tuning are the CTF
   script's variables (`captureScore`, `returnScore`, `returnTime`);
   `modes.json` keeps the limits, the intermission and `flagRadius` (what
   counts as touching). `LoadDefs` compiles the three scripts, and every
   `World` runs its mode's script as the bottom layer under any map and
   override scripts (`WorldRules::modeScript` turns it off for client
   prediction). What stays native: flags following their carriers, the
   time a flag has lain dropped (`flag.state`'s `dropped_for`), the
   countdown players see (`flag.drop`'s new `return_after`), and a safety
   net that drops a flag whose carrier is gone. The existing tests pass
   with the CTF test reading the script's defaults; a new test checks the
   rules run with no scripts given, are off for prediction, and pick the
   winner when time runs out. The load test: 1.69 and 1.76 ms mean tick
   on Twin Bases and Gatehouse (from 1.66 and 1.70).
5. ✅ **Map and override scripts, and a playtest**: a map script (for example
   a Gatehouse vault or a king-of-the-hill plateau), a couple of override
   scripts (for example a different kill score, a sudden-death rule), docs
   for writing scripts, and a playtest.
   *Done:* Gatehouse gained a `hill` trigger zone on its plateau, and
   `data/scripts/maps/gatehouse.json` ("King of the hill") scores every
   live tank on it every 5 s (a repeating timer from each match start).
   Overrides: `examples/kill_points` makes an enemy kill worth 2 (and the
   team the same in team deathmatch) on top of the mode's point;
   `examples/sudden_death` plays a level match on until someone leads. For
   that, a new hook, `hook.allow_match_end` (winner team, winner tank,
   whether time is up), is asked before a `match.end` applies, and
   `event.time_limit` now fires every tick while a match runs past its
   limit, so the mode's script ends it as soon as someone leads.
   `docs/SCRIPTING.md` is the guide: layers, the file, node kinds, how the
   stock rules work, three ways to change them, limits, and checking.
   Tests run each shipped script against a `World` (the hill on the real
   Gatehouse, kill points in a duel, sudden death level and led).

*Not in Phase 7:* the visual editor (Phase 10), client-side scripts,
scripted weapon behaviour and new visual effects, and scripts that persist
anything between matches.

**Phase 8 — Multi-room server** (planned in detail below)
- Room manager: lobby room, rooms created dynamically from a map plus a rules config, each room ticking independently.
- Room browser in the UI, and moving players between rooms.

*Decisions:* the lobby is a playable room: a real map you drive around in,
with no scoring and no harm, and the room browser as an overlay. Rooms come
from a server config file (permanent rooms) and from players, who can open
temporary rooms from what the server allows; a temporary room closes once
it has been empty for a while. The client gets a main menu (connect to an
address, play offline, recent servers), the room browser, a create-room
screen and a way back to the lobby.

*Rules:*
- **One process, one port, many rooms.** A `RoomManager` owns the rooms and
  the ENet host; each connection belongs to one room at a time and the
  manager routes its packets there. `ServerRoom` stays as it is: one World,
  its clients and bots, its content package, its scripts. The game data
  (`Defs`, compiled mode scripts) is shared and read-only.
- **Rooms tick independently.** Each room keeps its own clock, match and
  tick counter; nothing in one room can touch another. Rooms tick in
  parallel on a small worker pool (one network thread routes packets and
  sends what rooms queue), so a busy room can't slow the others beyond its
  own share of a core.
- **The lobby** is room 0, always open, on a map the config names (default
  `proving_ground`), in a new `lobby` mode: its script scores nothing, never
  ends a match, and cancels damage, so players can drive, try loadouts and
  meet. Joining the server puts you in the lobby unless you asked for a room
  (`client --room NAME`, used by `playtest.bat`).
- **Moving between rooms** reuses the join flow over the same connection:
  the server sends the new room's `Welcome`, the client drops its World,
  fetches any content it lacks (by hash, so maps already cached cost
  nothing), sends `Ready`, and gets `Joined`. Your name and loadout go with
  you; scores don't.
- **Server config** (`server --config FILE`, JSON): the lobby's map; the
  permanent rooms (name, map, mode, teams, limits, friendly fire, bots and
  their skill, override scripts); what players may use for their own rooms
  (maps, modes, scripts, bot counts, limits); caps (rooms in all, player
  rooms, players per room and in all, rooms per connection); and how long an
  empty player room stays open (default 60 s). Without `--config`, today's
  flags still work: they describe one permanent room beside the lobby.
- **Protocol 10**: `RoomList` (server to client: each room's id, name, map,
  mode, players and bots, limits, score and clock, whether it's permanent;
  sent on request and when it changes, at most once a second), `JoinRoom`,
  `LeaveRoom` (back to the lobby), `CreateRoom` (name, map, mode, teams,
  limits, bots, scripts from the allowed lists) and `RoomResult` (accepted,
  or refused with a reason: full, unknown map, not allowed, too many rooms).
- **Names and logs**: room names are 1 to 32 printable characters, unique
  on the server; server log lines carry the room's name.

*Milestones:*
1. ✅ **Room manager**: `RoomManager` hosting the lobby and the config's rooms
   on one ENet host, routing connections, ticking rooms one after another;
   the config file and its checks; the `lobby` mode and script; `client
   --room NAME` and `playtest.bat` going straight to the playtest room; logs
   per room. Tests drive several rooms through a fake transport.
   *Done:* `game/RoomManager` owns the rooms (`HostedRoom`: a room with its
   compiled map, built from a `RoomSpec` of map, mode, teams, limits, bots
   and scripts, with what used to be the server's start-up checks) and
   routes each connection to the room its `Hello` names (protocol 10: the
   Hello carries a room name; older clients still hear that the protocol
   is wrong). An unknown room is refused by name. The server config
   (`server --config FILE`; `data/server.json` is a sample) names the
   lobby's map, the rooms, the landing room and the download rate; mistakes
   are reported with the room. Without a config the flags describe one room
   (`Main`, or `--room-name`) beside the lobby, and newcomers land in it, so
   `playtest.bat` works unchanged. The `lobby` mode is a fourth mode:
   one team, no limits, and `data/scripts/modes/lobby.json` cancels all
   damage. Room log lines start with `[room name]`. Tests in
   `tests/test_rooms.cpp`: config files and their mistakes, building and
   refusing rooms, routing by name (and the landing room), rejections, and
   disconnects; and a harmless, endless lobby in
   `tests/test_world_scripts.cpp`.
2. ✅ **Moving between rooms**: protocol 10 (`RoomList`, `JoinRoom`,
   `LeaveRoom`, `RoomResult`); the client switching rooms over one
   connection, content fetched per room; command-line or key shortcuts to
   join a room by name until the UI lands. Tests move players back and
   forth, including mid-download and during intermission.
   *Done:* protocol 11 (milestone 1 took 10 for the Hello's room name) adds
   `RoomListRequest` (once, or subscribed), `RoomList` (id, name, map,
   mode, teams, players, bots, limits, clock in whole seconds, intermission,
   scores), `JoinRoom`, `LeaveRoom` and `RoomResult`. The `RoomManager`
   answers them itself: a move is refused if the room is gone, full or
   yours already; otherwise the old room lets the client go and the new one
   gets the client's Hello again, with its current build, so the usual
   Welcome, download, Ready and Joined follow. Subscribers get the list
   again whenever it changes, checked once a second. The `ClientSession`
   takes a second Welcome as a new room: it drops the old world,
   snapshots, radar, prediction and events, and the client fetches the new
   room's content and joins it as it joined the first; ground meshes are
   kept per map size. Until the room browser (milestone 5): F8 listed the
   rooms in the message feed, F9 moved to the next one and F10 back to the
   lobby. Tests
   move a player to a room and back with their build, play there, get each
   refusal, move while still loading, and check the subscription and the
   messages' encoding. The intermission case is left to the playtest
   (nothing about a move depends on the match phase).
3. ✅ **Player-created rooms**: `CreateRoom` within what the config allows,
   caps and refusals, temporary rooms closing when empty (bots don't count).
   Tests for every refusal and for closing.
   *Done:* protocol 12 adds `CreateRoom` (name, map, mode, teams, friendly
   fire, limits, bots and their skill, override scripts). The config's
   `playerRooms` (or `false`) says which maps (default: every map that
   ships), modes and scripts players may use, the most bots and the longest
   limits, how many player rooms may be open and how many per player, and
   how long one may stay empty (60 s). Requests are checked against those
   rules and the room is built like a config room, so a map that can't host
   the mode is refused too (capture the flag now needs two flags, for config
   rooms as well); the creator then moves in. The room list marks player
   rooms. Until the room browser, F11 opens "NAME's room" on the current map
   and mode (free-for-all from the lobby) with three easy bots. Tests cover
   the config, every refusal, others joining, closing after the empty time
   (a client leaving the server counts) and the rooms after it keeping their
   players. Building a room still happens on the network thread; it is quick
   for the shipped maps, and milestone 4's workers can take it over.
4. ✅ **Rooms in parallel**: the worker pool, the network thread handing work
   to rooms and collecting what they send. A load test with 4 rooms of 16
   players each (half bots) stays within budget on every room, and a room
   plays the same with or without busy neighbours.
   *Done:* `core/WorkerPool` is a fork-join pool: `run(count, job)` spreads
   the calls over its threads and the caller and returns when all are done
   (a run waits out any worker still finishing the last one, so runs never
   overlap). The network thread routes packets as before, then
   `RoomManager::tick()` ticks every room on the pool and times each, and
   the network thread collects and sends what they queued. Rooms share only
   read-only data (the Defs and compiled scripts; the logger is the
   thread-safe kind), and nothing in a room reads a clock or a shared random
   source, so each plays exactly as it would alone. Player rooms now build
   on a thread of their own and open, or are refused, at a later tick;
   while building they hold their name and count against the caps, and are
   dropped if their player leaves first. `server --workers N` (default: one
   per core less one, at most 15; 0 ticks rooms in turn). Tests: the pool
   runs every job exactly once over many runs on 0 to 8 threads, and a CTF
   room's world matches tick for tick alone or beside three busy rooms on
   three workers. The load test (4 rooms of 16, 8 clients and 8 bots each,
   plus the lobby; skipped by default) measured, in Release: in turn, a
   mean tick of 1.9 ms (p99 4.4); on 15 workers 0.7 ms (p99 1.7) on
   Windows, and 2.1 ms against 0.9 ms (p99 1.9) on Linux, against a 16.7 ms
   budget.
5. ✅ **Client UI and a playtest**: the main menu (connect, play offline,
   recent servers kept in a settings file), the room browser overlay (in the
   lobby and from the in-game menu), the create-room screen, and leave room
   / disconnect / quit in the in-game menu. Then a playtest with a few rooms.
   *Done:* the client starts at a main menu unless `--connect`, `--map`,
   `--mode`, `--offline` or `--autopilot` names a game: your name and a
   server (Enter or Connect; recent servers are one click), or an offline
   map and mode. A failed connection, or one lost later, comes back to the
   menu saying why. `settings.json` in the user's app data folder (beside
   the download cache) keeps the name, the eight most recent servers, the
   crosshair choice and the last offline game; `--name` and `--reticle`
   still win for one run. Esc in a game opens the in-game menu: resume,
   rooms, loadout, back to the lobby, disconnect (or main menu offline) and
   quit. The room browser (F8, or Rooms in the menu) shows each room's mode,
   map, scores, clock and players, marks yours, full ones and player rooms,
   and follows the list while open; a refusal shows in it. Protocol 13 adds
   to the room list what players may open (maps, modes, scripts, the most
   bots and longest limits), which the create-room form offers; blank
   limits mean the mode's usual ones and the server checks the rest.
   F9 and F11 are gone; F10 still goes back to the lobby. Tests: the
   settings file round-trips (and a broken one gives the defaults), the
   recent list stays short and in order, and the offer round-trips and
   matches the config.

*Not in Phase 8:* chat (Phase 9, with identity), accounts and room
ownership (Phase 9: until then a player room has no owner controls),
spectating, passwords on rooms, and server lists across servers (the
central service, Phase 9).

**Phase 9 — Identity, chat and social** (planned in detail below; the system and the sign-in and join flows are described in `docs/CENTRAL_SERVICES.md`)
- OAuth (Google/GitHub). Desktop uses a loopback-redirect browser flow; web uses the standard redirect.
- **Decided: a central service** for accounts/identity, the server list, friends, cross-server chat and seasons. Game servers authenticate to it and verify player tokens through it. It will be self-hosted on its own Linux VPS, separate from the game servers; the leading stack candidate is C# / ASP.NET Core with PostgreSQL (see §5).
- **HTTPS only for the central service**: every client and game-server call uses HTTPS (WSS for live connections), with certificates always verified. A reverse proxy (e.g. Caddy) obtains and renews the certificate. The client and server need a vendored HTTPS/TLS library.
- **Encrypted game traffic**: ENet has no encryption, so everything between client and game server (chat, sign-in, input, snapshots) is encrypted and authenticated in the transport layer, with fresh keys per connection and replay protection. Use an established crypto library, never our own ciphers. Each server has an identity key, published in the server list, so a client knows it reached the right server.
- **Join tickets**: a player's login token goes only to the central service, never to a game server. To join, the client gets a short-lived signed ticket, valid for that one server, which the server checks with the central service's public key. Tickets are single-use, expire within about a minute and are tied to the client's connection key; the client sends one only after the server has proved its identity.
- **Decided: join by address is a shortcut through the central service**, not a separate way in. The client sends the address to the central service, which validates the player, finds the approved server registered there, and returns its current identity key and a join ticket, exactly as for a join from the server list. The client connects only if the server proves it holds that key. If the address isn't registered or the central service can't be reached, the join fails; the client never falls back to an unverified connection. Only an explicit "local server, no auth" choice in the client skips this.
- **Secrets**: login tokens are kept in the OS credential store on the client; OAuth client secrets and signing keys stay on the central service, out of the repo and the Docker images.
- Chat tiers: room, in-room DM, seasonal server DM, cross-server friends.
- **Decided: community servers are allowed, by approval only**, alongside the official ones. An owner applies from their account; once an admin approves, the server gets its own access key: a private key it signs every request to the central service with, and the same key proves its identity to clients. The key itself is never sent. Without a valid key a server isn't listed, gets no join tickets and can't report results. The central service stores only the public half, and keys can be replaced or revoked at any time. The server list marks official and community servers, and a server only ever sees its own players' join tickets, never login tokens.
- **Decided: approved community servers count towards season stats and ranks**, the same as official ones. Every result is stored with the server that reported it, accepted only for players who joined that server with a valid ticket, so a dishonest server's results can be removed and ranks recalculated after its key is revoked.
- **Decided: local servers can run with no auth**, mostly for debugging. This is an explicit server option, never a fallback when a key is missing or the central service is down. Such a server needs no access key and never contacts the central service: players join by address under any name, with no tickets, and it isn't listed and doesn't count towards seasons. The client never sends it a ticket or login token. Bots, playtests and automated tests use this mode.
- **Decided: game servers relay their own chat**: room chat and DMs between players on that server, over the encrypted game connection. **Cross-server friends chat goes straight from the client to the central service** over WSS, on every server, so a community server can't read or forge it; it also works from the main menu. The central service enforces friendship, blocks and rate limits on it.
- Profanity filter, blocking, basic moderation and admin tools.

*Security requirements.* Assume constant automated and AI-assisted attacks, at
the least to disrupt the service. The aim is few ways in, limited damage from
any breach, and quick recovery. All of these come before a public launch:

- **Isolation**: the central service and the game servers run on separate
  machines, and the database is never reachable from the internet.
- **Denial of service**: the central service sits behind a DDoS-protection
  provider, with its real address blocked to everyone else. Game servers are
  hosted where UDP floods are filtered. Matches in progress carry on when the
  central service is down; only new joins fail.
- **Game server connections**: the encrypted handshake makes a client prove
  its address before the server reserves any memory for it, and clients that
  never finish the handshake are dropped. ✅ Done early: 8 connections per IP
  address by default (`--max-per-address`), client packets of at most 16 KB
  and about 64 KB of undelivered data per client (ENet's defaults were no real
  limit and 32 MB).
- **Sign-in**: PKCE, a checked `state` value and exact redirect addresses.
  Access tokens are short-lived; refresh tokens rotate and can be revoked. No
  passwords are stored.
- **Permissions**: every endpoint denies by default and checks the caller may
  act on that record. Tests call each endpoint signed out and as the wrong user.
- **Admin and signing keys**: admins need a passkey or hardware key, admin
  tools aren't on the public internet, and admin actions are logged. The
  ticket-signing key can be rotated quickly.
- **Community results**: plausibility checks (match length, scores, player
  counts), limits on the rank gained through any one server, alerts on odd
  patterns, and an audit log.
- **Server addresses**: an owner must prove control of an address before it is
  listed or can be joined. Private and reserved ranges are refused, so the
  central service can't be used to probe networks or aim players at a victim.
- **Hostile servers**: clients treat all server data as untrusted. Every
  network message and the map and model parsers are fuzzed, with address and
  undefined-behaviour sanitizers, in CI, before community servers launch.
- **Abuse**: limits per account and per IP address on sign-ups, joins, friend
  requests, chat and server applications. Lookalike names are blocked.
- **Privacy**: keep as little personal data as possible, and tell players that
  a game server's operator can see their IP address.
- **Upkeep**: automated dependency updates and secret scanning, encrypted
  off-site backups with tested restores, monitoring and alerts, and a written
  plan for a leaked key or a breach.
- **Testing**: AI-assisted attacks on our own staging copy, then an outside
  human review of sign-in, tickets and the encryption handshake.

*Decisions (Phase 9 planning):* chat comes first, on game servers alone
(local no-auth servers are enough to build and test it), then encrypted game
traffic, then the central service. The central service is **C# / ASP.NET
Core with PostgreSQL** in Linux Docker containers (Nakama was the
alternative: less code, but its accounts and sessions would have to be bent
to fit the ticket design above). Game traffic is encrypted with
**libsodium**; the client and game server reach the central service with
**IXWebSocket over mbedTLS** (HTTPS and WSS from one library).

*Rules:*
- **The central service lives in this repo**, under `services/central/`
  (the ASP.NET Core app, its tests and its Dockerfile), with a
  `docker-compose` file that runs it and PostgreSQL for development under
  WSL. The C++ game never links against it: they share only the HTTPS/WSS
  API, written down in `docs/CENTRAL_SERVICES.md` as it's built.
- **No-auth stays first-class.** Everything before milestone 3 works on a
  server started with `--no-auth` (the default until milestone 4, then an
  explicit option), and the tests, bots and `playtest.bat` keep using it.
- **Identity comes from one place.** Until accounts exist, a player is their
  connection and the name they chose; from milestone 4 a server takes the
  account id and name from the join ticket only. Blocks, DM contacts and
  mutes are keyed by account id once there is one.
- **Text is untrusted everywhere.** Chat and names are UTF-8, length-capped,
  stripped of control and invisible characters, rate-limited on the server,
  and filtered by the server before they're relayed; clients filter again
  for their own block lists.
- **Secrets never enter the repo.** OAuth client secrets, the ticket-signing
  key and server access keys come from files or environment variables named
  in config; secret scanning runs in CI. Downloads (the .NET SDK, Docker
  images, libsodium, IXWebSocket, mbedTLS) are asked for when a milestone
  needs them.

*Milestones:*
1. ✅ **Chat on game servers**: room chat and team chat, relayed by the server
   (protocol 14: `ChatSend` from the client; `ChatMessage` to clients with
   the sender, channel and text; system lines such as joins, kills of note
   and captures go the same way). DMs to anyone in the same room, by name
   (the seasonal DM list across rooms comes with accounts). A word-list
   profanity filter in `data/chat/` applied by the server, with a client
   option to show filtered words as `***` or not at all. Per-player rate
   limits and length caps. The client: Enter opens the chat line (`/t` team,
   `/r` reply, `/msg NAME`), a fading chat feed beside the message feed, and
   a local block list (by name until accounts) that hides a player's chat
   and DMs. Server commands for operators on the console (`say`, `kick`,
   `mute`). Tests: relay to the right players per channel, team chat stays
   in the team, rate limits and caps, the filter (including spacing and
   lookalike tricks), blocked players hidden, and DMs to unknown names
   refused.
   *Done:* protocol 14 adds `ChatSend` (room, team or direct, with the
   recipient's name) and `ChatMessage` (channel, sender id and name,
   recipient, team, text, and whether the filter masked anything). The
   `RoomManager` handles chat, so a player's rate limit (five at once, then
   one every 1.5 s) and mute follow them between rooms. Text from clients is
   cleaned first (`game/Chat`): invalid UTF-8, control, invisible and bidi
   characters dropped, spaces collapsed, at most two stacked accents, 200
   characters. Player names get the same cleaning, are made unique on the
   server ("Ann 2") and replaced if the filter catches them. The filter
   (`data/chat/filter.json`, a starting English list for operators to
   extend) matches whole words through case, accents, look-alike digits,
   symbols, Cyrillic, Greek and fullwidth letters, repeated letters and
   letters spelled out with spaces or dots, without catching words that
   merely contain one ("class", "it's hit"); `word*` also catches longer
   words. System lines announce joins, moves and leaves, refusals and the
   operator's `say`; kills and captures stay in the message feed. The
   server console takes `help`, `players`, `say`, `kick`, `mute [MINUTES]`,
   `unmute` and `quit`. The client: Enter opens the chat line (`/t`, `/msg
   NAME`, `/r`, `/block`, `/unblock`, `/blocks`, `/filter`, `/help`), the
   chat feed fades after 12 s and shows the last 12 lines while typing, and
   the block list and filter choice are kept in `settings.json`. Tests
   cover the cleaning, the filter's catches and misses, the rate limit, the
   messages' encoding, and a server run with room, team and direct chat,
   refusals, the filter, the limit, names, operator commands and
   announcements.
2. ✅ **Encrypted game traffic**: every connection is encrypted and
   authenticated with libsodium, in a layer under the existing messages.
   Each server has a long-lived Ed25519 identity key (made on first start,
   kept in a key file the server alone can read). The handshake: the
   server first answers a connect with a stateless cookie the client must
   echo, so no state is kept for spoofed addresses (ENet's intercept hook
   sees the raw packets before a peer is set up); then an X25519 key
   exchange, signed by the server's identity key; then per-direction
   session keys, XChaCha20-Poly1305 with counter nonces, and a replay
   window for unreliable packets. Handshakes that stall are dropped. The
   client shows the server's key fingerprint; until milestone 4 it accepts
   any key from a server it was pointed at by address ("local server, no
   auth"), and remembers keys per address to warn if one changes. Measure
   the CPU and bandwidth cost at 32 players against the load tests. Tests:
   the handshake, tampered, replayed, reordered and truncated packets,
   cookie checks, stalled handshakes, and the existing network tests
   running over the encrypted layer; a fuzz target for the handshake and
   every message decoder.
   *Done:* libsodium 1.0.23 is vendored (C only, signature and checksum in
   `vendor/libsodium/TANKGAME.md`). `net/Secure` holds the pieces, apart
   from ENet so they test on their own; the ENet transports run them. The
   address check comes first, as raw datagrams beside ENet's (marked by
   bytes no ENet packet of ours starts with): the client asks with a
   padded request (so the answer is never bigger: no amplification), the
   server answers with a 16-byte cookie (keyed BLAKE2b of the address and
   a 10 s period, the last period also accepted) and keeps nothing; the
   echo puts the address on a bounded list for 30 s, and ENet connects
   from other addresses are dropped in the intercept hook before ENet
   reserves a peer. Then the key exchange over the new connection: a fresh
   X25519 key each way, the server's signed with its Ed25519 identity key
   (over both keys), and `crypto_kx` session keys per direction. Every
   packet after that is XChaCha20-Poly1305 with a per-channel counter in
   the nonce and the channel as associated data; a counter must rise on
   its channel, so replays and late duplicates are refused (ENet keeps
   reliable channels in order and already drops late unreliable ones).
   Packets that fail, malformed exchanges, and exchanges not finished in
   5 s drop the connection before the game hears of it; the game sees
   Connected only once the keys are agreed, and Disconnected carries a
   reason. The server's key is `server_identity.key` (or `--identity
   FILE`), made on first start (owner-only on Linux) and its fingerprint
   logged. The client remembers each `host:port`'s key in `settings.json`
   (`knownServers`), shows the fingerprint in the room browser, and warns
   in the log and on screen if a server's key changed. Cost at 32 players
   (the load test seals and opens its real traffic): about 0.03 ms a tick
   for 16 network clients in Release, under 0.4% of the tick budget for
   32, and 24 bytes a packet, about 0.9 KB/s on 15 to 20 KB/s a client.
   Tests: the exchange, a wrong or spliced key, every altered byte and
   bit, replays, reordering, cuts, wrong channels, cookies (address, port,
   period, forgery, padding), the key file, our client against our server,
   raw ENet clients that skip the check, forge a cookie, stall, send a bad
   exchange, or send in the clear or replay after a good one, and a seeded
   mutation fuzz (about 11,000 damaged packets through every message
   decoder, the snapshot and map decoders, the exchange, the cookie parser
   and the packet opener). The existing network tests run encrypted.
3. **Central service and signing in**: the ASP.NET Core service with
   PostgreSQL (migrations, health check, structured logs), behind Caddy in
   the compose file. Sign-in with GitHub and Google through the loopback
   browser flow with PKCE and `state`; short-lived access tokens and
   rotating, revocable refresh tokens; display names (unique, checked for
   lookalikes and the profanity list). The client vendors IXWebSocket and
   mbedTLS, gets Sign in / Sign out on the main menu, and keeps the refresh
   token in the OS credential store (Windows Credential Manager; libsecret
   on Linux). A fake identity provider for tests and local development, so
   neither needs real OAuth apps. Tests: the whole sign-in flow against the
   fake provider, every refusal (bad state, reused code, wrong verifier,
   expired or reused refresh token), and every endpoint signed out and as
   the wrong user.

   *Done:* `services/central` is a .NET 10 minimal-API service on
   PostgreSQL through Npgsql and plain SQL: numbered migrations embedded in
   the build and applied under an advisory lock, `/health`, JSON console
   logs, a per-address limit on sign-in calls, and forwarded headers
   trusted only from the configured proxy network. `compose.yaml` runs it
   behind Caddy with PostgreSQL on an internal network; secrets come from
   files under `secrets/` (ignored by git), never settings. Signing in:
   the game opens `/auth/start` with its `state`, an S256 challenge and a
   loopback `redirect_uri` (exactly `http://127.0.0.1:PORT/callback`); the
   service runs the provider's own flow (GitHub; Google with PKCE and its
   ID token checked), finds or makes the account, and sends the browser
   back with a 60-second one-use code bound to the challenge and the
   redirect. `/auth/token` trades it, with the verifier, for a 15-minute
   access token and a 30-day refresh token; each refresh token is good
   once, and one coming back (or a code used twice) revokes its whole
   session. Tokens are random and kept only as SHA-256 hashes. Display
   names are 3 to 20 plain characters, unique by a lookalike key (case,
   digits for letters, rn/m, vv/w and repeats folded) and checked against
   the chat filter's word list; new accounts take the provider's name when
   it passes, else `Tanker` and a number. The fake provider (Development
   and Testing only, refused at start-up anywhere else) signs in as any
   name typed. The client's `src/online` library vendors IXWebSocket 13.0.0
   over Mbed TLS 4.3.0 and runs every request on one worker thread (the
   TLS build has no threading); it listens on 127.0.0.1 on a port the
   system picks, drops a callback whose `state` isn't its own, and keeps
   the refresh token in Windows Credential Manager or, through libsecret
   loaded at run time, the Secret Service (without it a sign-in lasts
   until the game closes). The main menu shows Sign in with each provider
   the service offers, Cancel while the browser is open, and the name and
   Sign out once signed in; `--central URL` sets the service (kept in
   `settings.json`), and plain http is refused except to this machine.
   Tests: 53 service tests against a fresh database each run (the whole
   flow, unknown, reused and cross-provider state, code reuse, wrong
   verifier or redirect, expired codes and tokens, refresh reuse, a
   disabled account, malformed starts and redirects, the provider
   refusing, every account endpoint signed out and with bad tokens,
   renames touching only the caller, lookalike and offensive names, and
   the fake provider refused in Production), and C++ tests of the client
   against a stand-in service and browser (the flow, someone else's state,
   the provider refusing, timing out, cancelling, an unreachable service,
   the credential store, PKCE and address checks).
4. **Servers, the server list and join tickets**: server access keys
   (Ed25519, made on the server; the central service stores the public
   half), applications from an account, approval and revocation with an
   admin command-line tool (not on the public internet), and proof of
   control of an address before listing (private and reserved ranges
   refused). Signed heartbeats keep a server listed with its rooms and
   player counts. Join tickets as `docs/CENTRAL_SERVICES.md` describes
   them, signed with a rotatable ticket-signing key; the game server checks
   all five things and takes the player's id and name from the ticket. Join
   by address goes through the central service; `--no-auth` becomes an
   explicit server option and "local server, no auth" an explicit client
   choice. The main menu gets the server list (official and community
   marked) beside the address box. Tests: each ticket check failing,
   tickets for another server, revoked servers refused, heartbeats with bad
   signatures, address proof, and a full sign-in, list, ticket and join run
   against a local central service.
   *Done:* a server's access key is its identity key from milestone 2, so
   the key the service registers is the one players' clients check in the
   handshake. Ed25519 in the service is NSec over libsodium (.NET 10 has
   none built in). A server started with `--central URL` signs every
   request (method, path, time and body hash; times must rise, so
   requests can't be replayed) and applies at each start; a new key gets
   an 8-character claim code, which the owner claims from their account
   (`client --claim-server CODE`), and the admin tool (`tankgame-admin`,
   straight to the database) approves, refuses, revokes, marks official
   and rotates the ticket key. Before listing, the service sends a UDP
   challenge to the server's game port, answered with a signature by the
   key (smaller than the challenge; at most 20 answers a second); only
   public IPv4 addresses are listed. Heartbeats every 30 s carry rooms and
   players, and a server drops off the list 90 s after its last. Join
   tickets (`TGT1`: key id, ticket id, account, display name, server key,
   connection key, expiry 60 s, Ed25519 signature) are signed by the
   newest ticket key in the database; a rotated key stays published for
   10 minutes, and servers fetch the key list every 5 minutes or when a
   ticket names a key they lack. The game server checks the five things
   (30 s clock skew allowed; used ids remembered until they expire), takes
   the id and name from the ticket, and lets one connection per account
   (a newer one replaces the older). The client gets its connection key
   before connecting, asks the service for a ticket (by listed server, or
   by address), and then insists on the key the service gave. A server
   needs exactly one of `--central` and `--no-auth`. The main menu lists
   servers (official or community, players, rooms) and has a "Local
   server, no auth" choice. Tests: every ticket check, each byte altered,
   reuse, skew, wrong server and connection, unknown keys, the address
   proof (and a real server answering it), rooms with tickets, request
   signing matching the service, and in the service: revoked, refused and
   unclaimed servers, claim codes, bad signatures, replays, address
   proofs, port moves, nonsense heartbeats, join refusals and key
   rotation. A full run (sign in, claim, listing, ticket, join) against a
   local service runs when `TG_CENTRAL_URL` is set.
5. **Friends and chat across rooms and servers**: friend requests,
   presence (online, which server and room) and friends chat over a WSS
   connection from the client to the central service, which enforces
   friendship, blocks and rate limits; it works from the main menu too.
   Blocks move to the account and apply everywhere. On game servers, the
   seasonal DM list: you can DM any player on the server who has messaged
   you this season, in any room. A friends panel and a DM window in the
   client. Tests: friend flows, blocks in both directions, presence
   updates, rate limits, and the seasonal list resetting at a season change.
   *Done:* the service keeps friendships, friend requests and blocks in
   PostgreSQL (`003_friends_and_blocks.sql`) behind a REST API (`/friends`,
   `/blocks`, `/me/presence`), and live traffic goes over one WebSocket per
   client (`/social`, bearer token, held in memory only): presence, list
   changes and friends chat. Chat is live only, never stored; the service
   cleans it as the game does (200 characters) and leaves word filtering to
   the reader's client. Limits: chat 5 at once then 1 a second, 40 socket
   messages in 10 s (more closes it), 20 friend requests an hour, 4 sockets
   an account. Blocks are secret: requests between a blocker and the
   blocked answer "sent" and go nowhere, and a block ends any friendship
   and requests between them. Presence is where the client says it is;
   the server's name is shown only for approved servers. "Appear offline"
   hides you from friends and refuses chat to you. Seasons are calendar
   quarters in UTC ("2026-Q4"), worked out by the service; heartbeat
   replies carry the season and its end. Mbed TLS now has threading on
   (pthreads, or SRW locks on Windows) since the socket and HTTPS run on
   separate threads. Protocol 16 adds `BlockList` (the signed-in player's
   blocked account ids, at most 1000), which a server with accounts
   enforces: a blocker doesn't get the blocked player's room or team chat,
   a DM to someone who blocks you looks sent but isn't delivered, and you
   can't DM someone you block. Game servers keep the seasonal DM list
   (`dm_contacts.json`, or `--dm-contacts FILE`; saved every 30 s and at
   shutdown): a DM to a player in another room goes through if they have
   messaged you this season, and the list starts over when the season
   changes. The client has a friends window (F9, Friends in the Esc menu
   and on the main menu's account strip): friends with where they are,
   requests both ways, blocks, appear offline, and a conversation per
   friend; friends' messages also show in the chat feed. Signed in on a
   server with accounts, `/block` and `/unblock` act on the account, and
   `/friend NAME` asks someone. Tests: in the service, request, accept,
   decline and unfriend, mutual requests, blocks both ways and kept
   secret, presence (named, unapproved and hidden servers, leaving), chat
   rules and limits, the friend request limit, and seasons; in the game,
   block lists, block enforcement in rooms and DMs, seasonal DMs across
   rooms and their reset, and the contact file. A friends run (two
   accounts: request, accept, presence, chat, block) against a local
   service runs when `TG_CENTRAL_URL` is set.
6. **Seasons, results and ranks**: seasons as fixed windows; game servers
   report signed match results, accepted only for players who joined with a
   valid ticket and only after plausibility checks (match length, scores,
   player counts). Stats and a rank per season, a limit on the rank gained
   through any one server, every result stored with its server, and
   recalculation after a server is revoked. Stats and leaderboards in the
   client. Tests: results accepted and refused, the per-server limit, and
   recalculation.
   *Done:* ranks are a skill rating per season: pairwise Elo starting at
   1000 (K 32; in FFA every other player is an opponent, in team modes the
   other teams' players, compared by team score), with tiers Bronze
   (under 950), Silver (under 1100), Gold (under 1250), Platinum (under
   1400) and Diamond, shown after 5 placement matches. The service now
   records every join ticket it issues (`004_results_and_ranks.sql`), and
   game servers report each finished FFA, TDM or CTF match, signed, to
   `/servers/results` (retried for 10 minutes if the service is away). A
   report is refused if it is implausible (length 30 s to 3 h, ended within
   the last 15 minutes, at most 64 players, kills, deaths, captures and
   score within what the time allows) or comes from a server that isn't
   approved; each player must have a ticket the service issued for that
   server and account around that time, and players without one are left
   out. A player counts if in the match at least half of it, and a match
   counts only with two such signed-in players (on two teams in team
   modes); bots never count. Every counted result is stored with its
   server and each player's part. Gains through one server count in full
   up to 200 a season and a quarter past that; losses always count. When
   an admin revokes (or approves again) a server, its seasons are replayed
   from the stored results without it, and `recalculate SEASON` does the
   same on demand. `/stats/seasons`, `/stats/leaderboard` and `/stats/me`
   serve the numbers. Heartbeats name the signed-in accounts and their
   replies carry those players' tiers; protocol 17 puts the tier on each
   tank, so it shows beside names on the scoreboard. The client has a
   Stats window (main menu and Esc menu): your season's rating, tier,
   place and totals, the top 100 with your row, and past seasons. Tests:
   in the service, Elo, the limit, tiers, plausibility, results counted,
   not counted, duplicated and refused, leaderboards and tiers in
   heartbeats, and revocation; in the game, a match's report (a player who
   left and came back is one entry), tiers on tanks and in snapshots, and
   the report's JSON. The live run against `TG_CENTRAL_URL` also fetches
   stats.
7. **Moderation and launch hardening**: reports from players, mutes and
   bans (game servers learn of bans through heartbeat replies and drop
   banned players), admin tools behind a passkey with an audit log, abuse
   limits per account and per address (sign-ups, joins, friend requests,
   chat, applications). Fuzzing with address and undefined-behaviour
   sanitizers in CI for every message, the handshake and the map and model
   parsers; dependency updates and secret scanning; encrypted off-site
   backups with a tested restore; monitoring and alerts; the written plan
   for a leaked key or a breach. Then attacks on our own staging copy and
   an outside review of sign-in, tickets and the handshake before anything
   goes public. Hosting (DDoS protection that passes WSS, UDP flood
   filtering) is chosen here.
   *Done (code; the operations are written up for launch):* players report
   others in a game with `/report NAME CATEGORY [details]` (protocol 18,
   `ReportPlayer`); the game server keeps each player's received chat in
   memory for two minutes (50 lines at most) and sends the report, signed,
   to `/servers/reports` with the reported player's lines that the reporter
   saw. The service takes it only if both players had tickets for that
   server in the last day, keeps only those lines (90 days), and limits
   reports to 10 an hour per player, counting a repeat within ten minutes
   once; `/reports` takes reports from outside a game. Mutes and bans are
   account-wide, timed or until lifted, with a reason the player sees: a
   ban deletes the account's access tokens, refuses refresh (`403 banned`,
   with the reason and end time, shown by the client), sign-in, tickets and
   friends, and closes the friends socket; a mute refuses friends chat.
   Heartbeat replies name the mutes and bans of the server's players, so
   game servers drop banned players and silence muted ones within one
   heartbeat. Admins use a private admin page on its own port (loopback,
   reached by SSH tunnel), signed in with a passkey (WebAuthn, Fido2NetLib)
   enrolled through a one-time link from `tankgame-admin add-admin`; it
   lists reports with their chat, looks up accounts, mutes, bans and lifts,
   decides on servers and shows the audit log, which records every admin
   and admin-tool action. Abuse limits: 5 sign-ups and 10 server
   applications per address a day (kept in memory only), 10 claim attempts
   per account a day and 20 join tickets per account a minute, beside the
   existing rate limits. Fuzzing: `fuzz/` has libFuzzer targets for every
   message, a server's whole packet handling, the handshake, snapshots,
   tickets, maps and models, built with ASan and UBSan throughout
   (`premake5 --fuzz`, `tools/fuzz.sh`), run in CI on each push. CI also
   runs the service tests against PostgreSQL, fails on vulnerable NuGet
   packages and scans for secrets (gitleaks); Dependabot updates NuGet and
   actions. `docs/OPERATIONS.md` compares hosting, and has the encrypted
   off-site backup and restore runbook, monitoring and alerts, the leaked
   key and breach plans (`rotate-ticket-key --now` added for a leak) and
   the launch checklist: staging attacks and the outside review happen
   there, before anything goes public.

*Not in Phase 9:* voice chat, clans, match history pages, a web site for
accounts, and the web client (it waits for SDL's WebGPU backend).

**Phase 10 — Integrated editor** (planned in detail below)
- Map editor: place, transform and edit entities and prefabs; edit components; play-test.
- Model inspector and setup: collision volumes, attachment points (turret, muzzle).
- Visual node-graph editor with validation and debugging against a local server.

*Decisions (Phase 10 planning):* the editor is its own program
(`src/editor`), built on the client's renderer, Dear ImGui panels (docking,
with ImGuizmo for the handles) and the sim code, so the game client stays
small. (Milestone 1 used RmlUi panels; milestone 2 moved the editor to
Dear ImGui: a stylesheet UI was the wrong tool for an editor's dense,
dockable panels, and the full-window document swallowed the view's mouse
input.) Play-testing compiles the map, starts
a local no-auth server with it and opens the game client joined to it.
A model's collision volumes and attachment points are kept in a sidecar file
beside it (`tank_medium.model.json`); the .glb is never rewritten, and
collider nodes already in a .glb still work. Script debugging is a live
trace (nodes light up, pins show their last values) with breakpoints that
pause one room's scripts for stepping, on local no-auth servers only.

1. **Editor shell**: a window with the renderer and RmlUi panels (outliner,
   inspector, asset browser, log), a fly and orbit camera, opening and
   saving map JSON (unknown fields kept, so files round-trip), selection by
   clicking (picking against the same collision shapes the sim uses), and
   undo and redo for every change. Tests: map files round-trip unchanged;
   undo and redo restore exactly.
   *Done:* `editor [MAP]` opens a map or prefab. The file is kept as
   key-ordered JSON (`src/edit/MapDocument`), so saving writes back exactly
   what was loaded, unknown fields and line endings included; every edit is a
   list of changes at JSON pointers, undone and redone as one step, and the
   title marks unsaved changes (asked about on New, Open and quitting). The
   view is the map loaded by the game's own loader (`ParseMap` now also says
   which file entity each loaded one came from), drawn with the client's
   colours (`render/MapDraw`); clicking picks against the sim's collision
   shapes, with markers for spawns and pickups, and a click on any piece of
   a prefab instance selects the instance. Orbit (right drag, WASD QE to
   fly), pan (middle drag), zoom, frame (F) and whole map (H). Panels:
   entities with a filter, prefabs and models, an inspector for name,
   position and yaw (components are milestone 2), status and the log. A map
   that stops loading keeps its last good view and says why.
2. **Map editing**: place entities, prefabs and models from the asset
   browser; move, rotate and scale gizmos with grid and angle snapping;
   multi-select, duplicate, delete; an inspector for every component,
   generated from one component schema (which the map loader checks too);
   map header and team settings; live validation with mapc's checks
   (errors listed and selectable). Prefabs: edit one in place, make one from
   a selection, and see instances update. Tests: the schema matches the
   loader; edits produce maps that load and compile.
   *Done:* the editor's UI is now Dear ImGui with docking, laid out after
   the synapse editor: entities and Add on the left, the inspector on the
   right, problems and the log under the viewport (View > Reset layout puts
   it back). The map is drawn under ImGui into the viewport's rectangle.
   Camera: right drag orbits (WASD QE fly while held, Shift faster), middle
   drag pans, Alt+left drag orbits, the wheel zooms, F frames, H shows the
   whole map. Add: drag an entity kind, prefab or model into the view (a
   preview shows where it lands, on the grid), or click it and then click
   in the view (Shift keeps placing, Esc stops). ImGuizmo handles move
   (W), turn about the vertical (E) and resize shapes and triggers (R),
   snapped to the grid and angle step (G or the toolbar; Ctrl turns
   snapping over); one drag is one undo step. Ctrl and Shift clicks
   multi-select; Ctrl+D duplicates, Delete deletes (triggers lose the
   deleted movers). The inspector is built from one component schema
   (`sim/MapSchema`; tests hold its limits to the loader's): the map
   header and size, per-team spawn and flag counts, and every component's
   fields, mover keys and a trigger's movers. Problems run mapc's checks
   (parse, manifest, compile) plus warnings (outside the area, no spawns,
   two flags for a team, flags without spawns); clicking one selects its
   entity. Prefabs: Make prefab writes the selection to `data/prefabs` and
   leaves one instance; Edit prefab opens it in place, and going back shows
   every instance changed.
3. **Play-test**: one key saves, compiles, starts a local no-auth server with
   the map (mode, teams and bots chosen in the editor) and opens the client
   joined to it; saving again reloads the room. Server log in the editor's
   log panel. Tests: a map made in the editor plays through a local server.
   *Done:* F5 (or Play in the viewport's toolbar or the Play menu) checks
   the map with mapc's checks, saves it and starts `server --no-auth
   --watch-maps` on it as a child process (no console window), with the
   mode, teams, bots, bot skill, name and port from the Play-test panel;
   once the server listens, the client opens joined to it. Watching, the
   server reloads the room half a second after its map file changes and
   holds still: the room is built again from the same rules and its
   players move into it, loadouts kept (as a room move, so the client
   downloads the new map). A save that doesn't load leaves the room as it
   was. The console's new `reload [ROOM]` does the same by hand. While it
   runs, F5 or any save reloads the room; a closed client is opened again
   on F5; Shift+F5 stops both (the server is asked to quit first). The
   server's and client's output goes to the Log panel, which can show or
   hide editor, server and client lines; a server that stops before it
   listens says why in the status. A new map is saved first (Save As, then
   it plays). Reload prefabs and models moved to Ctrl+R.
4. **Model inspector**: open a .glb; node tree, materials and bounds; add and
   edit collision volumes (box, ramp, cylinder, as `sim::CollisionShape`)
   and attachment points (turret pivot, muzzle, others named freely), saved
   to the model's sidecar JSON. The sim and the renderer read the sidecar
   (it overrides collider nodes in the .glb), and it travels with the model
   in content downloads (hashed in the manifest). Chassis defs take the
   turret pivot and muzzle from it. Tests: sidecars round-trip; colliders
   from a sidecar collide as from nodes; the manifest includes them.
   *Done:* the sidecar is `<model>.model.json` beside the .glb (`format`,
   `colliders` as boxes, ramps and cylinders with position and yaw, and
   `points` by name); `sim::LoadModelSetup` reads it and the .glb is never
   rewritten. A `colliders` list, even an empty one, replaces the .glb's
   `col_` nodes wherever models collide (maps compiled by mapc or a server,
   the editor). Compiled maps list a model's sidecar as its own asset
   (kind `ModelSetup`, hashed and sized), servers send it in content
   downloads and clients check and cache it like the model (protocol 19).
   A chassis's turret pivot is its model's `turret` point, and its muzzle
   length runs from there to the `muzzle` point; chassis.json's values stay
   the fallback, and sidecars are part of the content hash. The renderer
   needs nothing from the sidecar: colliders are never drawn in the game
   and points reach it through the chassis defs. In the editor, File > Open
   model (or "Inspect model" on a model in the Add panel or the Entities
   list, or `editor some.glb`) parks the map as for a prefab: the panels
   show the node tree, colliders and points; the inspector the model's
   size, bounds, triangles, materials and which chassis use it; colliders
   and points are added from the Add panel, moved, turned and resized with
   the handles or the inspector, with undo, and saved with Ctrl+S. X-ray
   draws the model see-through. "Edit them in the setup" copies the .glb's
   colliders into the sidecar; "Use the .glb's colliders again" drops them.
   The Problems panel checks the setup as the game would load it.
5. **Node-graph editor**: a canvas with pan and zoom; a searchable node list
   from the script registry; typed pins (colours by type), links checked as
   they are drawn; literal values edited on pins; comments and groups;
   live validation with scriptc's checks; graphs saved as today's JSON with
   editor positions (unknown fields kept). Tests: graphs round-trip; every
   registry node can be placed; invalid links are refused.
   *Done:* File > Open script (or New script, "Edit the map's script", the
   map inspector's Script row, or `editor some_script.json`) parks the map
   and makes the viewport a canvas (drawn with ImGui's draw lists, no node
   library): wheel zoom about the mouse, right or middle drag to pan, a grid
   that snaps. Nodes come from the Add panel (by category, searchable,
   dragged or clicked in) or a right-click palette; variables have Get and
   Set entries. Pins are coloured by type (exec triangles, lists squares)
   and take wildcard types from the checker. A link is checked as it is
   drawn by `edit::LinkGraphPins`: refused if the graph with it has an error
   the graph without it hadn't, so the reason is scriptc's own; a data input
   or exec output that has a link has it replaced; a link dropped on the
   canvas opens the palette filtered to nodes that can take it and links
   the new node. Literals are edited on the pins (a popup) or in the
   inspector, with team, entity (from the parked map) and option lists.
   Comments frame groups: moving one moves the nodes inside it; they and
   node positions are kept in the file in fields the game ignores, and
   unplaced graphs are laid out by link depth (`script::LayoutGraph`, shared
   with `scriptc --diagram`). The inspector edits the script's name,
   description and variables (renaming one renames it in its nodes), and a
   node's id, variable and inputs; the Problems panel and the toolbar show
   the checker's diagnostics as you edit. Undo, delete, duplicate, select
   all and frame work as for maps.
6. **Script debugging**: the editor connects to a local no-auth server's
   debug port and picks a room; the server streams which nodes ran and
   their pin values (sampled, capped); breakpoints pause that room's
   scripts at a node, then step, step over and continue; the room's
   simulation waits while paused. Refused on servers with accounts.
   Tests: traces and breakpoints against a scripted room in-process.
   *Done:* `server --debug-port N` (only with `--no-auth`; the editor's
   play-test passes its port + 1) takes encrypted JSON messages from one
   editor per room (`src/game/ScriptDebug.h` lists them). The VM calls a
   `script::Debugger` before and after each node; `script::DebugSession`
   counts runs and keeps each node's latest pin values (sent every 0.1 s,
   at most 200 nodes, values cut to 80 characters) and decides where to
   stop. A pause doesn't block a thread: the paused run's frame is kept
   like a delay, events and timers raised meanwhile are queued in order,
   and `World::Step` returns early, so the room's simulation and clock
   wait while it still sends snapshots and keeps its players. Step goes to
   the next node, step over to the next non-pure node at the same or a
   shallower depth of the same run, continue to the next breakpoint.
   Hooks answer mid-simulation and never pause (a breakpoint there is
   reported once). The editor's Debug panel follows the play-test
   (connects and attaches by itself) or any local server; the graph shows
   run glows, counts and output values, breakpoint dots, the paused node
   and its inputs; F9/F8/F10/F11. `--watch-maps` now also reloads a room
   when one of its scripts is saved, and the debugger follows the new
   room. Tests: traces, breakpoints, stepping, pause, detach, one editor
   per room, version and room errors, queued events, reload on a script
   save.
7. **Content and playtest**: build a new map, set up a model and write a
   mode script entirely in the editor; docs (`docs/EDITOR.md`); Windows and
   Linux.
   *Done:* Crossroads (`data/maps/crossroads.json`, 140 m, four roads
   round a central tower) was placed in the editor. Its bunker prop's
   geometry comes from `make_props.py` (which now builds just the props
   named after `--`); its seven colliders were set up in the model
   inspector (`bunker.model.json`). Its map script, the Juggernaut
   (`data/scripts/maps/crossroads.json`), was drawn in the graph editor: the
   first kill crowns the killer, destroying the Juggernaut takes the crown
   and a bonus point, and its own kills repair it. A test plays it through.
   Fixes from the walkthrough:
   - a link is no longer refused for leaving another input to fill (a
     tank into one side of Equal);
   - Enter in the node list adds the best match;
   - Ctrl+A and Edit > Select all select in whichever mode is open;
   - a click on a number field types into it;
   - team fields are lists of team names;
   - Save As names a new map's file after it;
   - shrinking the window no longer trips SDL's viewport checks.
   `docs/EDITOR.md` is the editor's guide, with this walkthrough.

*Not in Phase 10:* editing terrain or meshes (models come from Blender or
similar), texture painting, the editor in the web build, collaborative
editing.

**Phase 11 — Visual polish and release**
Decided: the renderer goes PBR with shadows and post-processing (HDR, tone
mapping, bloom, FXAA, SSAO, dynamic lights from muzzle flashes and
explosions, hit decals), with quality presets. Tanks use the modular textured
kit from `tools/blender/exports`, assembled per tank from its loadout. Sound
becomes real CC0 effects (no music). The game ships as a Windows zip and a
Linux tarball; servers stay on Docker (`docs/OPERATIONS.md`).

1. **Renderer foundation**: vertices gain UVs and tangents; glTF materials
   (base colour, metallic-roughness, normal, occlusion and emissive maps,
   with their factors) load from the .glb and upload with mipmaps; untextured
   models keep working from their factors alone. Rendering moves to an HDR
   target with a tone-mapping pass, colour-correct (sRGB in, sRGB out). The
   map's grid material stays. Tests: material parsing from glTF (embedded
   and factor-only); every shader compiles for D3D12 and Vulkan.
   *Done:* `render/ModelData` reads a .glb into memory (nodes, meshes with
   UVs, tangents generated when absent, metallic-roughness materials, PNG
   images decoded by SDL); other image kinds or outside files in downloaded
   content fall back to the factors with a warning. The renderer gains
   textures (mipmapped on the GPU, sRGB for colour) and materials, bound per
   draw batch (opaque draws are grouped by material, then mesh). The world is
   lit in linear light into an RGBA16F target, then tone-mapped onto the
   window (Khronos PBR Neutral, `exposure` scales it); HUD rectangles and the
   UI layer draw after it, unchanged. The lighting itself stays the old
   model, now with normal, occlusion and emissive maps; GGX is milestone 2.
   Generated meshes get UVs and tangents. `tools/compile_shaders.py --all`
   builds both formats on any platform; `tests/test_render.cpp` uses it.
2. **PBR lighting and shadows**: metallic-roughness shading (GGX); ambient
   from a procedural sky (environment and irradiance prefiltered at
   start-up); the sun as a directional light with cascaded shadow maps
   (stable cascades, filtered edges), the map's instanced geometry and the
   tanks casting. Quality presets (low, medium, high) set shadow size,
   cascades and distance, in the options menu. Tests: cascade splits and
   their fit to the view; shadows draw within the frame budget.
   *Done:* `render/Sky` makes the sky from the map's colour and the sun:
   radiance (a gradient and a glow around the sun), its irradiance as SH9,
   and a 32-texel cube prefiltered for GGX (6 roughness levels), all on the
   CPU when the sky changes. `render/Shadows` splits the view (practical
   splits), fits each cascade to a sphere around its slice snapped to whole
   texels, and culls casters against the slice's own light-space box (with
   a 50 m reach towards the sun). The frame: the shadow atlas (cascades side
   by side, depth-biased), then the sky (`sky.hlsl`) and the world into the
   HDR target, then tone mapping and the HUD (`overlay.hlsl`). `world.hlsl`
   shades with GGX (height-correlated Smith, Schlick), 3x3 filtered shadow
   taps that fade out at the shadow distance, the SH9 ambient and the
   prefiltered reflections (Karis' environment-BRDF fit); fog fades to the
   sky. Presets: low 1024 px x 2 cascades to 60 m, medium 2048 x 3 to
   100 m, high 2048 x 4 to 150 m; there is no options menu, so the in-game
   menu gained "Graphics: <preset>", which cycles and is kept in
   settings.json (`graphicsQuality`). The budget test: 2,500 casters over a
   200 m arena draw about 1.5 times per caster in range at high, fewer
   lower down; draw calls stay one per mesh per cascade.
3. **The tank kit, by loadout**: the kit's models move into `data/models/`
   (which files, and their size, agreed first). `data/defs/visuals.json`
   maps each chassis to a hull, each weapon and accessory to a kit part
   (shared parts where the kit has none), and each part to a mount point.
   Mount points are named points in the hulls' setups, made in the model
   inspector. Each tank is assembled from its loadout, as snapshots already
   carry it; turret and barrel follow the aim. Team colours tint a mask
   channel. Content downloads and hashes carry the new models. Tests: every
   chassis, weapon and accessory has a visual; assembly picks the right
   parts and mounts; the manifest includes them.
   *Done:* 24 kit files (9.1 MB) in `data/models/{tanks,weapons,accessories}`:
   the light_4x4, medium_camo and heavy_b50 baked hulls, the ten weapons and
   eleven accessories (not the spare wheel, the alternate hulls, the
   mobility parts or the loose textures); the placeholder tanks are gone.
   `defs/visuals.json` (a defs file, so in the content hash) names each
   chassis's hull (with a yaw, as the kit faces -Z, and a scale: the light
   hull is drawn at 0.85 to fit its hitbox), each weapon's and accessory's
   part, and the mounts (which node each rides on, and a size). Hull sidecars
   (`tanks/*.model.json`) hold the mount points: main, alt, turret_top,
   turret_back, turret_left, turret_right, front, rear and deck, plus
   "turret", which sets the chassis's turret pivot. No "muzzle" point: the
   kit's barrels would push shots a metre further out and through thin
   cover, so muzzle lengths stay chassis.json's. `sim/Visuals`
   `AssembleTank` puts the main weapon on "main" (it replaces the hull's own
   barrel), the alt on "alt", and each accessory on the first of its mounts
   still free. The client draws the hull with its turret turned straight to
   the aim (the baked turrets are modelled a few degrees off) and each part
   on its node. The kit has no mask channel, so team colours repaint the
   armour: where a baked hull's metallic map says paint, and the kit parts'
   materials named "Armor_*"; free-for-all keeps the kit's own colours.
   Servers list the kit's models in the content manifest; clients key
   loaded models by hash, so two servers' versions don't mix.
4. **Post-processing and effects**: bloom; FXAA; SSAO; short-lived point
   lights from muzzle flashes, explosions and burning wrecks (a capped
   list); hit decals (a pool that fades); each with a switch, and the
   presets set them. Tests: the light and decal pools stay capped; the
   frame stays in budget at high with 32 tanks firing.
   *Done:* `render/Effects` holds the switches, the presets (low: FXAA and
   decals; medium: also bloom and lights; high: also SSAO), a light pool
   (64, each fading; a burning wreck flickers for 6 s) and a decal pool
   (128 scorches, 20 s, fading over the last 6, oldest replaced first). The
   world shader takes the 16 lights that matter most to the view. The depth
   buffer is kept for reading: half-size SSAO with a depth-aware blur
   darkens the lit scene, then the decals are drawn over it as cubes that
   rebuild each pixel's position from depth (a noisy radial scorch). The
   transparent pass follows; bloom is a 13-tap downsample chain (Karis
   average on the first step) and a tent upsample, mixed in before tone
   mapping; FXAA runs on the tone-mapped image. The in-game menu has a
   switch for each effect under Graphics; switching one apart from the
   preset is saved, and choosing a preset clears it. The budget test runs a
   minute of 32 tanks firing four shots a second: the pools stay capped, the
   shader gets 16 lights, the decals stay one instanced draw, and the CPU
   side costs well under a millisecond a frame. GPU time can't be measured
   without a window; milestone 6 adds the on-screen timings.
5. **Audio**: real sound effects from CC0 sources (each download asked
   first, with its licence recorded), in `data/sounds/`, decoded by a
   vendored decoder; several variations per sound; mixer buses (effects,
   engines, interface) with volume settings; engine loops per chassis.
   Sounds are client-side only (not in the content hash). Tests: every
   sound event has a file; the mixer stays within its voice cap.
   *Done:* 66 CC0 recordings from four OpenGameArt packs (Kenney's Sci-Fi
   and Interface Sounds, rubberduck's bangs and metal hits), kept by pack
   under `data/sounds/` with `LICENSES.md`; stb_vorbis 1.25 decodes them
   at start-up to 48 kHz mono, trimming leading silence. `sounds.json`
   lists each sound's recordings (3 to 10 per effect, never the same one
   twice running, with a little random pitch), its volume, pitch, length
   and bus, and one engine loop per chassis (made seamless with a
   crossfade). `audio/Mixer` is apart from the device so it can be tested:
   48 one-shot voices (a new sound replaces the quietest if it is louder)
   and 8 engine loops (the local tank's, then the nearest others' within
   90 m, gliding in pitch and level with speed), on effects, engines and
   interface buses. The in-game menu sets the master and each bus volume
   in steps of 10%, saved in the client settings; menu buttons click.
   No real tank engine was found under CC0, so the loops are Kenney's
   low sci-fi engines pitched per chassis.
6. **Performance**: CPU and GPU timings on screen (a debug overlay), with
   budgets: 60 fps at high on a mid-range GPU with 32 tanks, the server's
   tick within budget with 32 players and bots. Fix what the measurements
   find (culling, batching, shadow casters, allocations). Tests: the
   server's tick time with 32 bots stays under budget in Release.
   *Done:* `core/FrameProfile` times named sections of each frame (average
   and worst over a second); the client times its network, simulation,
   scene, UI and renderer work, and P (or `--perf`) shows them on the HUD
   with fps, draw calls, culled draws, lights and decals. SDL_GPU has no
   timestamp queries, so the GPU's share is measured once a second: that
   frame is sent in parts (shadows, scene, post-processing, window and
   UI), each waited for on a fence; it isn't counted in the frame figures.
   Measured on an RTX 3060 Laptop GPU, at high, in a 32-tank room (31
   bots, Release, 1280x720 window): 144 fps, 6.9 ms a frame (worst 9.5),
   GPU about 4.8 ms. Fixed from the measurements: the renderer drew every
   opaque draw in the map (now culled to the view: 616 of 912 left out
   there) and the HUD re-evaluated every binding each frame (now only
   changed ones: UI 1.7 ms to 0.7 ms). The server was already in budget;
   a Release-only test holds it there: 32 bots on Gatehouse tick in 1.4-1.6
   ms on average, under 7 ms at the 99th percentile (budget 16.7).
7. **Packaging and release**: `tools/package.py` builds the Windows zip and
   the Linux tarball (client, editor, server, tools, data, licences and
   third-party notices, a README for players), stamped with the version;
   a clean-machine check on each; `docs/RELEASE.md` is the release
   checklist (version, changelog, packages, Docker images, central service
   migrations). Tests: the package script's file list; the packaged client
   starts and joins a local server.
   *Done:* `tools/package.py` packages a Release build into
   `TankGame-<version>-windows-x64.zip` or `-linux-x64.tar.gz` (one folder:
   the five programs, SDL, shaders, data, the editor and scripting guides,
   a players' README, third-party notices with every licence text,
   VERSION.txt with the commit) and a `.sha256` beside it. The version is
   `core/Version.h`'s; a different `--version` is refused. Windows packages
   carry the Visual C++ runtime beside the programs; Linux binaries are
   stripped (19.9 MB, from 142.5) and need glibc 2.38 and GCC 13's
   libstdc++ (Ubuntu 24.04 and later). `package.py check` unpacks a package
   and checks it from a scratch folder: every library a binary imports is in
   the package or the OS (the clean-machine check: PE imports and ELF
   NEEDED read directly), mapc and scriptc check a shipped map and script,
   the server reports the version, and the client joins it and plays 600
   frames, all finding their data beside them. Both packages pass on this
   machine (Windows 11; Linux under WSL2 with WSLg). CI packages and checks
   each platform (without the client: no GPU) and keeps the archives for 14
   days. `docs/RELEASE.md` is the checklist (version and protocol,
   changelog, tests, packages, Windows Sandbox and a fresh Ubuntu VM, the
   central service's migrations and images, publishing with checksums);
   `CHANGELOG.md` starts with 0.0.1. Tests: `tools/test_package.py` (the
   file list on both platforms, nothing from the build or the developer,
   data equal to git's, leftovers skipped, executables and stripping, a
   missing program, the version stamp, every licence in the notices,
   archives, and the library readers). TankGame itself is under the
   zlib license (`LICENSE`), which the packages carry.

**Phase 12 — Script functions**

*Why:* most of the size of the shipped mode graphs is logic built more than
once: 46 of team deathmatch's 64 nodes work out who leads, twice. A function
is a graph with typed inputs and outputs, built once and used as one node.

*Rules:*
- **Kinds**: an action function has exec pins and does things; a pure one only
  works out values.
- **Calls copy the function in** at compile time, so the VM hardly changes.
  Inputs are read once, when the function is called; locals start over with
  each call. An early return works inside a loop, and a chain that ends
  without a return carries on in the caller with the outputs at zero or none.
- **Refused**: functions that call themselves, events and hook answers inside
  a function, gates and do-once nodes inside one (it is unclear whether calls
  should share their state), and wildcard pins in a signature.
  `flow.delay` is allowed in action functions.

*Milestones:*
1. ✅ **Format and checker**: `functions` in the script file, call nodes with
   pins from the signature, bodies checked like any graph, problems naming the
   function; `scriptc` lists and draws functions.
2. ✅ **Compiler and VM**: calls copied in (ids `call/node`), with caps on the
   total nodes, links and values; instructions for copying a value, calling
   and returning, which drops the loops and sequences the function was in.
   Tests: nested calls, early returns, delays, locals, hooks, budgets, size
   limits, damaged files.
3. ✅ **Stock modes**: the leader logic of `ffa` (`tank_leader`), `tdm` and
   `ctf` (`team_leader`, since shared: see 5) is a function, giving who
   leads (nobody, if the lead is shared) and the score. The scripts' own
   graphs went from 65, 64 and 111 nodes to 26, 29 and 76. Every match test
   passes unchanged, and old and new took the same actions in 100,000 random
   situations a mode. The script's part of a tick costs no more than before.
4. ✅ **Editor and debugger**: open a function from its call, edit its inputs,
   outputs and locals, turn selected nodes into a function; breakpoints work
   in every call, and traces and pauses say which call is running (editor
   and server must match).
5. ✅ **Shared function files** (`data/scripts/functions/`), imported by name and
   using only their own inputs and locals. `tdm` and `ctf` import
   `team_leader`. Function files import nothing themselves, and all names a
   script sees must differ. The editor opens, imports and makes them; a
   breakpoint in one stops whichever script calls it (debug protocol 3);
   `--watch-maps` reloads a room when one is saved.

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
| Radar spotting | Enemies seen by you or any teammate appear on your radar; only those you see yourself are drawn in the world |
| CTF flag carriers | Always on every radar |
| Firing (Phase 5) | Reveals a hidden shooter: on enemy radar for about 2 s, and heard by enemies within about 60 m |
| Jamming (Phase 5) | Hides you and nearby teammates from enemy radar (unless seen directly); jammed enemies lose sensors and lock-ons and get radar static |
| Map geometry (Phase 6) | Boxes for blockout plus glTF props; collision from authored primitives, never render meshes |
| Collision shapes (Phase 6) | Yawed boxes, ramps and cylinders |
| Content download (Phase 6) | From the game server over ENet, cached on the client by content hash |
| Dynamic map elements (Phase 6) | Movers (doors, lifts, platforms) and trigger zones; no teleporters yet |
| Audio | Basic positional SFX in the MVP (SDL3 audio + a small mixer, placeholder sounds). No music yet |
| Tank art (Phase 11) | The modular textured kit from `tools/blender/exports`, assembled per tank from its loadout |
| Audio (Phase 11) | Real CC0 sound effects, no music |
| Post-processing (Phase 11) | HDR, tone mapping, bloom, FXAA, SSAO, dynamic lights and hit decals, with quality presets |
| Shipping (Phase 11) | A Windows zip and a Linux tarball; servers on Docker |
| Script format | Node graphs saved as readable JSON files, edited visually. No separate text language |
| Script scope (Phase 7) | All game rules in script, CTF flags included; the engine keeps the mechanics and raises events |
| Script sources (Phase 7) | Shipped mode scripts, map scripts, and room override scripts |
| Script authoring (Phase 7) | Hand-written JSON plus a checker tool until the Phase 10 editor |
| Lobby (Phase 8) | A playable room on a real map (no scoring, no damage), with the room browser as an overlay |
| Room creation (Phase 8) | Permanent rooms from the server config, plus temporary player rooms within what the config allows |
| Client UI (Phase 8) | A main menu (connect, play offline, recent servers), room browser, create-room screen and leave room |
| Hosting | Self-hosted Linux VPSes, deployed as Docker images. The central service and the game servers run on separate machines |
| Central service stack | C# / ASP.NET Core with PostgreSQL, in Linux Docker containers, in this repo under `services/central/` (confirmed at Phase 9 planning; Nakama was the alternative) |
| Chat routing (Phase 9) | Game servers relay room chat and same-server DMs; cross-server friends chat goes directly between client and central service |
| Community servers (Phase 9) | Allowed once approved by an admin; each must have its own revocable access key. Marked in the server list |
| Join by address (Phase 9) | A shortcut: the central service validates the player and returns the server's current key and a join ticket. Only no-auth local servers skip it |
| Local servers (Phase 9) | Can run with no auth by an explicit option, mostly for debugging: joined by address, unlisted, no season results |
| Season ranks (Phase 9) | Results from official and approved community servers both count |
| Security (Phase 9) | The requirements listed under Phase 9 must be met before the central service or community servers go public |
| Phase 9 order | Chat on game servers first, then encrypted game traffic, then the central service (sign-in, tickets, friends, seasons, moderation) |
| Game traffic crypto (Phase 9) | libsodium: Ed25519 server identity keys, X25519 key exchange, XChaCha20-Poly1305, under the existing messages on ENet |
| HTTPS/WSS library (Phase 9) | IXWebSocket over mbedTLS, for the client and game server |
| Encryption (Phase 9) | HTTPS/WSS for all central service traffic; client to game server traffic encrypted over ENet; short-lived join tickets instead of sending login tokens to game servers |
| Pickups | Defeated tanks drop armor/ammo (drop rates drafted with the other stats). Maps can also place pickup spawners with per-spawner respawn timers |
| Team / timeline | Solo developer (plus Claude), no deadline: phases are ordered, not dated |
| Client scripting | None for now; node-graph scripts run on the server only |
| Name & art | A working codename (`TankGame`) with simple placeholder models; the real name and art come later |

## 4. Remaining issues in the GDD
1. **Scout preset**: Improved Motors is in the Active column but is a Passive accessory. Plan: treat it as Scout's one Light slot.
2. **Light chassis** has one slot ("Passive or Active"); preset tables should show a single accessory column for Light.
3. Section numbering has two "2.2" sections.

## 5. Still open
- Hosting providers: DDoS protection in front of the central service (it must pass WSS), and UDP flood filtering for game servers.
