#!/usr/bin/env python3
"""Generate placeholder tank models (data/models/tank_<chassis>.glb) from data/defs/chassis.json.

Each model is a node hierarchy the game articulates by name:
    hull   (root, origin at the bottom centre, forward = +Z)
    └ turret  (at the chassis turretPivot; rotated for aim yaw)
      └ barrel (at the pivot; mesh runs along +Z for muzzleLength; pitched for aim)
Built from coloured boxes so the geometry matches the simulation's numbers exactly.

Usage: python tools/make_placeholder_models.py
"""
import json
import re
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DATA = ROOT / "data"

COLORS = {
    "body": [0.34, 0.42, 0.26, 1.0],
    "tread": [0.13, 0.13, 0.12, 1.0],
    "turret": [0.40, 0.49, 0.30, 1.0],
    "barrel": [0.20, 0.21, 0.19, 1.0],
}


def load_json_with_comments(path):
    text = path.read_text(encoding="utf-8")
    text = re.sub(r"^\s*//.*$", "", text, flags=re.MULTILINE)
    return json.loads(text)


def box(lo, hi):
    """24 vertices / 36 indices for an axis-aligned box with outward CCW faces."""
    positions, normals, indices = [], [], []
    for axis in range(3):
        for sign in (-1, 1):
            n = [0.0, 0.0, 0.0]
            n[axis] = float(sign)
            u_axis, v_axis = (axis + 1) % 3, (axis + 2) % 3
            corners = []
            for uu, vv in ((0, 0), (1, 0), (1, 1), (0, 1)):
                p = [0.0, 0.0, 0.0]
                p[axis] = hi[axis] if sign > 0 else lo[axis]
                p[u_axis] = hi[u_axis] if uu else lo[u_axis]
                p[v_axis] = hi[v_axis] if vv else lo[v_axis]
                corners.append(p)
            # Winding check: (c1 - c0) x (c2 - c0) must point along n.
            a = [corners[1][i] - corners[0][i] for i in range(3)]
            b = [corners[2][i] - corners[0][i] for i in range(3)]
            cross = [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
            ccw = sum(cross[i] * n[i] for i in range(3)) > 0
            base = len(positions)
            positions += corners
            normals += [n] * 4
            order = (0, 1, 2, 0, 2, 3) if ccw else (0, 2, 1, 0, 3, 2)
            indices += [base + k for k in order]
    return positions, normals, indices


class GlbBuilder:
    def __init__(self):
        self.bin = bytearray()
        self.gltf = {
            "asset": {"version": "2.0", "generator": "TankGame make_placeholder_models.py"},
            "scene": 0, "scenes": [{"nodes": [0]}],
            "nodes": [], "meshes": [], "materials": [], "accessors": [], "bufferViews": [],
        }
        self.material_ids = {}

    def _view(self, data, target):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.gltf["bufferViews"].append({"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data), "target": target})
        self.bin += data
        return len(self.gltf["bufferViews"]) - 1

    def _accessor(self, view, comp, count, kind, **extra):
        self.gltf["accessors"].append({"bufferView": view, "componentType": comp, "count": count, "type": kind, **extra})
        return len(self.gltf["accessors"]) - 1

    def material(self, name):
        if name not in self.material_ids:
            self.gltf["materials"].append({"name": name, "pbrMetallicRoughness": {
                "baseColorFactor": COLORS[name], "metallicFactor": 0.1, "roughnessFactor": 0.8}})
            self.material_ids[name] = len(self.gltf["materials"]) - 1
        return self.material_ids[name]

    def mesh(self, name, parts):
        """parts: list of (material name, lo, hi)."""
        primitives = []
        for mat, lo, hi in parts:
            pos, nrm, idx = box(lo, hi)
            pos_view = self._view(b"".join(struct.pack("<3f", *p) for p in pos), 34962)
            nrm_view = self._view(b"".join(struct.pack("<3f", *n) for n in nrm), 34962)
            idx_view = self._view(struct.pack(f"<{len(idx)}H", *idx), 34963)
            mins = [min(p[i] for p in pos) for i in range(3)]
            maxs = [max(p[i] for p in pos) for i in range(3)]
            primitives.append({
                "attributes": {
                    "POSITION": self._accessor(pos_view, 5126, len(pos), "VEC3", min=mins, max=maxs),
                    "NORMAL": self._accessor(nrm_view, 5126, len(nrm), "VEC3"),
                },
                "indices": self._accessor(idx_view, 5123, len(idx), "SCALAR"),
                "material": self.material(mat),
            })
        self.gltf["meshes"].append({"name": name, "primitives": primitives})
        return len(self.gltf["meshes"]) - 1

    def node(self, name, mesh, translation=(0, 0, 0), children=()):
        node = {"name": name, "mesh": mesh, "translation": list(translation)}
        if children:
            node["children"] = list(children)
        self.gltf["nodes"].append(node)
        return len(self.gltf["nodes"]) - 1

    def write(self, path):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.gltf["buffers"] = [{"byteLength": len(self.bin)}]
        js = json.dumps(self.gltf, separators=(",", ":")).encode()
        js += b" " * ((4 - len(js) % 4) % 4)
        total = 12 + 8 + len(js) + 8 + len(self.bin)
        with open(path, "wb") as f:
            f.write(struct.pack("<4sII", b"glTF", 2, total))
            f.write(struct.pack("<I4s", len(js), b"JSON") + js)
            f.write(struct.pack("<I4s", len(self.bin), b"BIN\0") + self.bin)


def make_tank(chassis):
    w, h, l = chassis["hitbox"]
    px, py, pz = chassis["turretPivot"]
    muzzle = chassis["muzzleLength"]
    body_top = py - 0.22 * h
    turret_half_h = py - body_top
    barrel_r = 0.07 * w

    g = GlbBuilder()
    # Reserve node 0 for the hull (root); children are added first, so build in order.
    g.gltf["nodes"].append(None)
    barrel_mesh = g.mesh("barrel", [("barrel", [-barrel_r, -barrel_r, 0.0], [barrel_r, barrel_r, muzzle])])
    barrel = g.node("barrel", barrel_mesh)
    turret_mesh = g.mesh("turret", [("turret", [-0.28 * w, -turret_half_h, -0.24 * l], [0.28 * w, turret_half_h, 0.18 * l])])
    turret = g.node("turret", turret_mesh, (px, py, pz), [barrel])
    tread_w = 0.13 * w
    hull_mesh = g.mesh("hull", [
        ("body", [-0.5 * w + tread_w, 0.18 * h, -0.5 * l + 0.1], [0.5 * w - tread_w, body_top, 0.5 * l - 0.1]),
        ("tread", [-0.5 * w, 0.0, -0.5 * l], [-0.5 * w + tread_w, 0.45 * h, 0.5 * l]),
        ("tread", [0.5 * w - tread_w, 0.0, -0.5 * l], [0.5 * w, 0.45 * h, 0.5 * l]),
    ])
    g.gltf["nodes"][0] = {"name": "hull", "mesh": hull_mesh, "children": [turret]}
    return g


def main():
    defs = load_json_with_comments(DATA / "defs" / "chassis.json")["chassis"]
    for name, chassis in defs.items():
        out = DATA / chassis["model"]
        out.parent.mkdir(parents=True, exist_ok=True)
        make_tank(chassis).write(out)
        print(f"wrote {out.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
