#!/usr/bin/env python3
"""Builds and serves the web spike (docs/WEB.md, milestone 1).

    python tools/web-spike/build.py shaders   # tools/compile_shaders.py --wgsl
    python tools/web-spike/build.py web       # the page, into build/web-spike/out
    python tools/web-spike/build.py serve     # http://localhost:8123; the page PUTs its capture and results here

Run tools/bootstrap.py --web first: it finds Emscripten and builds SDL.
"""
import concurrent.futures
import http.server
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
WORK = ROOT / "build" / "web-spike"
OUT = WORK / "out"


def shaders():
    sys.exit(subprocess.run([sys.executable, ROOT / "tools" / "compile_shaders.py", "--wgsl", OUT / "shaders"]).returncode)


def web():
    env = dict(os.environ, EM_CONFIG=str(ROOT / "build/emsdk/.emscripten"))
    objects = WORK / "obj"
    objects.mkdir(exist_ok=True)
    OUT.mkdir(exist_ok=True)
    emcc = ROOT / "build/emsdk/upstream/emscripten/em++.exe"
    flags = ["-std=c++20", "-O2", "-fwasm-exceptions", "-DGLM_FORCE_DEPTH_ZERO_TO_ONE", "-DGLM_FORCE_RADIANS",
             "-DSPDLOG_COMPILED_LIB", "-DNDEBUG"]
    for inc in ("src", "vendor/glm", "vendor/nlohmann_json/include", "vendor/spdlog/include", "vendor/cgltf",
                "build/sdl3/install-emscripten/include"):
        flags.append(f"-I{ROOT / inc}")
    sources = [HERE / "main.cpp", *sorted((ROOT / "vendor/spdlog/src").glob("*.cpp")), ROOT / "src/core/FrameProfile.cpp",
               *(ROOT / f"src/render/{n}.cpp" for n in ("Renderer", "Effects", "Shadows", "Sky", "ModelData", "Model")), ROOT / "src/sim/ModelCollision.cpp", ROOT / "src/sim/ModelSetup.cpp",
               ROOT / "src/core/Json.cpp"]

    headers = [*(ROOT / "src/render").glob("*.h"), *(ROOT / "src/core").glob("*.h")]

    def compile_one(src):
        obj = objects / f"{src.parent.name}_{src.stem}.o"
        inputs = [src, *headers] if src.parent.name != "src" else [src]  # (spdlog is vendored)
        if obj.exists() and obj.stat().st_mtime > max(p.stat().st_mtime for p in inputs):
            return obj, 0, ""
        r = subprocess.run([emcc, *flags, "-c", src, "-o", obj], capture_output=True, text=True, env=env)
        return obj, r.returncode, r.stderr

    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        built = list(pool.map(compile_one, sources))
    for _, code, text in built:
        if text:
            print(text, file=sys.stderr)
    if any(code for _, code, _ in built):
        sys.exit(1)
    subprocess.run([emcc, "-O2", "-fwasm-exceptions", "-sJSPI", "--use-port=emdawnwebgpu", "-sALLOW_MEMORY_GROWTH",
                    "-sEXIT_RUNTIME=0", *(o for o, _, _ in built), ROOT / "build/sdl3/install-emscripten/lib/libSDL3.a",
                    "--preload-file", f"{OUT / 'shaders'}@/shaders",
                    "--preload-file", f"{ROOT / 'data/models/tanks/tank_heavy_b50.glb'}@/tank.glb", "-o", OUT / "spike.js"], check=True, env=env)
    (OUT / "index.html").write_bytes((HERE / "index.html").read_bytes())
    print("built", ", ".join(f"{p.name} {p.stat().st_size:,}" for p in sorted(OUT.glob("spike.*"))))


class Handler(http.server.SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_PUT(self):
        size = int(self.headers.get("Content-Length", 0))
        name = {"/capture.png": "capture-web.png", "/results.json": "results-web.json"}.get(self.path)
        if not name or not 0 < size < 20_000_000:
            self.send_error(404)
            return
        (WORK / name).write_bytes(self.rfile.read(size))
        self.send_response(204)
        self.end_headers()


def serve():
    os.chdir(OUT)
    http.server.ThreadingHTTPServer(("127.0.0.1", 8123), Handler).serve_forever()


if __name__ == "__main__":
    {"shaders": shaders, "web": web, "serve": serve}[sys.argv[1]]()
