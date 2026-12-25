# Changelog

Each release's notable changes, newest first. Versions are in
`src/core/Version.h`; the release steps are in [docs/RELEASE.md](docs/RELEASE.md).

## 0.0.1 (unreleased)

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
- **Accounts:** sign-in through the central service, chat and friends,
  seasons, ranks and stats; servers claimed by an account.
- **Scripting:** room rules as node graphs (modes, maps and layered rules),
  checked and debugged from the editor.
- **Editor:** maps, prefabs, tank model setups and scripts, with play-testing
  in place.
- **Look and sound:** physically based lighting and shadows, tanks built
  from a kit by loadout with moving treads and wheels, post-processing (bloom,
  ambient occlusion, anti-aliasing), lights and decals for hits; sound effects
  on separate volume buses.
- **Performance:** an on-screen profile (P); 32 tanks at 60 fps and beyond on
  a mid-range GPU, the server's tick checked against its budget.
- **Packages:** a Windows zip and a Linux tarball (`tools/package.py`).
