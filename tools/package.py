#!/usr/bin/env python3
"""Builds TankGame's release packages, and checks them.

    python tools/package.py [--platform windows|linux] [--config Release]
                            [--out dist] [--version X.Y.Z] [--list]
    python tools/package.py web [--config Release] [--out dist]
    python tools/package.py check ARCHIVE [--no-client] [--port N]

The first form packages what the build left in bin/<platform>-<config>
(build it first: build.bat release, or make config=release) into
dist/TankGame-<version>-<platform>-x64.zip (Windows) or .tar.gz (Linux), with
its SHA-256 beside it (<archive>.sha256). Each package is one folder:

    client, editor, server        the game, the editor, the dedicated server
    mapc, scriptc                 the map and script compilers
    SDL3.dll / libSDL3.so.0       (and on Windows the Visual C++ runtime)
    shaders/                      compiled for this platform (DXIL or SPIR-V)
    data/                         everything the game loads
    docs/                         the editor and scripting guides
    README.txt                    for players: running, hosting, controls
    THIRD_PARTY_NOTICES.txt       every library and asset licence
    VERSION.txt                   the version and the commit it was built from
    LICENSE                       TankGame's own (zlib)

The version is src/core/Version.h's (a different --version is refused, so a
package never claims a version its programs don't report). --list prints the
package's file list instead of writing it.

`web` packages the browser version (python tools/bootstrap.py --web --build
release builds it) into dist/TankGame-<version>-web.tar.gz, for a web server:
tools/package_web.py says what is in it. `check` on it plays it in a headless
Chrome (--no-client: only checks its files; --gpu: draws with the graphics card).

`check` unpacks a package into a scratch folder and tests it as a player
would get it: every library a program or library in it needs is either in
the package or part of the operating system (the clean-machine check), each
program starts from there (finding its data beside it, never the
repository's), the server reports the package's version, the compilers
check a shipped map and script, and the client joins the server and plays.
--no-client skips the client (machines with no display or GPU).
"""
from __future__ import annotations

import argparse
import hashlib
import io
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import zipfile
from dataclasses import dataclass
from pathlib import Path

import bootstrap
import package_web

ROOT = Path(__file__).resolve().parent.parent
PROGRAMS = ["client", "editor", "server", "mapc", "scriptc"]
DOCS = ["docs/EDITOR.md", "docs/SCRIPTING.md"]
# The Visual C++ runtime the programs link against, shipped beside them
# (app-local deployment, as the Visual Studio redistributable terms allow).
VC_RUNTIME = ["msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"]

# Files under data/ that never ship: editor and OS leftovers.
DATA_SKIP = re.compile(r"(^|/)(\.[^/]*|__pycache__|Thumbs\.db|desktop\.ini)(/|$)|(~|\.bak|\.tmp|\.pyc|\.swp)$",
                       re.IGNORECASE)

# The libraries linked into the programs, with their licences (paths in
# vendor/). doctest is only in the tests, so it isn't listed.
@dataclass(frozen=True)
class Library:
    name: str
    version: str
    licence: str
    files: tuple[str, ...]
    used_by: str = "all programs"


