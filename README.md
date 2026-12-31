# TankGame

Working codename for a modern multiplayer 3D tank combat game. See [PLAN.md](PLAN.md) for the roadmap and design decisions.

This codebase is the cummulation of all my ideas for a multiplayer tank game. AI has allowed me to implement many of these ideas in my spare time.

## Requirements
- **Windows:** Visual Studio 2026 or 2022 (C++ workload), CMake 3.24+, Python 3.
- **Linux:** GCC 13+ or Clang 17+, CMake, Ninja, Python 3, and SDL3's [build dependencies](.github/workflows/ci.yml).

All libraries are vendored in `vendor/`. Premake and DXC are in `tools/bin/windows/` and `tools/bin/linux/` (premake 5.0.0, DXC 1.10.2611); a `premake5` or `dxc` on PATH also works.
Shaders (`src/render/shaders/*.hlsl`) are compiled to DXIL and SPIR-V by `tools/compile_shaders.py` as part of the client build.

## Build
```
python tools/bootstrap.py          # builds SDL3 once, then generates build/TankGame.slnx (VS 2026; TankGame.sln for VS 2022) or makefiles (Linux)
```
- **Windows:** open `build/TankGame.slnx` in Visual Studio, or run `msbuild build/TankGame.slnx /p:Configuration=Debug /p:Platform=x64`.
- **Linux:** `make -C build config=debug -j$(nproc)`.

Linux builds and runs under WSL2 (Ubuntu 24.04; the client uses WSLg and Vulkan).
Install the SDL3 build dependencies listed in `.github/workflows/ci.yml`, copy the
tree into the Linux file system (building on `/mnt/c` is very slow), then run the
bootstrap and `make` as above.

Binaries go to `bin/<system>-<config>/`.

On Windows, `build.bat` does both steps (bootstrap, then MSBuild):
```
build.bat                  # Debug
build.bat release test     # Release, then run the unit tests
build.bat all rebuild      # clean build of Debug and Release
```

The browser version ([docs/WEB.md](docs/WEB.md)) plays Solo, against bots, and online on servers that take
players in browsers: `play_web.bat` builds it with Emscripten and serves it on localhost.
`python tools/package.py web` packages it for a web server.

### Playtest (Windows)
`playtest.bat` starts a server with bots in its own console window, then a client
connected to it, named after your Windows user. Close the server console to stop it.
```
playtest.bat                              # capture the flag on twin_bases, 7 bots, Release build
playtest.bat tdm 11                       # team deathmatch with 11 bots
playtest.bat ffa 5 proving_ground debug   # mode, bots, map, build
playtest.bat ctf 7 gatehouse              # doors, lifts and moving cover
```
Extra options go through environment variables, e.g. `set SERVER_ARGS=--time-limit 5`,
`set CLIENT_ARGS=--preset sniper`, `set PORT=27651`.

`play_online.bat [debug|release]` builds the game and starts the client on the public
master server, `https://tanks.realmsofslop.com`.

