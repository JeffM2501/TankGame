#!/usr/bin/env python3
"""Build vendored SDL3 with CMake (once), then generate projects with Premake.

Usage:
    python tools/bootstrap.py               # vs2026 on Windows, gmake on Linux
    python tools/bootstrap.py ninja         # any premake action
    python tools/bootstrap.py --rebuild-sdl # force an SDL3 rebuild
"""
import argparse
import platform
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
IS_WINDOWS = platform.system() == "Windows"
SYSTEM = "windows" if IS_WINDOWS else "linux"
SDL_SRC = ROOT / "vendor" / "SDL3"
SDL_BUILD = ROOT / "build" / "sdl3" / f"build-{SYSTEM}"
SDL_INSTALL = ROOT / "build" / "sdl3" / f"install-{SYSTEM}"
SDL_CONFIG = "RelWithDebInfo"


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
        configure += ["-G", "Visual Studio 18 2026", "-A", "x64"]
    run(configure)
    run([cmake, "--build", SDL_BUILD, "--config", SDL_CONFIG, "--parallel"])
    run([cmake, "--install", SDL_BUILD, "--config", SDL_CONFIG, "--prefix", SDL_INSTALL])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("action", nargs="?", default="vs2026" if IS_WINDOWS else "gmake")
    parser.add_argument("--rebuild-sdl", action="store_true")
    parser.add_argument("--sdl-generator", help="CMake generator for SDL3 (default: VS 2026 on Windows)")
    args = parser.parse_args()

    if args.rebuild_sdl or not sdl_installed():
        build_sdl(args.sdl_generator)
    run([find_premake(), f"--file={ROOT / 'premake5.lua'}", args.action])


if __name__ == "__main__":
    main()
