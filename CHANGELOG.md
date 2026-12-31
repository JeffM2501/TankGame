# Changelog

Each release's notable changes, newest first. Versions are in
`src/core/Version.h`; the release steps are in [docs/RELEASE.md](docs/RELEASE.md).

## Unreleased

- **Online:** the public servers are now at `tanks.realmsofslop.com`. The older address
  still works, so 0.0.1 keeps playing; this version asks you to sign in once more.
- **Editor:** bloom, ambient occlusion and edge smoothing are off in the 3D
  view, so a map is clear when zoomed out; Effects in the toolbar shows them.

## 0.0.1 (2026-12-29)

The first release: the desktop game, its server, editor and tools, for
Windows and Linux.

- **Combat:** tanks built from a chassis, main and alternate weapons and
  accessories (data-driven, `data/defs/`), with loadouts changed in game;
  free-for-all, team deathmatch and capture the flag; bots at three skills.
- **Networking:** an authoritative server with client prediction, delta
  snapshots and visibility (radar, jamming, sensors); maps and models sent to
  players who lack them, checked by hash.
- **Servers:** many rooms on one server, from a config file or opened by
  players; a lobby and a room browser.
- **Accounts:** sign-in through the central service (with Discord, GitHub or
  Google), chat and friends, seasons, ranks and stats; servers claimed by an account.
- **Scripting:** room rules as node graphs (modes, maps and layered rules),
  checked and debugged from the editor.
- **Editor:** maps, prefabs, tank model setups and scripts, with play-testing
  in place.
- **Look and sound:** physically based lighting and shadows, tanks built
  from a kit by loadout with moving treads and wheels, post-processing (bloom,
  ambient occlusion, anti-aliasing), lights and decals for hits; sound effects
  on separate volume buses.
- **Play vs bots:** a match against bots straight from the main menu, with no
  server to find and no sign-in.
- **Main menu:** a play mode to choose (Online, Bots or Solo), starting on the
  server list; Quickplay joins the game server on the account service's host.
- **Ready to play online:** the released game uses the public master server
  without any set-up; `--central` chooses another.
- **Windows and Linux together:** a Windows build no longer refuses a Linux
  server over the line endings of its data files.
- **Fire to spawn:** joining a match leaves time to choose a loadout; the tank
  comes in on the first press of fire.
- **Controls list:** shown over a player's first match until they have driven,
  aimed and fired; H brings it back.
- **Settings:** a screen for the keys and mouse buttons, mouse sensitivity and
  inversion, full screen, vertical sync, field of view, graphics and sound.
- **Logs and crash reports:** the client, server and editor each keep a log
  file, and save a report if they crash. They stay on the computer; Settings,
  Help opens the folder.
- **Performance:** an on-screen profile (P); 32 tanks at 60 fps and beyond on
  a mid-range GPU, the server's tick checked against its budget.
- **Hostile clients:** a server limits what any one player or address can
  take from it (messages, room moves and lists, connections, queued data) and
  drops those that flood. Changing loadout no longer refills armor and ammo in
  a fight; leaving a room right after a hit counts as a death and doesn't skip
  the respawn; lag compensation reaches back only as far as a player's ping
  explains; room names are cleaned and filtered like player names.
- **Packages:** a Windows zip and a Linux tarball (`tools/package.py`).
