#!/usr/bin/env python3
"""Compile src/render/shaders/*.hlsl for SDL_GPU.

Each file must define VSMain and PSMain; .hlsli files beside them are
includes (a change to one rebuilds everything). Outputs, in the given directory:
    <name>.vert.spv / <name>.frag.spv   (Vulkan, all platforms)
    <name>.vert.dxil / <name>.frag.dxil (Direct3D 12, Windows only)
Up-to-date outputs are skipped, so this is cheap to run on every build.
With --all, both formats are built whatever the platform (the tests use it
to check every shader compiles for Direct3D 12 and Vulkan).

Usage: python tools/compile_shaders.py [--all] <output-dir>
"""
import platform
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "src" / "render" / "shaders"
IS_WINDOWS = platform.system() == "Windows"


def find_dxc():
    local = ROOT / "tools" / "bin" / ("windows/dxc/dxc.exe" if IS_WINDOWS else "linux/dxc/bin/dxc")
    if local.exists():
        return local
    found = shutil.which("dxc")
    if found:
        return Path(found)
    sys.exit(f"compile_shaders: dxc not found (expected {local} or on PATH)")


def main():
    args = sys.argv[1:]
    every_format = "--all" in args
    args = [a for a in args if a != "--all"]
    if len(args) != 1:
        sys.exit(__doc__)
    out_dir = Path(args[0])
    out_dir.mkdir(parents=True, exist_ok=True)
    dxc = find_dxc()

    stages = [("vert", "VSMain", "vs_6_0"), ("frag", "PSMain", "ps_6_0")]
    formats = [("spv", ["-spirv", "-fspv-target-env=vulkan1.1"])]
    if IS_WINDOWS or every_format:
        formats.append(("dxil", []))

    failed = False
    includes = max((p.stat().st_mtime for p in SRC.glob("*.hlsli")), default=0.0)
    for src in sorted(SRC.glob("*.hlsl")):
        for stage, entry, profile in stages:
            for ext, extra in formats:
                out = out_dir / f"{src.stem}.{stage}.{ext}"
                if out.exists() and out.stat().st_mtime >= max(src.stat().st_mtime, includes):
                    continue
                cmd = [str(dxc), "-nologo", "-T", profile, "-E", entry, "-O3", *extra, str(src), "-Fo", str(out)]
                result = subprocess.run(cmd, capture_output=True, text=True)
                if result.returncode != 0:
                    failed = True
                    sys.stderr.write(result.stdout + result.stderr)
                    out.unlink(missing_ok=True)
                else:
                    print(f"compile_shaders: {src.name} {stage} -> {out.name}")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