## Run
```
server --no-auth | --central URL [--server-name NAME] [--public-host HOST]   # one of these, always
server [--port 27650] [--workers N] --config FILE   # the lobby and rooms from a config file
server [--port 27650] [--room-name NAME] [--lobby-map NAME|FILE]
       [--map NAME|FILE] [--mode ffa|tdm|ctf] [--teams 1-4] [--friendly-fire]
       [--score-limit N] [--time-limit MINUTES]
       [--bots N] [--bot-loadout PRESET|CHASSIS] [--bot-skill training|easy|normal|hard] [--ticks N]
       [--min-players N]           # bots fill the room up to N while anyone is playing, and make way for players
       [--script NAME|FILE]... [--content-rate KB/S] [--max-per-address N] [--web-port N] [--web-url wss://HOST/PATH]
       [--identity FILE] [--dm-contacts FILE] [--watch-maps] [--debug-port N] [-v]
client [--preset scout|support|sniper|tank] [--chassis light|medium|heavy]
       [--main ID] [--alt ID|none] [--active ID|none] [--passive ID|none]...
       [--bots N] [--bot-skill easy|normal|hard]   (a match against bots, on --map in --mode; default tdm)
       [--offline] [--map NAME|FILE] [--mode ffa|tdm|ctf] [--autopilot] [--loadout-screen] [--no-sound] [--reticle hit|fixed|fixed:METRES]
       [--connect host[:port]] [--name NAME] [--room NAME] [--cache DIR] [--frames N] [-v]
       [--central URL] [--no-auth] [--claim-server CODE] [--no-remember]

# both accept a network-condition simulator (applied in each direction):
       [--sim-latency MS] [--sim-jitter MS] [--sim-loss PERCENT]
mapc MAP [-o FILE]                 # compile a map (a name in data/maps/ or a .json file) to a .tgmap
mapc --check MAP... | --info MAP   # compile without writing / print a map's contents, manifest and hash
scriptc --check SCRIPT... [--map MAP]  # check node-graph scripts (a name in data/scripts/ or a .json file)
scriptc --print SCRIPT             # list each event's chain as text
scriptc --diagram SCRIPT [-o FILE] # draw a script as an HTML page
scriptc --nodes [--json]           # list every node type (the scripting API)
editor [MAP]                       # the map editor (a map or prefab .json; none starts a new map); F5 play-tests
editor MODEL.glb                   # the model inspector: colliders and attachment points, saved to MODEL.model.json
editor SCRIPT.json                 # the node-graph editor for a script in data/scripts/; its Debug panel traces and breakpoints a running room's scripts
tests                              # doctest unit tests
```

Without arguments the client opens its main menu: your name and sign-in at the top, and
under them a play mode to choose. **Online** (where it starts) lists the servers, with
Quickplay to go straight to the game server on the account service's own host, and joining
by address below (recent ones are kept). **Bots** is a match against bots (the map, mode,
number of bots and their skill; the client runs the server itself, on 127.0.0.1 only, so
nobody else can join and no account is needed). **Solo** explores a map alone, against its
targets (practice, no match rules) or alone under a mode's rules. Your name, recent servers, crosshair choice and last
offline game are kept in `settings.json` in the user's app data folder (on Windows
`%APPDATA%\TankGame\TankGame\`). `--connect` goes straight to a server, and
`--offline`, `--map` or `--mode` straight into an offline game. To play over the
network from the command line:
```
server --no-auth --bots 3
client --connect 127.0.0.1 --no-auth --preset sniper