LIBRARIES = [
    Library("SDL", "3.4.22", "zlib", ("vendor/SDL3/LICENSE.txt",), "client, editor"),
    Library("ENet", "1.3.18", "MIT", ("vendor/enet/LICENSE",)),
    Library("JSON for Modern C++ (nlohmann/json)", "3.12.0", "MIT", ()),
    Library("GLM", "1.0.3", "MIT (the Happy Bunny licence is its alternative)", ("vendor/glm/copying.txt",)),
    Library("spdlog", "1.17.0", "MIT", ("vendor/spdlog/LICENSE",)),
    Library("BLAKE3", "1.8.9", "CC0 1.0, or Apache 2.0", ("vendor/blake3/LICENSE_CC0", "vendor/blake3/LICENSE_A2")),
    Library("cgltf", "1.15", "MIT", ("vendor/cgltf/LICENSE",), "client, editor"),
    Library("RmlUi", "6.3", "MIT", ("vendor/RmlUi/LICENSE.txt",), "client"),
    Library("Dear ImGui", "1.93.1", "MIT", ("vendor/imgui/LICENSE.txt",), "editor"),
    Library("ImGuizmo", "(vendored, see vendor/imguizmo/TANKGAME.md)", "MIT", ("vendor/imguizmo/LICENSE",), "editor"),
    Library("FreeType", "2.15.0", "FreeType License (FTL)", ("vendor/freetype/LICENSE.TXT",), "client"),
    Library("libsodium", "1.0.23", "ISC", ("vendor/libsodium/LICENSE",)),
    Library("Mbed TLS", "4.3.0", "Apache 2.0", ("vendor/mbedtls/LICENSE",)),
    Library("IXWebSocket", "13.0.0", "BSD 3-Clause", ("vendor/ixwebsocket/LICENSE.txt",)),
    Library("stb_vorbis", "1.25", "MIT, or public domain", ("vendor/stb_vorbis/LICENSE",), "client"),
]

# The browser version's: some of the above, and what comes with Emscripten.
WEB_LEAVES_OUT = {"ENet", "Mbed TLS", "IXWebSocket", "Dear ImGui", "ImGuizmo", "SDL"}


def web_libraries() -> list[Library]:
    emscripten = bootstrap.find_emscripten()
    dawn = emscripten / "cache/ports/emdawnwebgpu/emdawnwebgpu_pkg/webgpu/src/LICENSE"
    version = bootstrap.EMSCRIPTEN_VERSION
    return [Library("SDL", f"main branch, commit {bootstrap.WEB_SDL_COMMIT[:12]}", "zlib", ("vendor/SDL3/LICENSE.txt",)),
            *(Library(l.name, l.version, l.licence, l.files) for l in LIBRARIES if l.name not in WEB_LEAVES_OUT),
            Library("Emscripten", version, "MIT, or University of Illinois/NCSA", (emscripten / "LICENSE",)),
            Library("musl", f"with Emscripten {version}", "MIT", (emscripten / "system/lib/libc/musl/COPYRIGHT",)),
            Library("LLVM's libc++, libc++abi, libunwind and compiler-rt", f"with Emscripten {version}",
                    "Apache 2.0 with LLVM exceptions", (emscripten / "system/lib/libcxx/LICENSE.TXT",)),
            Library("Dawn's WebGPU bindings (emdawnwebgpu)", f"with Emscripten {version}", "BSD 3-Clause", (dawn,))]


# nlohmann/json is vendored as its header alone: its licence is the header's
# SPDX line, MIT, whose text is this.
NLOHMANN_MIT = """MIT License

Copyright (c) 2013-2025 Niels Lohmann <https://nlohmann.me>

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
"""

# Licences of the assets under data/ (each file is in the package as well).
ASSET_LICENCES = [
    ("Sound effects (data/sounds/)", "data/sounds/LICENSES.md"),
    ("Lato fonts (data/ui/fonts/)", "data/ui/fonts/LICENSE-Lato.txt"),
]

# What a program may need from the operating system rather than the package.
WINDOWS_SYSTEM = {
    "advapi32.dll", "bcrypt.dll", "comdlg32.dll", "crypt32.dll", "d3d12.dll", "dwmapi.dll", "dxgi.dll",
    "gdi32.dll", "hid.dll", "imm32.dll", "kernel32.dll", "ntdll.dll", "ole32.dll", "oleaut32.dll",
    "setupapi.dll", "shell32.dll", "shlwapi.dll", "user32.dll", "uxtheme.dll", "version.dll",
    "winmm.dll", "ws2_32.dll", "iphlpapi.dll", "secur32.dll", "userenv.dll", "dbghelp.dll", "cfgmgr32.dll",
}
LINUX_SYSTEM = {
    "libc.so.6", "libm.so.6", "libstdc++.so.6", "libgcc_s.so.1", "ld-linux-x86-64.so.2",
    "libpthread.so.0", "libdl.so.2", "librt.so.1",
}


class PackageError(Exception):
    pass


# ---------------------------------------------------------------- the version

