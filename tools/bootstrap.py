#!/usr/bin/env python3
"""Build vendored SDL3 with CMake (once), then generate projects with Premake.

Usage:
    python tools/bootstrap.py               # newest installed Visual Studio on Windows, gmake on Linux
    python tools/bootstrap.py ninja         # any premake action
    python tools/bootstrap.py --rebuild-sdl # force an SDL3 rebuild
    python tools/bootstrap.py --web         # the browser build's makefiles, in build/web (docs/WEB.md)
    python tools/bootstrap.py --web --build release --tests  # also build it, and run its unit tests in Node
    python tools/bootstrap.py --web --build release --serve  # also build it, and serve it on localhost
"""
import argparse
import functools
import http.server
import os
import platform
import shutil
import socket
import subprocess
import sys
import threading
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
IS_WINDOWS = platform.system() == "Windows"
SYSTEM = "windows" if IS_WINDOWS else "linux"
SDL_SRC = ROOT / "vendor" / "SDL3"
SDL_BUILD = ROOT / "build" / "sdl3" / f"build-{SYSTEM}"
SDL_INSTALL = ROOT / "build" / "sdl3" / f"install-{SYSTEM}"
SDL_CONFIG = "RelWithDebInfo"

# The browser build: SDL's WebGPU backend is newer than the vendored SDL, so it
# takes this commit of SDL's main branch (fetched into build/). Go back to one
# SDL once the vendored one is 3.6. The Emscripten version also fixes the
# version of the WebGPU bindings (its emdawnwebgpu port).
WEB_SDL_COMMIT = "d2c3d66679e0927079453e7c11bf22cb022e4cb9"
WEB_SDL_SRC = ROOT / "build" / "sdl3" / "src-emscripten"
WEB_SDL_BUILD = ROOT / "build" / "sdl3" / "build-emscripten"
WEB_SDL_INSTALL = ROOT / "build" / "sdl3" / "install-emscripten"
EMSCRIPTEN_VERSION = "7.0.5"
EMSDK = ROOT / "build" / "emsdk"
WEB_PORT = 8080
WEB_SOCKET_PORT = 27651  # the game server's --web-port (net/Net.h)
CENTRAL_PORT = 5080
WEB_SETTINGS = "/settings"  # SDL keeps what the game saves here in the browser's IndexedDB
WEB_SDL_STAMP = f"{WEB_SDL_COMMIT} {WEB_SETTINGS}"  # what the installed SDL was built from


def run(cmd):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True)


def find_premake():
    local = ROOT / "tools" / "bin" / SYSTEM / ("premake5.exe" if IS_WINDOWS else "premake5")
    if local.exists():
        return local
    found = shutil.which("premake5")
    if found:
        return Path(found)
    sys.exit(f"premake5 not found: put it in {local.parent} or on PATH")


# Visual Studio major version -> (CMake generator, premake action).
VS_VERSIONS = {18: ("Visual Studio 18 2026", "vs2026"), 17: ("Visual Studio 17 2022", "vs2022")}