server --no-auth --map twin_bases --mode ctf --bots 7     # capture the flag
server --no-auth --config data/server.json                # a lobby and three rooms
client --connect 127.0.0.1 --no-auth --room "Gatehouse TDM"
```
A server either lets in only players the central service vouches for
(`--central URL`) or anyone who chooses "local server, no auth" (`--no-auth`,
for local play, bots and tests); it won't start without one of the two. On the
main menu, tick "Local server, no auth" to join such a server by address.
A server hosts several rooms on one port, each with its own map, rules, scripts,
bots and match clock, and always a **lobby**: a room on `proving_ground` (or
`--lobby-map`) in the `lobby` mode, where tanks fight but nothing scores and the
match never ends. With `--config FILE` the rooms come from a JSON file (format in
`src/game/RoomManager.h`; `data/server.json` is a sample) and newcomers land in the
lobby; without it, the flags describe one room (named `Main`, or `--room-name`)
beside the lobby, and newcomers land there. A room's `minPlayers` (`--min-players N`)
has bots fill it up to that many while anyone is playing; they make way as players
join and leave with the last one. `client --room NAME` joins a room by
name. Once connected, the room browser (F8, or Rooms in the Esc menu) lists the
server's rooms and moves you to one with a click; your name and build go with you,
and the new room's map is fetched if you lack it. F10 goes back to the lobby.
Create room in the browser opens a room of your own, with the maps, modes, scripts
and limits the server offers; others can join it, and it closes once it has been
empty for a minute. The config's `playerRooms` says what players may open (see
`src/game/RoomManager.h`), or `"playerRooms": false` turns it off. A room's `weapons` in
the config changes weapon values there only, such as `"weapons": { "cannon": {
"damage": 60 } }` (see `docs/guides/WEAPONS.md`). Rooms tick in
parallel on worker threads, one per core less one by default (`--workers N`; 0
ticks them in turn on the network thread). Log lines from
a room start with its name.

Players chat with Enter: to the room, or `/t` to the team, `/msg NAME` (or `/msg
"Two Words"`) to one player in the room and `/r` to reply. `/block NAME` hides a
player's chat (kept in the settings file; signed in on a server with accounts,
the block is your account's and the server enforces it everywhere), and `/filter`
hides lines with filtered words instead of showing `***`. On a server with
accounts you can also DM a player in another room once they have messaged you
this season (the server keeps that list in `dm_contacts.json`, or
`--dm-contacts FILE`, and starts it over each season). The server cleans, caps, rate-limits and filters
chat and names (the word list is `data/chat/filter.json`). The server console
takes operator commands: `players`, `say TEXT`, `kick NAME|#ID [REASON]`, `mute
NAME|#ID [MINUTES]`, `unmute NAME|#ID` and `quit` (`help` lists them).
`--map` takes a name in `data/maps/`, a `.json` map (compiled at start-up) or a
`.tgmap` compiled by `mapc`. Clients don't need the server's map or props: on
joining they get a manifest (the compiled map and its models, by hash), use
their own `data/` where it matches, then their cache (the user's app data
folder, or `--cache DIR`), and download the rest from the server, at most
`--content-rate` KB/s each (default 256). The game rules (`data/defs/`) must
still match the server's.

A server takes at most 8 connections from one IP address (`--max-per-address N` to
change it, e.g. for a LAN party behind one router or many local test clients); any
more get no answer and fail to connect. Each address may also start only so many
connections in a short time (twice that number, then 2 a second), and a client
that floods the server, never says who it is, or stops answering is dropped. What
a player can and can't get away with is in `docs/OPERATIONS.md` ("Cheats and floods").

All game traffic is encrypted (libsodium). A server proves who it is with its
identity key, `server_identity.key` in its working folder (or `--identity FILE`),
made on first start; keep it private, and keep it across restarts and moves, since
players' clients remember it. The server logs its fingerprint; the client logs it
on joining, shows it in the room browser, and warns if a server it has played on
before comes back with a different key.

Accounts come from the central service (`services/central`, see its README).
Release builds use the public one, `https://tanks.realmsofslop.com`
(`DEFAULT_CENTRAL_URL` in `src/core/Version.h`); debug builds use none. `--central URL`
chooses another and is kept in the settings. The main menu offers Sign in with each
provider the service has (Discord, GitHub, Google). Signing in happens in your web browser;
the game never sees a password. It stays signed in between runs with a token kept
in Windows Credential Manager or the Linux Secret Service, and Sign out revokes it.
For development, `dotnet run` in `services/central` starts a local service with a
test provider that signs you in as any name: `client --central http://127.0.0.1:5080`.

Signed in, the main menu lists the servers the service knows (official ones
marked), and joining one, or typing an address, goes through the service: it
gives the client a join ticket, good for 60 seconds and for this one
connection, and the server's key, which the client then insists on. The server
takes your account and name from the ticket. To list a server, run it with
`--central URL` (and `--server-name NAME`; `--public-host HOST` if players reach
it by a name rather than the address it calls from). It prints a claim code;
its owner runs `client --central URL --claim-server CODE` signed in, and the
service's admin approves it (`services/central/README.md`). It is listed once
the service has checked it answers at its address, and stays listed while its
heartbeats come in.

Signed in, F9 (or Friends on the main menu or in the Esc menu) opens your
friends: who is online and where, requests to answer, blocks, "appear
offline", and a conversation with each friend, from anywhere, across servers,
through the central service. `/friend NAME` asks someone from the chat box.