def read_version() -> str:
    text = (ROOT / "src" / "core" / "Version.h").read_text()
    m = re.search(r'VERSION_STRING\s*=\s*"([^"]+)"', text)
    if not m:
        raise PackageError("no VERSION_STRING in src/core/Version.h")
    return m.group(1)


def git_commit() -> str:
    """The commit packaged, with '-modified' when the tree has changes; '' without git."""
    try:
        sha = subprocess.run(["git", "rev-parse", "--short=12", "HEAD"], cwd=ROOT, capture_output=True,
                             text=True, check=True).stdout.strip()
        dirty = subprocess.run(["git", "status", "--porcelain", "--untracked-files=no", "--", "src", "data"],
                               cwd=ROOT, capture_output=True, text=True, check=True).stdout.strip()
        return sha + ("-modified" if dirty else "")
    except (OSError, subprocess.CalledProcessError):
        return ""


# --------------------------------------------------------------- the contents

def data_files(root: Path = ROOT) -> list[str]:
    """Every file under data/ that ships, as 'data/...' paths, sorted."""
    out = []
    for path in sorted((root / "data").rglob("*")):
        rel = path.relative_to(root).as_posix()
        if path.is_file() and not DATA_SKIP.search(rel[len("data/"):]):
            out.append(rel)
    return out


def vc_runtime_dir() -> Path:
    """The newest Visual C++ runtime folder of the Visual Studio found by vswhere."""
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / \
        "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if not vswhere.exists():
        raise PackageError("vswhere.exe not found: the Visual C++ runtime comes from a Visual Studio install")
    vs = subprocess.run([str(vswhere), "-latest", "-prerelease", "-property", "installationPath"],
                        capture_output=True, text=True).stdout.strip()
    found = []
    for crt in Path(vs, "VC", "Redist", "MSVC").glob("*/x64/Microsoft.VC14*.CRT"):
        version = tuple(int(p) for p in crt.parent.parent.name.split(".") if p.isdigit())
        found.append((version, crt))
    if not found:
        raise PackageError(f"no Visual C++ runtime under {vs}\\VC\\Redist\\MSVC")
    return max(found)[1]


@dataclass
class Entry:
    path: str                 # in the package, under its top folder
    source: Path | None = None
    text: str | None = None   # generated files
    executable: bool = False
    strip: bool = False       # Linux binaries: shipped without their debug symbols


def program_name(name: str, platform: str) -> str:
    return name + ".exe" if platform == "windows" else name


def manifest(platform: str, bin_dir: Path, version: str, commit: str, vc_dir: Path | None = None) -> list[Entry]:
    """Everything in a package, in order. Raises PackageError naming what's missing."""
    entries: list[Entry] = []
    missing: list[str] = []

    linux = platform == "linux"

    def add(path: str, source: Path, executable: bool = False, strip: bool = False):
        if source.is_file():
            entries.append(Entry(path, source=source, executable=executable, strip=strip))
        else:
            missing.append(str(source))

    for name in PROGRAMS:
        exe = program_name(name, platform)
        add(exe, bin_dir / exe, executable=True, strip=linux)
    if platform == "windows":
        add("SDL3.dll", bin_dir / "SDL3.dll")
        if vc_dir is None:
            missing.append("the Visual C++ runtime (no folder given)")
        else:
            for dll in VC_RUNTIME:
                add(dll, vc_dir / dll)
    else:
        add("libSDL3.so.0", bin_dir / "libSDL3.so.0", strip=True)
    shaders = sorted(p for p in (bin_dir / "shaders").glob("*") if p.is_file())
    if not shaders:
        missing.append(str(bin_dir / "shaders" / "*"))
    for shader in shaders:
        add("shaders/" + shader.name, shader)
    for rel in data_files():
        add(rel, ROOT / rel)
    for rel in DOCS:
        add(rel, ROOT / rel)
    add("LICENSE", ROOT / "LICENSE")
    entries.append(Entry("README.txt", text=players_readme(platform, version)))
    entries.append(Entry("THIRD_PARTY_NOTICES.txt", text=third_party_notices(platform)))
    entries.append(Entry("VERSION.txt", text=f"TankGame {version}\nplatform: {platform}-x64\n"
                                             f"commit: {commit or 'unknown'}\n"))
    if missing:
        raise PackageError("missing from the build (build Release first?):\n  " + "\n  ".join(missing))
    return entries


