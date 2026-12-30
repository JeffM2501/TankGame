"""The browser version's package, for tools/package.py web and check (docs/WEB.md).

    TankGame-<version>-web/
        index.html            the page: ask for it again each time (no long caching)
        signed-in.html        where signing in comes back to
        a/NAME.HASH.EXT       everything else, named by its contents: cache it for good
        a/*.br, a/*.gz        the same, compressed, to send instead
        LICENSE, THIRD_PARTY_NOTICES.txt, VERSION.txt

The models and map textures are the repository's with their PNG pictures made
JPEGs where that is smaller, which needs Pillow. The page has a table of them,
with the originals' sizes and hashes, as those are what game servers compare.
"""
from __future__ import annotations

import functools
import hashlib
import http.server
import io
import json
import re
import shutil
import struct
import subprocess
import threading
from pathlib import Path

import bootstrap

ROOT = Path(__file__).resolve().parent.parent
MARKER = "const PACKAGE = null;"  # in tools/web/shell.html
JPEG_QUALITY = 90
BUILT = ["index.js", "index.wasm", "index.data"]
COMPRESSED = {".js", ".wasm", ".data", ".glb", ".html", ".txt"}


class WebPackageError(Exception):
    pass


# ----------------------------------------------------------------- the pictures

def smaller_picture(png: bytes) -> bytes:
    """The picture as a JPEG, or the PNG itself if that is smaller or has transparency."""
    try:
        from PIL import Image
    except ImportError:
        raise WebPackageError("Pillow is needed to make the pictures smaller: python -m pip install pillow") from None
    image = Image.open(io.BytesIO(png))
    if image.mode not in ("RGB", "L") or "transparency" in image.info:
        return png
    out = io.BytesIO()
    # Full colour resolution: normal maps and packed roughness aren't colours to the eye.
    image.save(out, "JPEG", quality=JPEG_QUALITY, subsampling=0, optimize=True)
    return min(png, out.getvalue(), key=len)


def smaller_model(glb: bytes) -> bytes:
    """A .glb with its embedded pictures made smaller, and nothing else changed."""
    magic, version, length = struct.unpack_from("<4sII", glb)
    json_size, json_type = struct.unpack_from("<II", glb, 12)
    if magic != b"glTF" or version != 2 or length != len(glb) or json_type != 0x4E4F534A:
        raise WebPackageError("not a glTF 2.0 binary")
    doc = json.loads(glb[20:20 + json_size])
    if 20 + json_size >= len(glb):
        return glb
    bin_size, bin_type = struct.unpack_from("<II", glb, 20 + json_size)
    if bin_type != 0x004E4942:
        raise WebPackageError("the second part isn't the binary buffer")
    data = glb[28 + json_size:28 + json_size + bin_size]
    if any(view.get("buffer", 0) != 0 for view in doc.get("bufferViews", [])):
        return glb  # it uses outside files too
    pictures = {image["bufferView"]: image for image in doc.get("images", []) if "bufferView" in image}
    out = bytearray()
    for index, view in enumerate(doc.get("bufferViews", [])):
        start = view.get("byteOffset", 0)
        part = data[start:start + view["byteLength"]]
        if index in pictures and part.startswith(b"\x89PNG"):
            part = smaller_picture(part)
            if part.startswith(b"\xff\xd8"):
                for image in doc["images"]:
                    if image.get("bufferView") == index:
                        image["mimeType"] = "image/jpeg"
        out += bytes(-len(out) % 4)
        view["byteOffset"], view["byteLength"] = len(out), len(part)
        out += part
    out += bytes(-len(out) % 4)
    doc["buffers"][0]["byteLength"] = len(out)
    text = json.dumps(doc, separators=(",", ":"), ensure_ascii=False).encode()
    text += b" " * (-len(text) % 4)
    return (struct.pack("<4sII", b"glTF", 2, 28 + len(text) + len(out)) +
            struct.pack("<II", len(text), 0x4E4F534A) + text + struct.pack("<II", len(out), 0x004E4942) + bytes(out))


def fetched_files(data_files: list[str], materials: str) -> list[str]:
    """Those the page downloads when needed: the models, and the textures defs/materials.json uses."""
    return [f for f in data_files if (f.startswith("data/models/") and f.endswith(".glb")) or
            (f.startswith("data/textures/") and f.endswith(".png") and f'"{Path(f).stem}"' in materials)]


# --------------------------------------------------------------- the package

def named(name: str, content: bytes) -> str:
    stem, _, extension = name.rpartition(".")
    return f"a/{stem}.{hashlib.sha256(content).hexdigest()[:12]}.{extension}"


def fill_page(page: str, names: dict[str, str], files: dict[str, dict]) -> str:
    if page.count(MARKER) != 1:
        raise WebPackageError(f"index.html doesn't have the line '{MARKER}' once (tools/web/shell.html)")
    table = json.dumps({"names": names, "files": files}, separators=(",", ":")).replace("<", "\\u003c")
    return page.replace(MARKER, f"const PACKAGE = {table};")


def original_hashes(node: Path, bin_dir: Path, files: list[str]) -> list[str]:
    """core/Hash.h's hash of each file, by that very code (tools/filehash)."""
    out = subprocess.run([str(node), str(bin_dir / "filehash.js"), *files], cwd=ROOT, capture_output=True, text=True)
    hashes = out.stdout.split()
    if out.returncode != 0 or len(hashes) != len(files) or not all(re.fullmatch("[0-9a-f]{64}", h) for h in hashes):
        raise WebPackageError("filehash failed:\n" + out.stdout + out.stderr)
    return hashes