Matches on a server with accounts count toward a seasonal rank (seasons are
calendar quarters). When an FFA, TDM or CTF match ends, the server reports it
to the central service; it counts if at least two signed-in players each
played half of it. The rating is a skill rating (starting at 1000), with tiers
Bronze, Silver, Gold, Platinum and Diamond after 5 placement matches; the tier
shows beside names on the scoreboard. Stats and leaderboards (main menu or Esc
menu) shows your season, the top 100 and past seasons.

On a server with accounts, `/report NAME cheating|chat|name|griefing|other
[what happened]` reports a player to the moderators, with their last two
minutes of chat that you saw. Moderators mute or ban accounts (with a reason
and usually an end time) on the central service's private admin page; a
banned player is told why at sign-in and dropped from game servers.
`docs/OPERATIONS.md` covers hosting, backups, monitoring and what to do after
a leak.
Without `--preset`, the client uses the chosen chassis' starter build, with any
`--main/--alt/--active/--passive` overrides; the build must pass the slot rules
(ids are the keys in `data/defs/weapons.json` and `accessories.json`). Bots cycle
through the presets and starter builds.

### Game modes
| Mode | Teams | Score | Default limit |
|---|---|---|---|
| `ffa` Free-for-all | 1 (everyone is an enemy) | +1 per kill | 20 points or 10 min |
| `tdm` Team deathmatch (default) | 2–4 | team +1 per kill, −1 per team kill | 50 kills or 10 min |
| `ctf` Capture the flag | 2–4 | team +1 per capture | 3 captures or 15 min |
| `lobby` Lobby | 1 | nothing | none: never ends |