def package_name(version: str, platform: str) -> str:
    return f"TankGame-{version}-web" if platform == "web" else f"TankGame-{version}-{platform}-x64"


def archive_name(version: str, platform: str) -> str:
    return package_name(version, platform) + (".zip" if platform == "windows" else ".tar.gz")


# ------------------------------------------------------------ generated texts

def third_party_notices(platform: str) -> str:
    libraries = web_libraries() if platform == "web" else LIBRARIES
    rule = "=" * 78
    out = ["TankGame includes the following third-party software and assets. Each is",
           "listed with its licence; the licence texts follow.", ""]
    for lib in libraries:
        out.append(f"  {lib.name} {lib.version}: {lib.licence}" + (f" ({lib.used_by})" if platform != "web" else ""))
    if platform == "windows":
        out.append("  Microsoft Visual C++ runtime (msvcp140.dll, vcruntime140.dll, vcruntime140_1.dll):")
        out.append("    redistributed under the Microsoft Visual Studio licence terms")
    for name, rel in ASSET_LICENCES:
        out.append(f"  {name}: " + ("below" if platform == "web" else f"see {rel}"))
    out.append("")
    for lib in libraries:
        out += [rule, f"{lib.name} {lib.version}", rule, ""]
        if not lib.files:
            out.append(NLOHMANN_MIT)
        for rel in lib.files:
            text = (ROOT / rel).read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n").strip()
            if len(lib.files) > 1:
                out.append(f"--- {Path(rel).name} ---")
            out += [text, ""]
    for name, rel in ASSET_LICENCES:
        out += [rule, name, rule, "",
                (ROOT / rel).read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n").strip(), ""]
    return "\n".join(out) + "\n"


def players_readme(platform: str, version: str) -> str:
    exe = ".exe" if platform == "windows" else ""
    run = (lambda p: f"{p}{exe}") if platform == "windows" else (lambda p: f"./{p}")
    logs = (r"%APPDATA%\TankGame\TankGame\logs" if platform == "windows"
            else "~/.local/share/TankGame/TankGame/logs")
    if platform == "windows":
        needs = ("Windows 10 or 11, 64-bit, with a graphics card that runs Direct3D 12 or Vulkan.\n"
                 "Everything else it needs is in this folder.")
    else:
        needs = ("64-bit Linux with glibc 2.38 and libstdc++ from GCC 13 or later (Ubuntu 24.04,\n"
                 "Debian 13, Fedora 39 or newer), a Vulkan graphics driver, and X11 or Wayland.\n"
                 "The server needs no graphics.")
    return f"""TankGame {version}
{'=' * (9 + len(version))}

Multiplayer tank combat: build a tank from a chassis, weapons and accessories,
then fight in free-for-all, team deathmatch or capture the flag.

What you need
-------------
{needs}

Playing
-------
Start {run('client')}. The main menu opens on Online: sign in at the top (it finishes
in your web browser), then press Quickplay, or pick a server from the list.

To play without a server or signing in, set the play mode to Bots (a match
against bots) or Solo (explore a map alone). Or, from the command line:

    {run('client')} --bots 7 --map gatehouse --mode tdm

To join a server by its address, type it under the server list, or:

    {run('client')} --connect HOST[:PORT]

The game signs in through its own master server. To use another, give its
address once with --central URL and the client remembers it. Your settings
(sound, effects, graphics, the servers you've used) are kept in your user
folder, not here.

Controls
--------
    W / S          drive forward / reverse      A / D       turn the hull
    Mouse          aim the turret               Left click  main weapon
    Right click    alternate weapon             Space       active accessory
    Tab            loadout screen               Q (hold)    scoreboard
    B              score list                   R           crosshair mode
    F1-F4          presets                      F5-F7       starter builds
    Enter          chat (online)                F8 / F10    rooms / lobby
    P              performance overlay          Esc         menu
    F11            full screen                  H           show these in the game

Settings, on the main menu and in the Esc menu, changes the keys, the mouse
sensitivity, the display, the graphics and the sound.

If something goes wrong
-----------------------
The game keeps log files, and a report if it crashes. Settings, Help opens
their folder: send us the newest files whose names start with "client". They
can include your player name, the servers you joined and your computer's user
name. The game itself sends them to no one.

If it won't start, the folder is
{logs}

Hosting a server
----------------
The server needs UDP port 27650 (or --port N) open to players. A server
everyone can join without accounts:

    {run('server')} --no-auth --map gatehouse --mode tdm --bots 6

Several rooms from a config file (data/server.json is a sample):

    {run('server')} --no-auth --config data/server.json

Run {run('server')} with no arguments to list every option.

Making maps and rules
---------------------
{run('editor')} edits maps, tank models' setups and room scripts; see
docs/EDITOR.md and docs/SCRIPTING.md. {run('mapc')} and {run('scriptc')} check
and compile maps and scripts from the command line.

Licences
--------
TankGame is under the zlib license (LICENSE).
THIRD_PARTY_NOTICES.txt lists the libraries and assets it uses and
their licences. VERSION.txt says exactly which build this is.
"""


# ------------------------------------------------------------------- writing

def entry_bytes(e: Entry) -> bytes:
    if e.text is not None:
        return e.text.encode("utf-8")
    if not e.strip:
        return e.source.read_bytes()
    # Debug symbols stay in the build (bin/) for reading crash reports.
    strip = shutil.which("strip")
    if not strip:
        raise PackageError("strip not found (binutils): needed to package Linux binaries")
    with tempfile.TemporaryDirectory() as tmp:
        copy = Path(tmp) / e.source.name
        shutil.copyfile(e.source, copy)
        subprocess.run([strip, "--strip-unneeded", str(copy)], check=True)
        return copy.read_bytes()


def write_archive(entries: list[Entry], out_file: Path, top: str) -> None:
    out_file.parent.mkdir(parents=True, exist_ok=True)
    tmp = out_file.with_name(out_file.name + ".partial")
    stamp = time.time()
    if out_file.suffix == ".zip":
        with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for e in entries:
                info = zipfile.ZipInfo(f"{top}/{e.path}", time.localtime(stamp)[:6])
                info.compress_type = zipfile.ZIP_DEFLATED
                info.external_attr = (0o755 if e.executable else 0o644) << 16
                z.writestr(info, entry_bytes(e))
    else:
        with tarfile.open(tmp, "w:gz", compresslevel=9) as t:
            dirs = set()
            for e in entries:
                parts = f"{top}/{e.path}".split("/")
                for i in range(1, len(parts)):
                    d = "/".join(parts[:i])
                    if d not in dirs:
                        dirs.add(d)
                        info = tarfile.TarInfo(d)
                        info.type, info.mode, info.mtime = tarfile.DIRTYPE, 0o755, int(stamp)
                        t.addfile(info)
                data = entry_bytes(e)
                info = tarfile.TarInfo(f"{top}/{e.path}")
                info.size, info.mtime = len(data), int(stamp)
                info.mode = 0o755 if e.executable else 0o644
                t.addfile(info, io.BytesIO(data))
    tmp.replace(out_file)


# ------------------------------------------------------------------ checking

def pe_imports(data: bytes) -> list[str]:
    """The DLLs a Windows program or library imports (plain and delay-loaded)."""
    if data[:2] != b"MZ":
        raise PackageError("not a PE file")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise PackageError("not a PE file")
    sections, opt_size = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    dirs = opt + (112 if struct.unpack_from("<H", data, opt)[0] == 0x20B else 96)
    table = []
    for i in range(sections):
        s = opt + opt_size + 40 * i
        vsize, va, rsize, raw = struct.unpack_from("<IIII", data, s + 8)
        table.append((va, max(vsize, rsize), raw))

    def offset(rva):
        for va, size, raw in table:
            if va <= rva < va + size:
                return raw + rva - va
        raise PackageError(f"RVA {rva:#x} outside every section")

    def name_at(rva):
        o = offset(rva)
        return data[o:data.index(b"\0", o)].decode("ascii")

    names = []
    for index, size, name_field in ((1, 20, 12), (13, 32, 4)):  # imports, delay-load imports
        rva = struct.unpack_from("<I", data, dirs + 8 * index)[0]
        if not rva:
            continue
        o = offset(rva)
        while any(data[o:o + size]):
            names.append(name_at(struct.unpack_from("<I", data, o + name_field)[0]))
            o += size
    return names


def elf_needed(data: bytes) -> list[str]:
    """The shared libraries a Linux program or library needs (DT_NEEDED)."""
    if data[:4] != b"\x7fELF" or data[4] != 2:
        raise PackageError("not a 64-bit ELF file")
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum = struct.unpack_from("<HH", data, 0x3A)
    sections = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]
    out = []
    for s in sections:
        if s[1] != 6:  # SHT_DYNAMIC
            continue
        strtab = sections[s[6]]
        for o in range(s[4], s[4] + s[5], 16):
            tag, val = struct.unpack_from("<qQ", data, o)
            if tag == 0:
                break
            if tag == 1:  # DT_NEEDED
                start = strtab[4] + val
                out.append(data[start:data.index(b"\0", start)].decode())
    return out