def build(folder: Path, config: str, data_files: list[str], texts: dict[str, str]) -> None:
    """Writes the package's files into `folder`, from what bootstrap.py --web --build left in bin/."""
    bin_dir = ROOT / "bin" / f"emscripten-{config}"
    missing = [str(bin_dir / f) for f in [*BUILT, "index.html", "filehash.js"] if not (bin_dir / f).is_file()]
    if missing:
        raise WebPackageError("missing from the build (python tools/bootstrap.py --web --build release first?):\n  " +
                              "\n  ".join(missing))
    node = bootstrap.find_node(bootstrap.find_emscripten())
    (folder / "a").mkdir(parents=True)

    def put(name: str, content: bytes) -> str:
        path = named(name, content)
        (folder / path).write_bytes(content)
        return path

    names = {name: put(name, (bin_dir / name).read_bytes()) for name in BUILT}
    files = {}
    fetched = fetched_files(data_files, (ROOT / "data/defs/materials.json").read_text(encoding="utf-8"))
    for rel, digest in zip(fetched, original_hashes(node, bin_dir, fetched)):
        original = (ROOT / rel).read_bytes()
        content = smaller_model(original) if rel.endswith(".glb") else smaller_picture(original)
        name = Path(rel).name
        if content.startswith(b"\xff\xd8"):
            name = Path(rel).stem + ".jpg"
        files[rel] = {"url": put(name, content), "size": len(original), "hash": digest}
    page = fill_page((bin_dir / "index.html").read_text(encoding="utf-8"), names, files)
    (folder / "index.html").write_text(page, encoding="utf-8", newline="\n")
    shutil.copyfile(ROOT / "tools" / "web" / "signed-in.html", folder / "signed-in.html")
    shutil.copyfile(ROOT / "LICENSE", folder / "LICENSE")
    for name, text in texts.items():
        (folder / name).write_text(text, encoding="utf-8", newline="\n")
    big = [str(f) for f in sorted(folder.rglob("*")) if f.suffix in COMPRESSED]
    subprocess.run([str(node), str(ROOT / "tools" / "web" / "compress.mjs"), *big], check=True)


def sizes(folder: Path) -> tuple[int, int]:
    """Bytes a browser downloads for the menu, and for everything, compressed."""
    def sent(path: Path) -> int:
        small = path.with_name(path.name + ".br")
        return (small if small.is_file() else path).stat().st_size
    package = table_of(folder)
    first = sent(folder / "index.html") + sum(sent(folder / url) for url in package["names"].values())
    return first, first + sum(sent(folder / url) for url in {f["url"] for f in package["files"].values()})


# ------------------------------------------------------------------ checking

def table_of(folder: Path) -> dict:
    found = re.search(r"^const PACKAGE = (\{.*\});$", (folder / "index.html").read_text(encoding="utf-8"), re.MULTILINE)
    if not found:
        raise WebPackageError("index.html has no table of files")
    return json.loads(found.group(1))


def audit(folder: Path) -> list[str]:
    """What's wrong with an unpacked package's files (empty: nothing)."""
    problems = [f"no {name}" for name in ("index.html", "signed-in.html", "LICENSE", "THIRD_PARTY_NOTICES.txt", "VERSION.txt")
                if not (folder / name).is_file()]
    if problems:
        return problems
    package = table_of(folder)
    urls = {*package["names"].values(), *(f["url"] for f in package["files"].values())}
    for url in sorted(urls):
        path = folder / url
        if not path.is_file():
            problems.append(f"the page names {url}, which isn't there")
        elif url.split(".")[-2] != hashlib.sha256(path.read_bytes()).hexdigest()[:12]:
            problems.append(f"{url}: its contents don't match its name")
    present = {p.relative_to(folder).as_posix() for p in (folder / "a").iterdir() if p.suffix not in (".br", ".gz")}
    problems += [f"{extra} isn't used by the page" for extra in sorted(present - urls)]
    return problems


class Handler(http.server.SimpleHTTPRequestHandler):
    """Serves a package as Caddy does (deploy/tankgame.caddy), compressed files included."""

    def send_head(self):
        path = Path(self.translate_path(self.path))
        path = path / "index.html" if path.is_dir() else path
        small = path.with_name(path.name + ".br")
        self.compressed = small.is_file() and "br" in self.headers.get("Accept-Encoding", "")
        if not self.compressed:
            return super().send_head()
        self.send_response(200)
        self.send_header("Content-Type", self.guess_type(str(path)))
        self.send_header("Content-Encoding", "br")
        self.send_header("Content-Length", str(small.stat().st_size))
        self.end_headers()
        return small.open("rb")

    def log_message(self, *args):
        pass


def check_in_browser(folder: Path, extra: list[str]) -> bool:
    """Plays the package in a headless Chrome (tools/web/check.mjs)."""
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Handler, directory=str(folder)))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        node = bootstrap.find_node(bootstrap.find_emscripten())
        url = f"http://localhost:{server.server_port}/"
        return subprocess.run([str(node), str(ROOT / "tools" / "web" / "check.mjs"), url, *extra],
                              timeout=900).returncode == 0
    finally:
        server.shutdown()
