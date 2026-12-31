# Releasing TankGame

The checklist for a release, in order. Tick each step; stop at any that fails.
Commands are from the repository root (PowerShell on Windows, a shell on
Linux).

## 1. Version

- [ ] Pick the version (`MAJOR.MINOR.PATCH`): a new minor for features, a
      patch for fixes only.
- [ ] Set `VERSION_STRING` in `src/core/Version.h`. The packages take their
      name from it and refuse any other (`--version` must match).
- [ ] If anything on the wire changed since the last release (messages,
      snapshots, the handshake, content manifests), raise `PROTOCOL_VERSION`
      in `src/net/Net.h` with a comment saying why. Old clients are then
      turned away with a clear message instead of misreading packets.
- [ ] If defs, maps or scripts changed in a way old saves, maps or scripts
      can't load, say so in the changelog with what to do.

## 2. Changelog

- [ ] In `CHANGELOG.md`, turn "unreleased" into the version and today's date,
      and check every notable change since the last release is listed
      (`git log v<last>..HEAD --oneline`). Players read it: say what changed
      for them, not how.

## 3. Tests

- [ ] CI is green on the release commit: the Windows, Linux and browser builds and
      tests, the package jobs, fuzzing, and the central service's tests.
- [ ] The slow tests, in Release, on Windows and Linux:
      `bin/windows-Release/tests.exe --no-skip` and
      `bin/linux-Release/tests --no-skip` (load, rooms in parallel, and the
      server's tick budget with 32 bots).
- [ ] A playtest on the release build: a match against bots online, the
      editor's play-test, sign-in through the central service.

## 4. Packages

Build each on its own platform. Build Linux packages on the oldest system
the release supports (Ubuntu 24.04: glibc 2.38, GCC 13); a package built on a
newer one won't start on older ones. `package.py check` prints the glibc and
libstdc++ versions the binaries need.

- [ ] Windows:
      ```
      .\build.bat release
      python tools\test_package.py
      python tools\test_crash.py
      python tools\package.py
      python tools\package.py check dist\TankGame-<version>-windows-x64.zip
      ```
- [ ] Linux:
      ```
      make -C build config=release -j"$(nproc)"
      python3 tools/test_package.py
      python3 tools/test_crash.py
      python3 tools/package.py
      python3 tools/package.py check dist/TankGame-<version>-linux-x64.tar.gz
      ```
      (`check` without `--no-client` needs a display and a Vulkan driver.)
- [ ] The browser version, on either (Emscripten: `docs/WEB.md`; Pillow:
      `python -m pip install pillow`; Chrome for the check):
      ```
      python tools/bootstrap.py --web --build release --tests
      python tools/package.py web
      python tools/package.py check dist/TankGame-<version>-web.tar.gz
      ```
      From the same commit as the other two: the deployment refuses another's.
- [ ] Each `check` ends "all checks passed": every library in the package or
      the operating system, the tools work, the server reports the version,
      and the client joins it and plays. The browser version draws its menu and
      plays a match against bots.
- [ ] Keep `bin/<platform>-Release` (the `.pdb` files on Windows, the
      unstripped binaries on Linux) with the release: crash reports from
      players need them (README, "Logs and crash reports").

## 5. Clean-machine check

`check` runs on the build machine, which has developer tools installed. Once
per release, try each package where nothing else is:

- [ ] Windows: in Windows Sandbox (Windows Features, "Windows Sandbox"),
      copy the zip in, unpack it, run `client.exe --offline`, then join a
      server on the host. The sandbox has no Visual C++ runtime: this proves
      the package's own copy works.
- [ ] Linux: on a fresh Ubuntu 24.04 desktop (a VM), unpack the tarball, run
      `./client --offline`, and `./server --no-auth` from a terminal.
- [ ] The browser version: play a match in Chrome and in Firefox, from
      `https://tanks.realmsofslop.com/play/` once deployed (`deploy/README.md`).
- [ ] Read README.txt in the package as a player would: it should say
      everything needed to play and host.

## 6. Central service: database migrations

The service applies new `services/central/TankGame.Central/Migrations/*.sql`
in order when it starts (`schema_migrations` records them). Before deploying
a release that adds any:

- [ ] Back up the database (docs/OPERATIONS.md, "Backups").
- [ ] Restore the backup into a throwaway database and start the new service
      against it (docs/OPERATIONS.md's restore test): the migrations must
      apply cleanly to real data, not only to an empty database.
- [ ] Check each migration can run while the old service is still up (add,
      don't rename or drop, until the next release), or plan the downtime.

## 7. Central service: Docker images

`services/central/compose.yaml` builds the service's image on its server
from the repository (Caddy and PostgreSQL are stock images). On that server:

- [ ] Before updating, tag the running image so the release can be rolled
      back: `docker tag tankgame-central-central tankgame-central-central:<previous version>`.
- [ ] Check out the release tag (`git fetch --tags && git checkout v<version>`),
      then from `services/central`:
      `TANKGAME_DOMAIN=<host> docker compose pull && TANKGAME_DOMAIN=<host> docker compose up -d --build`
      (stock images updated, the service rebuilt and restarted).
- [ ] Tag the new image too: `docker tag tankgame-central-central tankgame-central-central:<version>`.
- [ ] Check the service's health (docs/OPERATIONS.md, "Monitoring and
      alerts"), the migrations applied
      (`SELECT max(version) FROM schema_migrations`), and a sign-in from the
      packaged client.
- [ ] To roll back: retag the previous version's image as
      `tankgame-central-central` and `docker compose up -d` (no `--build`).
      A rollback can't undo migrations: that's why they only add (step 6).

## 8. Publish

- [ ] Tag the release commit and push the tag:
      `git tag -a v<version> -m "TankGame <version>"`, `git push origin v<version>`.
- [ ] Make a GitHub release from the tag with all three archives, their `.sha256`
      files, and the version's changelog section as the notes
      (`gh release create v<version> dist/* --notes-file <notes>`).
- [ ] Download each archive from the release page and check its checksum
      (`sha256sum -c TankGame-<version>-linux-x64.tar.gz.sha256`; on Windows
      `Get-FileHash` and compare).

## 9. After

- [ ] Add a new "unreleased" section at the top of `CHANGELOG.md`.
- [ ] Announce the release with the link, and watch the server logs and the
      central service for the first day.
