# Web build plan

A plan for Phase 3 of [PLAN.md](../PLAN.md): the client in a browser, on
SDL_GPU's WebGPU backend. Researched 2026-12-29. Milestone 1 has been run in
Chrome and Firefox (results below); Safari hasn't been tried. Milestones 2, the
build target, 3, Solo, and 4, bots, are done. Milestone 5, online play, is built
and tested on one computer, but not yet on the deployed server. Milestone 6, packaging
and CI, is done, except that the CI job hasn't run yet.

## Summary

- **Backend:** SDL's own. The one Phase 3 was waiting for
  ([PR 16020](https://github.com/libsdl-org/SDL/pull/16020), closing issue
  10768) was merged on 2026-11-28 and ships in the 3.5.2 pre-release. It is
  marked experimental. SDL 3.6.0 should be its first stable release.
- **First target:** `client` only, single-threaded wasm32, playing Solo and
  then Bots. No server changes are needed for that.
- **Biggest renderer job:** shadows. The backend can't bind comparison
  samplers or depth-type textures, and `world.hlsl` uses both.
- **Biggest job overall:** online play. Browsers can't send UDP, so the server
  needs a WebSocket transport beside ENet.

## Decisions

| Area | Choice | Why |
|---|---|---|
| SDL | A pinned SDL `main` commit, for the web build only; desktop stays on 3.4.22 | The backend gets fixes weekly, and desktop shouldn't take a pre-release for it. Merge the two at 3.6.0 |
| Waiting | JSPI (`-sJSPI`), not `-sASYNCIFY=1` | The backend refuses to start without one of them. Emscripten warns that `ASYNCIFY=1` doesn't work with `-fwasm-exceptions`, and our JSON and defs loading relies on exceptions |
| Browsers | Chrome/Edge 137+, Firefox 153+, Safari 27+, with WebGPU on | Those are the first versions with JSPI. Anything else gets a clear "not supported" page |
| Threads | None | No COOP/COEP headers needed, and the backend's author calls it very thread-unsafe |
| Shaders | HLSL -> SPIR-V (DXC, as now) -> WGSL, at build time | One shader source. The translator is Taint (a cut-down Tint), which SDL_shadercross is adopting in [PR 233](https://github.com/libsdl-org/SDL_shadercross/pull/233), approved but not merged |
| Build | Premake `--os=emscripten gmake`, with Emscripten 7.0.5 pinned | Our premake 5.0.0 already lists that target |
| Online | WebSocket (WSS through Caddy) | Already decided in PLAN.md. WebRTC or WebTransport only if TCP stalls prove too bad |

**Alternative backends**, not chosen: the older
[PR 12046](https://github.com/libsdl-org/SDL/pull/12046) is superseded by the
merged one, and the merged author's fork is only useful as a source of early fixes.

## What the backend means for our renderer

Checked against `src/gpu/webgpu/SDL_gpu_webgpu.c` on SDL `main`.

| We use | Backend | To do |
|---|---|---|
| `SampleCmpLevelZero` on the shadow atlas (`world.hlsl`) | Depth textures are always bound as unfilterable float, samplers never as comparison | Done: under `TG_WGSL`, 16 texel loads compared and weighted in the shader, and a plain sampler |
| `register(tN)` and `register(sN)` sharing a number | WGSL needs texture N at binding 2N and its sampler at 2N+1 | Done: DXC's `-fvk-bind-register` options, so the HLSL needs no macros. The web still gets its own SPIR-V |
| Texture samples after early returns (`world.hlsl`) | WGSL rejects these by default | Done: Taint's "allow non-uniform derivatives" option |
| Reading depth in SSAO, its blur and decals | Works, nearest filtering only | None: works in Chrome and Firefox |
| RGBA16F HDR, R8 AO, D32F, sRGB textures, mipmaps, sky cube, anisotropy | All mapped | None: works in Chrome and Firefox |
| Pushed uniforms | 1 MiB per slot per command buffer, 256-byte steps: 4,096 pushes. Past that, a push is dropped with an error | Done: Solo's starting view makes 319 to 435 draw calls on the three maps tried, at medium quality. The most seen with 15 bots is 1,328 |
| `SDL_WaitAndAcquireGPUSwapchainTexture` | Waits by sleeping in 5 us spins | Done: the non-waiting acquire on web; `Render` already skips a frame with no texture |
| GPU timing (`SDL_WaitForGPUIdle`, fences) | Works by spinning | Done: off on web |
| RmlUi's SDL_GPU renderer | RmlUi has no WGSL shaders ([issue 902](https://github.com/mikke89/RmlUi/issues/902)) | Done: a local patch, noted in `vendor/RmlUi/TANKGAME.md` |

## Milestones

Each ends in something that runs. Milestone 1 is the go/no-go point.

### 1. Prove the risky parts

A throwaway page, outside the game's build:

- SDL `main` built with `emcmake`, `-DSDL_WEBGPU=ON`, `-sJSPI` and
  `-fwasm-exceptions`.
- All 12 of our shader files translated to WGSL, `world.hlsl` with its new shadow code.
- A lit, shadowed cube drawn through `world` and `tonemap`.
- A `while` loop in `main` that waits for `requestAnimationFrame` through an
  `EM_ASYNC_JS` function, and a C++ exception caught across such a wait.

**Done when** the cube looks the same in Chrome and on desktop, with no WebGPU
validation errors, and Firefox and Safari have been tried and the results noted.

**If it fails:** a backend bug goes upstream and we wait for the fix. If only
the JSPI loop fails, use `emscripten_set_main_loop` and turn the blocking loops
in `Game::Connect`, `EnterRoom`, `FetchContent` and `FetchTicket` into states.

#### Results (2026-12-29)

**Go on Chrome and Firefox.** Safari is still to be tried: it needs a Mac. The page is in `tools/web-spike/`. It compiles the
game's own `Renderer.cpp`, not an imitation, and draws a fixed scene that uses
every pipeline at high quality, with a real tank model.

| Check | Result |
|---|---|
| SDL `main` for the web | Builds, 2.3 MB static library |
| Shaders | All 12 files (24 stages) translate |
| Chrome 159, RTX 3060 laptop | 143 fps at 960x540 on a 144 Hz screen; frames 6.9 ms apart, 7.4 at worst |
| Firefox 162, same laptop | The same 144 Hz: 7 ms apart, 10 at worst (it rounds to 1 ms), after a slower start |
| WebGPU errors | None in 300 frames in either. An error caused on purpose was reported in both, so the check works |
| Loop and exceptions | A plain `for (;;)` in `main` runs under JSPI. Exceptions, ours and nlohmann-json's, are caught across waits |
| Same picture as desktop (Direct3D 12) | Firefox: no pixel differs by more than 3 of 255. Chrome: outside the shield, 3 of 482,040 pixels differ by more than 8 (largest 14); in the shield, some cells light up differently |
| Page size | 1.4 MB wasm, 227 KB JavaScript, uncompressed, without the game's data |
| Desktop unchanged | `world.hlsl` compiles to the same DXIL. Its SPIR-V has one instruction moved and draws the same picture. The full build and unit tests weren't run |

- **The shield difference** isn't the backend's. `hash21` in `world.hlsl` is
  sensitive to how each compiler rounds: Firefox agrees with Direct3D, and Chrome
  doesn't. Rounding its input to 1/64 makes Direct3D match Chrome almost exactly
  (mean difference 0.004), and leaves Chrome's picture alone. Not applied, since it changes which cells light up on desktop.
- **The graphics card's name** is empty through SDL on web, so the log says "unknown".
- **Background tabs:** the browser stops the loop while the page is hidden (seen
  in Chrome). Online play needs an answer to that, or switching tabs drops the player.
- **Not measured:** CPU time per frame, slower machines, long runs, resizing and
  input. Chrome embedded in another program ran at about 27 fps; the cause wasn't looked into.
- **Pinned:** Emscripten 7.0.5; SDL `d2c3d666`
  (`-DSDL_WEBGPU=ON -DSDL_SHARED=OFF`); Taint `f8aa8972` (`tools/taint/README.md`).

### 2. The build target

- `tools/bootstrap.py --web`: check `emcc` and its version, build static SDL to
  `build/sdl3/install-emscripten`, run premake into `build/web`.
- `premake5.lua`: wasm32 instead of `x86_64`; only `client` and the libraries
  it needs; the emscripten branches for `useSDL3`, `useCore`, `useEnet`,
  `sodium` (no x86 intrinsics or `HAVE_*` probes) and `freetype`. Leave out `enet`,
  `ixwebsocket`, `mbedtls`, `server`, `editor` and `imgui`.
- `tools/compile_shaders.py --wgsl`: write `.wgsl` files. Taint goes in
  `tools/bin/` like DXC.
- `tools/web/shell.html`: the canvas, a progress bar, browser checks and a
  "Click to play" button (browsers need a click before sound and mouse capture).
- `play_web.bat`: build and serve on localhost.
- SDL's build downloads the `emdawnwebgpu` port. Pin and cache it, since
  everything else here is vendored.

**Done when** `bootstrap.py --web` and `make` give a page that loads and logs
its version, and the Windows and Linux builds are unchanged.

#### Status (2026-12-29)

**Done.** The page loads in Chrome 159 and Firefox 162, and after "Click to play"
the client logs its version, then stops at "data/ directory not found": the game's
data and the browser's main loop are milestone 3.

- **Size:** 7.0 MB of wasm and 0.5 MB of JavaScript, uncompressed.
- **Desktop:** the generated Windows and Linux projects are identical to before.
  Release builds and the unit tests pass on both.
- **Virus scanners:** on the development machine, Malwarebytes' ransomware
  protection took a full parallel build for an attack and quarantined
  Emscripten's `clang++.exe`. Allowing that file fixed it.
- **Not tried:** Safari, and building the web version on Linux.

How to build it, once Emscripten is installed (`bootstrap.py --web` prints how):

```
python tools/bootstrap.py --web                          # SDL and the makefiles, in build/web
make -C build/web config=release client                  # bin/emscripten-Release/index.html
python tools/bootstrap.py --web --build release --serve  # all of it, then http://localhost:8080/
```

What differs from the plan above:

- SDL's pinned commit is fetched into `build/`, not vendored. The WebGPU
  bindings come with it, at the version Emscripten 7.0.5 names.
- `src/web/` has stand-ins for the UDP transport (nothing connects) and the
  central service (always signed out), so the whole client links. They and the
  crash report's browser branch were planned for milestone 3.
- `make` alone doesn't notice a changed shader or page shell when nothing else
  changed; `bootstrap.py --web --build` does.

### 3. Solo in the browser

- **Platform code:** `CrashReport.cpp`, `Paths.cpp` and `CredentialStore.cpp`
  get emscripten branches. `online` gets a stub that reports "signed out".
- **Main loop:** one `WaitForNextFrame()` used by `main.cpp` and the loading loops.
- **Renderer:** ask for WGSL, load `.wgsl`, apply the table above. Start at
  medium quality.
- **Data:** (milestone 6 changed this) the 31 MB `data/` folder preloaded into the in-memory file system,
  so file code is unchanged.
- **Settings:** the preferences folder on IndexedDB, through SDL's
  persistent-path option.
- **Controls:** the browser takes Esc to release the mouse, and keeps some
  shortcuts (F5, F11, Ctrl+W). Open the game menu when the mouse is released,
  and check every default key.

**Done when** `proving_ground` plays in Solo with sound, menus and saved
settings, and matches desktop screenshots at the same quality.

#### Status (2026-12-29)

**Done** in Chrome 159 and Firefox 162, on the RTX 3060 laptop.

| Check | Result |
|---|---|
| Speed | 145 fps at 1280x720 on the 144 Hz screen, in both. About 2 ms of CPU time a frame |
| Starting | 1.4 to 2.5 s from "Click to play" to the menu, served from the same computer |
| WebGPU errors | None, in the menus and on `proving_ground`, `twin_bases` and `gatehouse` |
| Same picture as desktop, high quality | `proving_ground` in Chrome: 0.24% of pixels differ by more than 8 of 255, nearly all of them the player's name and the bobbing pickups |
| Sound | Plays while driving and firing |
| Settings | Kept across a reload |
| Default keys | All reach the game, and F5 doesn't reload the page |
| Full screen, resizing, 1.5x pixel density | Work (the last two checked in Chrome) |

How it behaves in a browser (`src/client/Browser.h` has what differs from desktop):

- **Esc:** the browser uses it to release the mouse, and the game opens its menu
  when that happens. If the browser won't give the mouse back, the next click asks again.
- **Hidden page:** the game pauses, since the browser stops its frames.
- **Full screen** isn't restored on the next visit: browsers want a key or click first.
- **Ctrl+W, Ctrl+T and Ctrl+N** stay with the browser. No default key uses Ctrl.
- **Logs** go to the browser's console. The file is in memory, and lost with the page.
- **Command-line options** for testing: set `Module.arguments` in the console before
  clicking, for example `Module.arguments = ["--offline", "--perf"]`.

Not tried: a real Esc key while the mouse is held (the tests released it from a script,
which looks the same to the game), Safari, other computers, and long sessions.

### 4. Bots in the browser

`LocalServer` uses a thread and a UDP port on 127.0.0.1; the web has neither.

- Put interfaces in front of `EnetClientTransport` and `EnetServerTransport`.
  Today they are concrete classes used directly in `Game`, `LocalServer` and
  `server/main.cpp`.
- Add an in-memory transport pair, and a `LocalServer::Step()` called once a
  frame instead of its thread.
- `RoomManager` builds rooms with `std::async`; build them directly on web.

**Done when** a 7-bot CTF match on `twin_bases` runs at 60 fps on a mid-range
laptop. This is the first version worth sharing: static files, no server.

#### Status (2026-12-29)

**Done** in Chrome 159 and Firefox 162, on the RTX 3060 laptop. No other computer
was tried, so "mid-range" stands on Chrome's CPU slowdown setting, which leaves the
graphics card at full speed.

| 1280x720, medium quality | Result |
|---|---|
| 7 bots, CTF on `twin_bases` | 144 fps in both, the screen's limit |
| The same, CPU slowed 2x (Chrome) | About 115 fps; the worst frame 17 ms |
| The same, CPU slowed 4x (Chrome) | 44 fps; the worst frame 76 ms |
| 15 hard bots (Chrome) | 144 fps |
| The bots' server, 7 bots | 0.1 ms a frame, 0.3 ms at the 2x slowdown |

Most of a frame's CPU time is drawing (3 to 4 ms at full speed): start there if weak
computers need to run faster.

- `net/Transport.h` has the two interfaces, `ServerTransport` and `ClientTransport`.
  `server` and the script debugger still use the ENet classes directly.
- `net/MemoryTransport.h` is the pair in memory. It isn't encrypted, and the
  `--sim-*` options don't affect it.
- `LocalServer` can run either way: threaded over UDP (desktop) or stepped in memory
  (browser). The unit tests run a match both ways.
- **Hidden page:** the match pauses, bots included.
- **Rooms** that players open are built directly, as planned, but nothing in the
  browser version opens one yet, so that is untested.

### 5. Online play

**Server**
- A WebSocket transport using the vendored `IXWebSocketServer`, listening on
  127.0.0.1 behind `--web-port`. It runs a thread per connection, so messages
  queue to the network thread and connections are capped.
- One byte in front of each message for its channel. Keep the key exchange and
  sealing in `Secure.h`, so tickets and server identity work as they do now.
  The UDP address check isn't needed.
- When a client's socket backs up, drop snapshots and radar updates instead of
  queueing them.
- Per-address limits must use the forwarded address, trusted only from the
  local proxy. Otherwise every web player shares one address and the ninth is refused.
- Caddy: serve the game at `/play` and pass `/play/socket` to the server.

**Central service**
- Sign-in only redirects to `http://127.0.0.1:PORT/callback`
  (`Tokens.IsLoopbackRedirect`). Allow exactly one configured web address too.
- The friends socket takes its token in an `Authorization` header, which
  browsers can't set on a WebSocket. Add a short-lived, one-use socket ticket.
- There is no OS credential store. Use an `HttpOnly`, `SameSite=Strict` cookie
  for the refresh token, not `localStorage`.
- The server list says which servers accept web players.

**Client**
- Browser versions of the HTTP and WebSocket code behind `CentralClient`,
  without its worker thread. Being on the service's own domain avoids CORS.

**Done when** a browser and a desktop player finish a match together on the
deployed server, and it stays playable at 100 ms with 2% loss (TCP makes loss
worse than on desktop, so measure it).

Community servers have no TLS certificate, so web players can't join them at first.

#### Status (2026-12-29)

**Built, and tested on one computer** (Chrome 159). Still to do: the match on the deployed
server, which needs this version installed there (`deploy/README.md`, "Adding the
browser version to an older install").

| Check | Result |
|---|---|
| Browser and desktop in one match | Finished a one-minute TDM match together, on a local `--no-auth` server |
| Signing in, with the service's test provider | Works by pop-up; survives a reload; two tabs at once; signing out, cancelling, a refusal and a blocked pop-up behave. The real providers weren't tried |
| Joining from the server list | Quickplay with a join ticket, at 144 fps |
| Server killed during play | Back at the menu with a message in half a second |
| Page hidden for 12 s | Carries on when shown again, with nothing piled up |

A bad link, 40 seconds each: a Linux server playing CTF with 7 bots on `twin_bases`, and a
program between it and the browser that delays and drops the server's own TCP packets.

| Round trip, loss each way | Snapshots a second | Longest gap between two | Gaps over 100 ms | Largest correction of your own tank |
|---|---|---|---|---|
| None | 31 | 41 ms | 0 | 0.10 m |
| 100 ms, 2% | 31 | 167 ms | 26 | 0.48 m |
| 100 ms, 5% | 30 | 327 ms | 60, 12 of them over 200 ms | 0.39 m |

Other tanks are drawn 100 ms in the past, so a longer gap can make them stop for a moment: at
2% loss about twice every three seconds, for less than 0.1 s. By these numbers that is
playable; a script drove, so nobody has judged how it feels. Desktop over UDP wasn't
measured on the same link.

How it works:

- **Server:** `--web-port N` listens on 127.0.0.1 only, for a proxy with a certificate, and
  `--web-url wss://HOST/PATH` is the address the server list gives browsers.
  `online/WebServerTransport.h` has the details. `--sim-*` doesn't cover these players.
- **A slow link:** the browser reports how much it has received. When data has been on its
  way for over 250 ms more than usual, the server skips snapshots and radar until it catches up.
- **Hidden page:** the server drops a player it hasn't heard from for 150 seconds, so one who
  leaves the page hidden for longer has to join again.
- **Signing in:** `docs/CENTRAL_SERVICES.md`, "In a browser".
- The browser logs a 400 for `/auth/web/token` when nobody is signed in. It is harmless.

To try online play locally, run `play_web.bat`, which passes everything outside `/play/` to a
central service on port 5080 and `/play/socket` to a game server on 27651. Start the service in
Development with these settings (`services/central/README.md` has the rest):

```
Central__PublicUrl=http://localhost:8080
Central__WebUrl=http://localhost:8080/play/
Central__AdminOrigin=
```

and the server with `--central http://127.0.0.1:5080 --public-host localhost --web-port 27651
--web-url ws://localhost:8080/play/socket`. Claim it as in `services/central/README.md`.

### 6. Ship it

- CI: a web build, plus the unit tests that need no threads or sockets built to
  wasm and run in Node. That catches 32-bit mistakes in the map, snapshot and
  message formats.
- A headless Chrome check that the page starts and draws a frame.
- `package.py web`: compressed files with hashed names, for long caching.
- Smaller downloads: compressed textures, and maps and models fetched when needed.
- README, `docs/RELEASE.md`, `deploy/` and the PLAN.md Phase 3 entry.

#### Status (2026-12-29)

**Done**, except that the CI job hasn't run: that takes a push. Its steps were tried on
Windows, and its shader step and `tools/test_package.py` on Linux. Nobody has built the
whole browser version on Linux yet.

```
python tools/bootstrap.py --web --build release --tests  # build it, and run its unit tests in Node
python tools/package.py web                              # dist/TankGame-VERSION-web.tar.gz (needs Pillow)
python tools/package.py check dist/TankGame-VERSION-web.tar.gz  # play it in a headless Chrome
```

| Check | Result |
|---|---|
| Download before the menu | 3.6 MB (was 39 MB) |
| Download with every model and map | 10.4 MB |
| On a 10 Mbit/s line with 50 ms (Chrome) | 3.7 s to "Click to play", then 7.3 s into a match against bots if started at once |
| Pictures as JPEGs against the PNGs | `proving_ground` and `gatehouse`: at most 0.14% of pixels differ by more than 8 of 255; two runs with the PNGs differ in up to 0.09% |
| The package in Firefox 162 | A 7-bot CTF match at 144 fps |
| The package online, against a server with the ordinary files | Joins, and downloads only the 7 KB map from it |
| Unit tests in Node, as 32-bit wasm | 172 pass. Left out: those that need threads, sockets, graphics or the editor |

- **What comes when:** the page starts with everything but the models and map textures. Those are
  separate files, downloaded once the menu is up, or before a match if it needs them sooner.
  With the browser's data saver on, only when needed. `core/DataFiles.h` is what
  readers call first, and `src/web/DataFilesWeb.cpp` the browser's side. A development build does the
  same with the repository's own files.
- **Pictures:** the package's are JPEGs at quality 90 where that is smaller
  (`tools/package_web.py`); the repository's stay PNGs. Compressed textures in the graphics card's own
  formats weren't used: they would save its memory, but not download size.
- **Hashes:** servers announce their models by hash, and the smaller ones have others. So the
  page's table keeps the originals' hashes, and a model counts as the server's if its
  original is the same file.
- **Names:** all but the pages are named by their contents, so browsers keep them until they change.
- **After an update**, a page still open from before may ask for a file that is gone. The game then says
  that a part couldn't be downloaded, and to reload.
- **The headless check** (`tools/web/check.mjs`) draws on the processor, so it needs no graphics
  card. On Linux it opens a window instead, as a headless Chrome there leaves WebGPU out of its
  screenshots; without a screen, run it under `xvfb-run -a`. It fails if the menu or a match doesn't draw, or on any WebGPU or script error.

## Risks

| Risk | Handling |
|---|---|
| The backend is a month old. Its author lists high CPU use, a leak when the device is released, and uneven frame pacing in Firefox | Prove it in milestone 1, pin SDL, never release the device on web, report bugs upstream. Milestone 1 saw no uneven pacing in Firefox |
| The WGSL translator isn't in a release yet | Pin a Taint build. SDL takes plain WGSL text, so `naga` is a fallback |
| One thread runs the bots' server, the game and the audio mixer | Measure in milestone 4; fewer bots by default on web |
| TCP stalls online | Drop stale snapshots first; consider WebRTC data channels later |
| 31 MB before the first frame | Done: 3.6 MB before the menu, 10.4 MB in all (milestone 6) |

**Not included:** the editor, touch controls, phones, and a WebGL fallback for
browsers without WebGPU.