Limits live in `data/defs/modes.json`; the rules themselves are node-graph scripts
in `data/scripts/modes/` (capture-the-flag tuning is the `ctf` script's variables); `--score-limit`
and `--time-limit` override them (0 = no limit), and `--teams 1` implies `ffa`.
When a limit is reached (or time runs out: the leader wins, ties are draws) the
match ends, everyone freezes and the scoreboard shows for a 10 s intermission,
then a new match starts with fresh scores, flags and pickups.
In capture the flag, drive over the enemy flag to take it and bring it to your own
flag base (the coloured pad) while your flag is at home. A carrier who is destroyed
drops the flag; touching your own dropped flag sends it home, and otherwise it goes
home after 30 s. Capture the flag needs a map with a `flag` base per team, such as
`twin_bases` or `gatehouse`. Bots raid, carry and defend (every third bot in a team guards the base).

Bots only shoot at enemies they can see, take a moment to react to a new one, turn
their turrets at a limited speed, aim with a wandering error and fire in bursts.
`--bot-skill` sets how well (default `normal`; `easy` reacts in about 1 s with wide
aim, `hard` in about 0.3 s with tight aim). `training` is for testing: about 2 s to
react, a slow turret, wide aim, short bursts and long rests, and a short range. For
playtests: `set SERVER_ARGS=--bot-skill training` before `playtest.bat`; the
editor's play-test settings offer it too.

Room rules are node-graph scripts (see `data/scripts/`). A room runs, in layers: the
mode's rules (`data/scripts/modes/<ffa|tdm|ctf>.json`), the map's script
(`data/scripts/maps/<map file name>.json`) if there is one, then each
`--script` given (a name under `data/scripts/` or a `.json` file), for example
`server --script examples/sudden_death`. Events run in every layer; for hooks (damage,
pickups, refits, ending the match) the last layer answers and can ask the one below.
Script messages show in the players' message feed; script errors go to the server log
(each at most every 10 s) and never stop the game. Offline play runs the mode's and
map's scripts too. Shipped: Gatehouse's map script makes its plateau a hill (tanks on
top score every 5 s), and Crossroads' makes the first killer the Juggernaut (destroy
it to take the crown and a bonus point; it is repaired with each kill); overrides `examples/kill_streak`, `examples/kill_points` (a kill
is worth 2) and `examples/sudden_death` (a level match plays on until someone leads).
[docs/SCRIPTING.md](docs/SCRIPTING.md) is the guide to writing your own; the editor edits them as node graphs
([docs/EDITOR.md](docs/EDITOR.md) is the editor's guide).
The server picks the map; the client loads its own copy and refuses to play if
its data (defs + map) hashes differently. Online, the window title shows
snapshot stats and the size of the last prediction correction.

### Client controls
These are the usual keys. Settings (on the main menu and in the Esc menu) changes
them, two to an action, with the mouse sensitivity and inverted mouse; its Video page
has full screen, vertical sync, field of view, graphics quality and effects, and its
Sound page the volumes. All of it is kept in `settings.json`. Keys go by their place on
the keyboard, so W, A, S and D stay together on every layout.

| Input | Action |
|---|---|
| W / S | Drive forward / reverse |
| A / D | Turn hull |
| Mouse | Aim turret and barrel |
| Left click | Fire main weapon |
| Right click | Fire alternate weapon (hold for Directional Shield) |
| Space | Active accessory: hold for most, press for Drone Turret |
| Tab | Loadout screen (Esc or Cancel closes it, Deploy applies) |
| Q (hold) | Scoreboard |
| B | Show or hide the score list (top right) |
| R | Crosshair: on what the barrel hits, or fixed at a distance along it (`--reticle hit\|fixed\|fixed:METRES` picks the start; fixed is 50 m unless given) |
| F1–F4 | Switch to the Scout, Support, Sniper or Tank preset |
| F5–F7 | Switch to the Light, Medium or Heavy starter build |
| Enter | Online: chat (`/help` lists the commands; Enter sends, Esc cancels) |
| F8 / F10 | Online: room browser / back to the lobby |
| F9 | Friends (signed in) |
| F11 | Full screen on or off |
| H | The controls, over the game; in your first match they come up by themselves until you have driven, aimed and fired |
| P | Performance overlay: frame and GPU timings, draw calls |
| Esc | Menu: resume, rooms, loadout, settings, leave room, disconnect, quit (Esc again resumes) |

When you join a match you wait above your spawn point, free to choose a loadout,
and spawn when you first fire. After that you respawn by yourself.

A loadout change applies at once before you spawn or inside your spawn zone, otherwise at your next
respawn. The loadout screen only offers parts the chosen chassis can mount, and a
pick that doesn't fit replaces the oldest accessory competing for the slot.
The HUD panel (bottom left) shows each weapon's cooldown and special ammo, the
active accessory's state, hit points and capacitor; messages (kills, pickups,
loadout results) appear top left. An orange
strip along the top means you are marked by a Target Designator; a purple one, that
you are jammed. Orange squares mark enemies your team has designated; red frames are
Enhanced Sensors contacts. Pickups: the green case with a cross is armor, the yellow crate of shells is ammo.
In team modes, tanks are tinted and carry a spinning arrow in their team colour (Red,
Blue, Green, Yellow). Explosions are particles (`src/render/Explosions.h`): a flash, a
fireball, smoke, sparks, debris and a shockwave along the ground; a destroyed tank
cooks off and its wreck smokes, and nearby blasts shake the camera. The bar at the top centre shows the mode, team scores (and whose flag
is out), the clock, and your rank in free-for-all. The list at the top right shows
every player's points, kills and deaths (the leaders and you, when there are more
than 12 players).

Sound effects (`data/sounds/`, CC0 recordings listed in `LICENSES.md`) are
positioned from the camera: weapons by type, impacts, explosions, pickups, flag and
match announcements, menu clicks, and the engines of your tank and those nearby.
The Sound page of Settings has the master, effects, engine and interface volumes.
`--no-sound` turns them off. P shows the performance overlay (`--perf` starts with it).

Set `SDL_GPU_DRIVER=vulkan` to force the Vulkan backend on Windows.

### Logs and crash reports
The client, server and editor each write a log file per run, named for the program,
the time and the process (`client-20261227-141252-1234.log`), in `logs` in the user's
app data folder (`%APPDATA%\TankGame\TankGame\logs`, or
`~/.local/share/TankGame/TankGame/logs` on Linux); `TANKGAME_LOGS` names another folder.
The newest 10 runs of each are kept, and the newest 10 that crashed; a log is at most
two files of 10 MB. The server prints players' chat on its console but not in the file.

