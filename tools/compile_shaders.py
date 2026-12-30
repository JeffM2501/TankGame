#!/usr/bin/env python3
"""Compile src/render/shaders/*.hlsl for SDL_GPU.

Each file must define VSMain and PSMain; .hlsli files beside them are
includes (a change to one rebuilds everything). Outputs, in the given directory:
    <name>.vert.spv / <name>.frag.spv   (Vulkan, all platforms)
    <name>.vert.dxil / <name>.frag.dxil (Direct3D 12, Windows only)
Up-to-date outputs are skipped, so this is cheap to run on every build.
With --all, both formats are built whatever the platform (the tests use it
to check every shader compiles for Direct3D 12 and Vulkan).
With --wgsl, only WGSL is written (<name>.vert.wgsl / <name>.frag.wgsl), for
the browser build: SPIR-V with SDL's WebGPU bindings and TG_WGSL defined,
translated by Taint (tools/taint).

Usage: python tools/compile_shaders.py [--all | --wgsl] <output-dir>
"""
import os
import platform
import shutil
import subprocess
import sys
import tempfile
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


def find_taint():
    tool = ROOT / "tools" / "bin" / ("windows/taint/spv2wgsl.exe" if IS_WINDOWS else "linux/taint/spv2wgsl")
    if not tool.exists():
        sys.exit(f"compile_shaders: {tool} not found (tools/taint/README.md says how to build it)")
    if not os.access(tool, os.X_OK):  # committed from Windows, which has no such flag
        tool.chmod(tool.stat().st_mode | 0o111)
    return tool


def wgsl_options():
    """DXC options that put each register where SDL's WebGPU backend wants it:
    texture N at binding 2N and its sampler at 2N+1, uniform buffers in the
    space after."""
    options = ["-spirv", "-fspv-target-env=vulkan1.1", "-DTG_WGSL"]
    for space in (0, 2):  # textures and samplers: vertex, fragment
        for n in range(8):
            options += ["-fvk-bind-register", f"t{n}", str(space), str(2 * n), str(space),
                        "-fvk-bind-register", f"s{n}", str(space), str(2 * n + 1), str(space)]
    for space in (1, 3):  # uniform buffers
        for n in range(4):
            options += ["-fvk-bind-register", f"b{n}", str(space), str(n), str(space)]
    return options


def translate(dxc_cmd, out):
    """Runs DXC into a temporary file, and that through Taint into `out`."""
    with tempfile.TemporaryDirectory() as tmp:
        spv = Path(tmp) / "shader.spv"
        result = subprocess.run([*dxc_cmd, "-Fo", str(spv)], capture_output=True, text=True)
        if result.returncode != 0:
            return result
        result = subprocess.run([str(find_taint()), str(spv)], capture_output=True, text=True, encoding="utf-8")
        if result.returncode == 0:
            out.write_text(result.stdout, encoding="utf-8", newline="\n")
        return result


def main():
    args = sys.argv[1:]
    every_format = "--all" in args
    web = "--wgsl" in args
    args = [a for a in args if a not in ("--all", "--wgsl")]
    if len(args) != 1:
        sys.exit(__doc__)
    out_dir = Path(args[0])
    out_dir.mkdir(parents=True, exist_ok=True)
    dxc = find_dxc()

    stages = [("vert", "VSMain", "vs_6_0"), ("frag", "PSMain", "ps_6_0")]
    formats = [("spv", ["-spirv", "-fspv-target-env=vulkan1.1"])]
    if IS_WINDOWS or every_format:
        formats.append(("dxil", []))
    if web:
        formats = [("wgsl", wgsl_options())]

    failed = False
    includes = max((p.stat().st_mtime for p in SRC.glob("*.hlsli")), default=0.0)
    for src in sorted(SRC.glob("*.hlsl")):
        for stage, entry, profile in stages:
            for ext, extra in formats:
                out = out_dir / f"{src.stem}.{stage}.{ext}"
                if out.exists() and out.stat().st_mtime >= max(src.stat().st_mtime, includes):
                    continue
                cmd = [str(dxc), "-nologo", "-T", profile, "-E", entry, "-O3", *extra, str(src)]
                if web:
                    result = translate(cmd, out)
                else:
                    result = subprocess.run([*cmd, "-Fo", str(out)], capture_output=True, text=True)
                if result.returncode != 0:
                    failed = True
                    sys.stderr.write(result.stdout + result.stderr)
                    out.unlink(missing_ok=True)
                else:
                    print(f"compile_shaders: {src.name} {stage} -> {out.name}")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