def glibc_needed(data: bytes) -> tuple[str, str]:
    """The newest GLIBC_ and GLIBCXX_ symbol versions a Linux binary asks for."""
    def newest(prefix):
        found = {tuple(int(x) for x in m.decode().split(".")) for m in re.findall(prefix + rb"([0-9]+(?:\.[0-9]+)+)", data)}
        return ".".join(map(str, max(found))) if found else "-"
    return newest(rb"GLIBC_"), newest(rb"GLIBCXX_")


def audit_libraries(folder: Path, platform: str) -> list[str]:
    """Each binary's libraries, all in the package or the OS; returns problems (empty: none)."""
    problems = []
    if platform == "windows":
        present = {p.name.lower() for p in folder.iterdir() if p.suffix.lower() == ".dll"}
        for f in sorted(folder.iterdir()):
            if f.suffix.lower() not in (".exe", ".dll"):
                continue
            for dll in pe_imports(f.read_bytes()):
                low = dll.lower()
                if low in present or low in WINDOWS_SYSTEM or low.startswith(("api-ms-win-", "ext-ms-")):
                    continue
                problems.append(f"{f.name} needs {dll}, which is neither in the package nor part of Windows")
    else:
        present = {p.name for p in folder.iterdir() if ".so" in p.name}
        for f in sorted(folder.iterdir()):
            if not f.is_file() or f.read_bytes()[:4] != b"\x7fELF":
                continue
            data = f.read_bytes()
            for lib in elf_needed(data):
                if lib not in present and lib not in LINUX_SYSTEM:
                    problems.append(f"{f.name} needs {lib}, which is neither in the package nor a base library")
            glibc, glibcxx = glibc_needed(data)
            print(f"  {f.name}: GLIBC {glibc}, GLIBCXX {glibcxx}")
    return problems


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def wait_for_line(proc: subprocess.Popen, lines: list[str], pattern: str, timeout: float) -> bool:
    """Reads the process's output into `lines` until a line matches (True) or it ends or times out."""
    found = threading.Event()

    def pump():
        for line in proc.stdout:
            lines.append(line.rstrip("\n"))
            if re.search(pattern, line):
                found.set()
        found.set()

    threading.Thread(target=pump, daemon=True).start()
    found.wait(timeout)
    return any(re.search(pattern, l) for l in lines)