A crash adds `.crash.txt` (what went wrong and the call stack) and, on Windows, `.dmp`,
a minidump: open it in Visual Studio with that build's `.pdb` files beside it. On Linux,
`addr2line -Cfe PROGRAM 0xOFFSET`, with that build's unstripped program, names a line of
the stack. Nothing is sent anywhere: players send the files, from Settings, Help.
`--test-crash access|throw|abort|overflow|thread` crashes the client or server on purpose.

## Packages

`python tools/package.py` packages a Release build (`build.bat release`, or
`make -C build config=release`) into `dist/TankGame-<version>-<platform>-x64.zip`
or `.tar.gz`: the programs, shaders, data, guides, a README for players and the
third-party notices. `python tools/package.py check <archive>` unpacks it and
checks it as a player would get it (libraries, tools, the client joining a server).
[docs/RELEASE.md](docs/RELEASE.md) is the release checklist; [CHANGELOG.md](CHANGELOG.md) the changes.

## Making content

Step-by-step guides, each building a working example and checking it
with the game's own tools:

| Guide | Builds |
|---|---|
| [docs/guides/MAPS.md](docs/guides/MAPS.md) | A capture-the-flag map: walls, ramps, props, spawns, flags, a pickup and a lift |
| [docs/guides/SCRIPTS.md](docs/guides/SCRIPTS.md) | Two room scripts: a first-blood bonus, and spawn protection with a damage hook |
| [docs/guides/MODELS.md](docs/guides/MODELS.md) | A prop from Blender with its collision, then what tank hulls and kit parts need |
| [docs/guides/WEAPONS.md](docs/guides/WEAPONS.md) | A new weapon, its look and a preset, and every weapon field |

[docs/EDITOR.md](docs/EDITOR.md) and [docs/SCRIPTING.md](docs/SCRIPTING.md)
are the references behind them.