def installed_vs():
    """The newest supported Visual Studio with C++ tools, via vswhere, or None."""
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / \
        "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if not vswhere.exists():
        return None
    out = subprocess.run([str(vswhere), "-all", "-prerelease", "-products", "*",
                          "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                          "-property", "installationVersion"],
                         capture_output=True, text=True, check=False).stdout
    majors = {int(line.split(".")[0]) for line in out.split() if line[:1].isdigit()}
    for major in sorted(VS_VERSIONS, reverse=True):
        if major in majors:
            return VS_VERSIONS[major]
    return None


def sdl_installed():
    lib = SDL_INSTALL / ("bin/SDL3.dll" if IS_WINDOWS else "lib/libSDL3.so.0")
    return lib.exists()


def build_sdl(generator):
    cmake = shutil.which("cmake")
    if not cmake:
        sys.exit("cmake not found on PATH")
    configure = [cmake, "-S", SDL_SRC, "-B", SDL_BUILD,
                 "-DSDL_SHARED=ON", "-DSDL_STATIC=OFF", "-DSDL_TEST_LIBRARY=OFF",
                 "-DSDL_TESTS=OFF", "-DSDL_EXAMPLES=OFF", f"-DCMAKE_BUILD_TYPE={SDL_CONFIG}"]
    if not IS_WINDOWS:
        # XTest only fakes input events; the game doesn't need it (one less -dev package).
        configure += ["-DSDL_X11_XTEST=OFF"]
    if generator:
        configure += ["-G", generator]
    elif IS_WINDOWS:
        vs = installed_vs()
        if not vs:
            sys.exit("Visual Studio 2022 or 2026 with the C++ workload was not found")
        configure += ["-G", vs[0], "-A", "x64"]
    run(configure)
    run([cmake, "--build", SDL_BUILD, "--config", SDL_CONFIG, "--parallel"])
    run([cmake, "--install", SDL_BUILD, "--config", SDL_CONFIG, "--prefix", SDL_INSTALL])


def find_emscripten():
    """Emscripten's folder (the one with emcc): $EMSDK's, build/emsdk's, or the one on PATH."""
    places = [Path(d) / "upstream" / "emscripten" for d in (os.environ.get("EMSDK"), EMSDK) if d]
    if emcc := shutil.which("emcc"):
        places.append(Path(emcc).resolve().parent)
    seen = []
    for place in places:
        version = place / "emscripten-version.txt"
        if version.exists():
            found = version.read_text().strip().strip('"')
            if found == EMSCRIPTEN_VERSION:
                return place
            seen.append(f"{found} in {place}")
    script = "emsdk.bat" if IS_WINDOWS else "./emsdk"
    sys.exit(f"The browser build needs Emscripten {EMSCRIPTEN_VERSION}"
             + (f" (found {', '.join(seen)})" if seen else "") + ". To get it (about 2 GB):\n"
             f"    git clone https://github.com/emscripten-core/emsdk {EMSDK}\n"
             f"    cd {EMSDK}\n"
             f"    {script} install {EMSCRIPTEN_VERSION}\n"
             f"    {script} activate {EMSCRIPTEN_VERSION}")


def find_node(emscripten):
    """The Node that came with Emscripten."""
    config = emscripten.parent.parent / ".emscripten"
    if config.exists():
        found = sorted((emscripten.parent.parent / "node").glob("*/bin/node.exe" if IS_WINDOWS else "*/bin/node"))
        found += sorted((emscripten.parent.parent / "node").glob("*/node.exe")) if IS_WINDOWS else []
        if found:
            return found[-1]
    if node := shutil.which("node"):
        return Path(node)
    sys.exit("node not found: it comes with Emscripten's SDK")


def build_web_sdl(emscripten):
    for tool in ("git", "cmake", "ninja"):
        if not shutil.which(tool):
            sys.exit(f"{tool} not found on PATH")
    if not (WEB_SDL_SRC / ".git").exists():
        run(["git", "init", "-q", WEB_SDL_SRC])
    git = ["git", "-C", WEB_SDL_SRC]
    run([*git, "fetch", "-q", "--depth", "1", "https://github.com/libsdl-org/SDL", WEB_SDL_COMMIT])
    run([*git, "-c", "advice.detachedHead=false", "checkout", "-q", "-f", WEB_SDL_COMMIT])
    emcmake = emscripten / ("emcmake.exe" if IS_WINDOWS else "emcmake")
    run([emcmake, "cmake", "-S", WEB_SDL_SRC, "-B", WEB_SDL_BUILD, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
         "-DSDL_WEBGPU=ON", "-DSDL_SHARED=OFF", "-DSDL_STATIC=ON", "-DSDL_TEST_LIBRARY=OFF", "-DSDL_TESTS=OFF",
         "-DSDL_EXAMPLES=OFF", f"-DSDL_EMSCRIPTEN_PERSISTENT_PATH={WEB_SETTINGS}"])
    run(["cmake", "--build", WEB_SDL_BUILD, "--parallel"])
    run(["cmake", "--install", WEB_SDL_BUILD, "--prefix", WEB_SDL_INSTALL])
    (WEB_SDL_INSTALL / "commit.txt").write_text(WEB_SDL_STAMP)


class WebHandler(http.server.SimpleHTTPRequestHandler):
    """Serves the browser build as deploy/tankgame.caddy does: the page under /play/, the game server's
    WebSocket port at /play/socket, and the central service everywhere else."""

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")  # always the newest build
        self.send_header("Referrer-Policy", "no-referrer")  # as Caddy does
        super().end_headers()

    def translate_path(self, path):
        path = path.removeprefix("/play/")
        if path.startswith("data/"):  # what the page downloads when needed; a package has its own (tools/package.py)
            return str(ROOT / "data") + super().translate_path("/" + path[5:]).removeprefix(self.directory)
        return super().translate_path("/" + path)

    def do_GET(self):
        path = self.path.split("?")[0]
        if path in ("/", "/play"):
            self.send_response(302)
            self.send_header("Location", "/play/")
            self.end_headers()
        elif path == "/play/socket":
            self.pass_on(WEB_SOCKET_PORT)
        elif path.startswith("/play/"):
            super().do_GET()
        else:
            self.pass_on(CENTRAL_PORT)

    def do_POST(self):
        self.pass_on(CENTRAL_PORT)

    do_PUT = do_DELETE = do_POST

    def pass_on(self, port):
        self.close_connection = True
        upgrade = "upgrade" in self.headers.get("Connection", "").lower()
        head = [self.requestline] + [f"{name}: {value}" for name, value in self.headers.items()
                                     if upgrade or name.lower() != "connection"]
        head += [f"X-Forwarded-For: {self.client_address[0]}"] + ([] if upgrade else ["Connection: close"])
        try:
            to = socket.create_connection(("127.0.0.1", port), timeout=10)
        except OSError:
            self.send_error(502, f"Nothing runs on port {port} (docs/WEB.md)")
            return
        with to:
            to.settimeout(None)
            for end in (to, self.connection):
                end.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            to.sendall(("\r\n".join(head) + "\r\n\r\n").encode("latin-1") +
                       self.rfile.read(int(self.headers.get("Content-Length", 0))))

            def relay(source, target):
                try:
                    while data := source.recv(65536):
                        target.sendall(data)
                except OSError:
                    pass
                for end in (source, target):
                    try:
                        end.shutdown(socket.SHUT_RDWR)
                    except OSError:
                        pass

            if upgrade:
                threading.Thread(target=relay, args=(self.connection, to), daemon=True).start()
            relay(to, self.connection)


def serve_web(folder):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", WEB_PORT),
                                             functools.partial(WebHandler, directory=str(folder)))
    print(f"TankGame is at http://localhost:{WEB_PORT}/play/ (Ctrl+C stops it)", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


def web(args):
    emscripten = find_emscripten()
    print(f"Emscripten {EMSCRIPTEN_VERSION}: {emscripten}", flush=True)
    stamp = WEB_SDL_INSTALL / "commit.txt"
    if args.rebuild_sdl or not stamp.exists() or stamp.read_text() != WEB_SDL_STAMP:
        build_web_sdl(emscripten)
    run([find_premake(), f"--file={ROOT / 'premake5.lua'}", "--os=emscripten",
         f"--emscripten={emscripten.as_posix()}", args.action or "gmake"])
    config = (args.build or "release").lower()
    folder = ROOT / "bin" / f"emscripten-{config.capitalize()}"
    if args.build:
        make = shutil.which("make") or shutil.which("mingw32-make")
        if not make:
            sys.exit("make not found on PATH")
        # The game's data, shaders and page shell are packed when linking, which make doesn't know depends on them.
        page = folder / "index.html"
        packed = [*(ROOT / "src" / "render" / "shaders").iterdir(), ROOT / "tools" / "web" / "shell.html",
                  *(ROOT / "data").rglob("*")]
        if page.exists() and any(p.stat().st_mtime > page.stat().st_mtime for p in packed):
            page.unlink()
        run([make, "-C", ROOT / "build" / "web", f"config={config}", f"-j{os.cpu_count() or 4}", "client", "filehash",
             *(["tests"] if args.tests else [])])
        shutil.copy(ROOT / "tools" / "web" / "signed-in.html", folder)
    if args.tests:
        run([find_node(emscripten), folder / "tests.js", "-tce=*any number of threads*"])  # the web has none
    if args.serve:
        serve_web(folder)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("action", nargs="?", help="premake action (default: the installed vs20xx, or gmake)")
    parser.add_argument("--rebuild-sdl", action="store_true")
    parser.add_argument("--sdl-generator", help="CMake generator for SDL3 (default: VS 2026 on Windows)")
    parser.add_argument("--web", action="store_true", help="the browser build, with Emscripten")
    parser.add_argument("--build", choices=["debug", "release"], help="with --web: build it too")
    parser.add_argument("--tests", action="store_true", help="with --web --build: build and run the unit tests in Node")
    parser.add_argument("--serve", action="store_true", help=f"with --web: serve it on localhost:{WEB_PORT}")
    args = parser.parse_args()
    if args.web:
        if args.tests and not args.build:
            parser.error("--tests goes with --build")
        web(args)
        return
    if args.build or args.serve or args.tests:
        parser.error("--build, --serve and --tests go with --web")

    if not args.action:
        vs = installed_vs() if IS_WINDOWS else None
        if IS_WINDOWS and not vs:
            sys.exit("Visual Studio 2022 or 2026 with the C++ workload was not found")
        args.action = vs[1] if vs else "gmake"
    print(f"premake action: {args.action}", flush=True)
    if args.rebuild_sdl or not sdl_installed():
        build_sdl(args.sdl_generator)
    run([find_premake(), f"--file={ROOT / 'premake5.lua'}", args.action])


if __name__ == "__main__":
    main()