def check(archive: Path, run_client: bool, port: int | None) -> int:
    platform = "windows" if archive.name.endswith(".zip") else "linux"
    version = re.match(r"TankGame-(.+)-(windows|linux)-x64", archive.name)
    if not version:
        raise PackageError(f"{archive.name}: not a package name (TankGame-<version>-<platform>-x64)")
    version = version.group(1)
    scratch = Path(tempfile.mkdtemp(prefix="tankgame-check-"))
    failures: list[str] = []
    try:
        if platform == "windows":
            with zipfile.ZipFile(archive) as z:
                z.extractall(scratch)
        else:
            with tarfile.open(archive) as t:
                t.extractall(scratch, filter="tar")
        folder = scratch / package_name(version, platform)
        print(f"unpacked to {folder}")

        print("libraries: every one in the package or the operating system")
        problems = audit_libraries(folder, platform)
        failures += problems
        print("  ok" if not problems else "\n".join("  " + p for p in problems))

        # The programs run from elsewhere, with nothing pointing them at the
        # repository: they must find data/ beside themselves.
        env = {k: v for k, v in os.environ.items() if k != "TANKGAME_DATA"}
        elsewhere = scratch / "cwd"
        elsewhere.mkdir()
        env["TANKGAME_LOGS"] = str(scratch / "logs")
        exe = lambda name: str(folder / program_name(name, platform))

        for args, what in (([exe("mapc"), "--check", "gatehouse"], "mapc checks a shipped map"),
                           ([exe("scriptc"), "--check", "modes/ctf", "--map", "twin_bases"],
                            "scriptc checks a shipped script")):
            r = subprocess.run(args, cwd=elsewhere, env=env, capture_output=True, text=True, timeout=120)
            ok = r.returncode == 0
            print(f"{what}: {'ok' if ok else 'FAILED'}")
            if not ok:
                failures.append(f"{what}: exit {r.returncode}\n{r.stdout}{r.stderr}")

        port = port or free_port()
        server = subprocess.Popen([exe("server"), "--no-auth", "--port", str(port), "--bots", "2"], cwd=elsewhere,
                                  env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        server_lines: list[str] = []
        try:
            up = wait_for_line(server, server_lines, r"listening on UDP port", 60)
            print(f"server starts: {'ok' if up else 'FAILED'}")
            if not up:
                failures.append("the server didn't start:\n" + "\n".join(server_lines[-20:]))
            elif not any(f"TankGame server {version} " in l for l in server_lines):
                failures.append(f"the server doesn't report version {version}:\n" + "\n".join(server_lines[:3]))
            else:
                print(f"server reports {version}: ok")
            if up and run_client:
                client = subprocess.Popen([exe("client"), "--connect", f"127.0.0.1:{port}", "--no-auth",
                                           "--no-sound", "--no-remember", "--name", "PackageCheck", "--frames", "600"],
                                          cwd=elsewhere, env=env, stdout=subprocess.PIPE,
                                          stderr=subprocess.STDOUT, text=True)
                client_lines: list[str] = []
                joined = wait_for_line(client, client_lines, r"joined as client", 90)
                try:
                    client.wait(timeout=120)
                except subprocess.TimeoutExpired:
                    client.kill()
                    failures.append("the client didn't finish its frames")
                ok = joined and client.returncode == 0
                print(f"client joins and plays 600 frames: {'ok' if ok else 'FAILED'}")
                if not ok:
                    failures.append(f"the client (exit {client.returncode}):\n" + "\n".join(client_lines[-25:]))
        finally:
            server.terminate()
            try:
                server.wait(timeout=10)
            except subprocess.TimeoutExpired:
                server.kill()
    finally:
        shutil.rmtree(scratch, ignore_errors=True)
    if failures:
        print("\nFAILED:\n" + "\n\n".join(failures))
        return 1
    print(f"\n{archive.name}: all checks passed")
    return 0


# ---------------------------------------------------------------------- main

def write_checksum(archive: Path) -> str:
    """Writes <archive>.sha256 and returns the digest. Always with \\n: sha256sum -c takes a \\r as part of the name."""
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    archive.with_name(archive.name + ".sha256").write_text(f"{digest}  {archive.name}\n", newline="\n")
    return digest


def build_web(argv: list[str]) -> int:
    p = argparse.ArgumentParser(prog="package.py web")
    p.add_argument("--config", default="Release")
    p.add_argument("--out", type=Path, default=ROOT / "dist")
    a = p.parse_args(argv)
    version = read_version()
    top = package_name(version, "web")
    texts = {"THIRD_PARTY_NOTICES.txt": third_party_notices("web"),
             "VERSION.txt": f"TankGame {version}\nplatform: web\ncommit: {git_commit() or 'unknown'}\n"}
    with tempfile.TemporaryDirectory(prefix="tankgame-web-") as scratch:
        folder = Path(scratch) / top
        package_web.build(folder, a.config, data_files(), texts)
        out = a.out / archive_name(version, "web")
        files = sorted(f for f in folder.rglob("*") if f.is_file())
        write_archive([Entry(f.relative_to(folder).as_posix(), source=f) for f in files], out, top)
        first, everything = package_web.sizes(folder)
    digest = write_checksum(out)
    print(f"{out} ({len(files)} files, {out.stat().st_size / (1024 * 1024):.1f} MB)\nsha256 {digest}\n"
          f"a player downloads {first / (1024 * 1024):.1f} MB for the menu, "
          f"{everything / (1024 * 1024):.1f} MB with every model and map")
    return 0


def check_web(archive: Path, run_client: bool, gpu: bool) -> int:
    with tempfile.TemporaryDirectory(prefix="tankgame-check-") as scratch:
        with tarfile.open(archive) as t:
            t.extractall(scratch, filter="data")
        folder = Path(scratch) / archive.name.removesuffix(".tar.gz")
        problems = package_web.audit(folder) if folder.is_dir() else [f"no {folder.name}/ in it"]
        print("files: " + ("every one the page names is there, and no others" if not problems else "FAILED\n  " +
                           "\n  ".join(problems)), flush=True)
        ok = not problems
        if ok and run_client:
            ok = package_web.check_in_browser(folder, ["--gpu"] if gpu else [])
    print(f"\n{archive.name}: " + ("all checks passed" if ok else "FAILED"))
    return 0 if ok else 1


def main(argv: list[str]) -> int:
    if argv[:1] == ["web"]:
        return build_web(argv[1:])
    if argv[:1] == ["check"]:
        p = argparse.ArgumentParser(prog="package.py check")
        p.add_argument("archive", type=Path)
        p.add_argument("--no-client", action="store_true", help="skip the client (no display or GPU)")
        p.add_argument("--port", type=int)
        p.add_argument("--gpu", action="store_true", help="the browser version: draw with the graphics card")
        a = p.parse_args(argv[1:])
        if a.archive.name.endswith("-web.tar.gz"):
            return check_web(a.archive, not a.no_client, a.gpu)
        return check(a.archive, not a.no_client, a.port)

    p = argparse.ArgumentParser(prog="package.py", description=__doc__.split("\n\n")[0])
    p.add_argument("--platform", choices=["windows", "linux"],
                   default="windows" if sys.platform == "win32" else "linux")
    p.add_argument("--config", default="Release")
    p.add_argument("--out", type=Path, default=ROOT / "dist")
    p.add_argument("--version")
    p.add_argument("--list", action="store_true", help="print the file list instead of writing the package")
    a = p.parse_args(argv)

    version = read_version()
    if a.version and a.version != version:
        raise PackageError(f"--version {a.version}, but the programs report {version} (src/core/Version.h)")
    bin_dir = ROOT / "bin" / f"{a.platform}-{a.config}"
    vc_dir = vc_runtime_dir() if a.platform == "windows" else None
    entries = manifest(a.platform, bin_dir, version, git_commit(), vc_dir)
    top = package_name(version, a.platform)
    if a.list:
        for e in entries:
            print(f"{top}/{e.path}")
        return 0
    out = a.out / archive_name(version, a.platform)
    write_archive(entries, out, top)
    digest = write_checksum(out)
    size = out.stat().st_size / (1024 * 1024)
    print(f"{out} ({len(entries)} files, {size:.1f} MB)\nsha256 {digest}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except (PackageError, package_web.WebPackageError) as e:
        print(f"package.py: {e}", file=sys.stderr)
        sys.exit(1)