## Data
| Path | Contents |
|---|---|
| `data/defs/` | Chassis, weapons, accessories, loadouts (starter builds and presets), movement and pickup rules, game modes, how tanks, pickups, shots, drones, flags and team markers look (`visuals.json`) and how map shapes and the ground look (`materials.json`) (JSON, comments allowed) |
| `data/textures/` | PNG textures that `materials.json` names |
| `data/ui/` | RmlUi documents and styles (HUD, loadout screen) and the Lato font (SIL OFL) |
| `data/maps/` | Maps (format described in `src/sim/Map.h`, including movers — lifts, doors, platforms — and the trigger zones that start them): `proving_ground` (targets, 2 spawns), `twin_bases` (two-base capture the flag, ramps and props), `gatehouse` (capture the flag with team-only base doors, lifts up to a king-of-the-hill plateau, sliding cover and turntables), `crossroads` (four roads round a central tower, bunkers for cover; built in the editor, see `docs/EDITOR.md`) |
| `data/models/` | Placeholder tank models, generated by `tools/make_placeholder_models.py` from `chassis.json` |
| `data/models/pickups/`, `projectiles/`, `objects/` | Pickups, each projectile weapon's shots, the Drone Turret, the flag and the team marker, named in `data/defs/visuals.json`; made in Blender by `tools/blender/make_pickups.py` and `tools/blender/make_gameplay_models.py` |
| `data/models/props/` | Placeholder props (crates, barrier, tower, ramp, pillar, bunker) with collision authored as `col_*` nodes (the bunker's is set up in the editor instead) (see `src/sim/ModelCollision.h`), which a `<model>.model.json` sidecar from the editor's model inspector can replace (see `src/sim/ModelSetup.h`); made in Blender by `blender -b --factory-startup --python tools/blender/make_props.py [-- NAME...]` |
| `data/prefabs/` | Prefabs: entity groups maps place with a transform and overrides |
| `data/scripts/` | Node-graph scripts (format described in `src/script/Graph.h`; the nodes are listed by `scriptc --nodes`): `modes/` (the stock rules), `maps/gatehouse` (king of the hill), `maps/crossroads` (the Juggernaut), `functions/` (functions that scripts share by importing them) and `examples/` (kill streak, kill points, sudden death). `modes/` and `maps/` are loaded by convention (see Run), anything else with `server --script`; see `docs/SCRIPTING.md` |

## Layout
| Path | Contents |
|---|---|
| `src/core` | Logging, GUIDs, binary streams, JSON helpers, BLAKE3 content hashes, fixed timestep |
| `src/sim` | Shared simulation: defs, map loading (prefabs, model colliders), compiled binary maps, collision, tanks, projectiles, targets, game modes and flags |
| `src/render` | SDL_GPU renderer, glTF model loading, HLSL shaders |
| `src/ui` | RmlUi integration: HUD panel, message feed, match bar, scoreboard, loadout screen |
| `src/audio` | Positional sound: software mixer on an SDL3 audio stream, synthesized placeholder sounds |
| `src/script` | Node-graph scripts: value types, the node registry (the scripting API), loading and checking graphs, text listings and HTML diagrams, the bytecode compiler and the VM that runs scripts in layers, and its debugger (traces, breakpoints, stepping) |
| `src/net` | Protocol messages, encrypted ENet transports, one over WebSocket and one in memory for the browser, and the link simulator |
| `src/online` | The client's side of the central service: signing in (loopback browser flow with PKCE), the OS credential store |
| `src/game` | Networked game logic: server room (inputs, snapshots, bots), client session (prediction, interpolation), delta-compressed snapshots, loadout editor rules, the script debugger's service (`--debug-port`) |
| `src/server`, `src/client`, `src/editor` | Applications |
| `src/edit` | The editor's documents (key order and unknown fields kept), undo and redo, the edits it makes (map, model setup and script graph), mapc's checks, scene and picking, camera |
| `src/editor` | The editor's Dear ImGui panels (entities, Add, inspector, problems, log), its viewport (camera, ImGuizmo handles, placing), the model inspector, the node-graph editor for scripts and its debugger client |
| `tools/package.py` | Release packages: the Windows zip, the Linux tarball and the browser version (`tools/package_web.py`), and their checks (`tools/test_package.py`; see [docs/RELEASE.md](docs/RELEASE.md)) |
| `tools/web/` | The browser version's page, its headless check, and what runs in Node |
| `tools/test_crash.py` | Crashes the built server and client on purpose and checks the reports |
| `tools/mapc` | Map compiler (`mapc`): map JSON to the binary map (format in `src/sim/MapBinary.h`) |
| `tools/scriptc` | Script checker (`scriptc`): checks, lists and draws node-graph scripts |
| `tests/` | Unit tests |
| `fuzz/` | libFuzzer targets for every parser of untrusted bytes, with ASan and UBSan (`tools/fuzz.sh`, Linux) |
| `services/central` | The central service (C# / ASP.NET Core, PostgreSQL): accounts, signing in, servers, friends, seasons and moderation (with its passkey admin page), with its own tests and deployment files |
| `vendor/` | SDL 3.4.22, ENet 1.3.18, nlohmann/json 3.12.0, GLM 1.0.3, spdlog 1.17.0, doctest 2.5.3, BLAKE3 1.8.9, cgltf 1.15, RmlUi 6.3, Dear ImGui 1.93.1 (docking), ImGuizmo, FreeType 2.15.0, libsodium 1.0.23, Mbed TLS 4.3.0, IXWebSocket 13.0.0, stb_vorbis 1.25 (see each `TANKGAME.md` for trims and patches) |

## License

TankGame is under the [zlib license](LICENSE). Third-party code and assets
keep their own: the libraries in `vendor/` and the tools in `tools/bin/` (each
with its licence beside it), the sounds ([CC0](data/sounds/LICENSES.md)) and the
Lato font ([SIL OFL](data/ui/fonts/LICENSE-Lato.txt)). The stock maps are CC0,
as their headers say.
