"""Build the placeholder props (data/models/props/*.glb) in Blender.

Run headless from the repository root:
    blender -b --factory-startup --python tools/blender/make_props.py [-- NAME...]
(names, such as "bunker", build only those props).

Each prop is built from coloured primitives and exported as glb (+Y up, the
model's origin at its bottom centre, its front facing +Z). Collision is
authored as empties named col_box*, col_ramp* or col_cyl*: unit primitives
(-0.5..0.5) under the empty's transform, drawn in Blender as cubes of display
size 0.5 so they show the shape they describe. The game reads them (see
src/sim/ModelCollision.h) and never draws them. The bunker has none: its
collision is set up in the editor's model inspector (bunker.model.json).

Coordinates below are in game axes (x right, y up, z forward); Blender is Z up
with -Y forward, so g2b() converts.
"""
import math
import sys
from pathlib import Path

import bmesh
import bpy

ROOT = Path(__file__).resolve().parent.parent.parent
OUT = ROOT / "data" / "models" / "props"
sys.path.insert(0, str(Path(__file__).resolve().parent))
import pbr_style


def g2b(x, y, z):
    """Game position -> Blender position."""
    return (x, -z, y)


def g2b_size(w, h, d):
    """Game size (x, y, z) -> Blender scale (x, y, z)."""
    return (w, d, h)


_materials = {}


def reset():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    _materials.clear()  # the reset deleted them


def material(name, rgb):
    if name in _materials:
        return _materials[name]
    if "wood" in name:
        kind, wear, nscale, bump = "wood", 0.08, 12.0, 0.10
    elif "concrete" in name:
        kind, wear, nscale, bump = "concrete", 0.14, 16.0, 0.14
    elif "metal" in name:
        kind, wear, nscale, bump = "metal", 0.08, 22.0, 0.07
    else:  # painted stripe, roof
        kind, wear, nscale, bump = "paint", 0.10, 18.0, 0.08
    m = pbr_style.make_styled_material(name, rgb, kind=kind, wear_dist=wear, noise_scale=nscale, bump_strength=bump)
    _materials[name] = m
    return m


def finish(obj, mat):
    obj.data.materials.append(mat)
    bpy.ops.object.select_all(action="DESELECT")
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj
    bpy.ops.object.transform_apply(location=False, rotation=True, scale=True)
    bpy.ops.object.shade_flat()
    return obj


def box(name, center, size, mat, yaw=0.0):
    """Box centred at a game position, size in game axes, turned by yaw degrees."""
    bpy.ops.mesh.primitive_cube_add(size=1.0, location=g2b(*center))
    obj = bpy.context.active_object
    obj.name = name
    obj.scale = g2b_size(*size)
    obj.rotation_euler = (0.0, 0.0, math.radians(yaw))
    return finish(obj, mat)


def cylinder(name, center, radius, height, mat, segments=16):
    bpy.ops.mesh.primitive_cylinder_add(vertices=segments, radius=radius, depth=height, location=g2b(*center))
    obj = bpy.context.active_object
    obj.name = name
    return finish(obj, mat)


def prism(name, profile, length, mat):
    """A profile in the game's (z, y) plane, extruded along x from -length/2 to +length/2."""
    mesh = bpy.data.meshes.new(name)
    bm = bmesh.new()
    left = [bm.verts.new(g2b(-length / 2, y, z)) for z, y in profile]
    right = [bm.verts.new(g2b(length / 2, y, z)) for z, y in profile]
    n = len(profile)
    bm.faces.new(list(reversed(left)))
    bm.faces.new(right)
    for i in range(n):
        j = (i + 1) % n
        bm.faces.new([left[i], left[j], right[j], right[i]])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new(name, mesh)
    bpy.context.collection.objects.link(obj)
    return finish(obj, mat)


def wedge(name, center, size, mat):
    """Ramp: bottom at center.y - h/2, rising from the -z end to the +z end (as the game's ramps)."""
    w, h, d = size
    cx, cy, cz = center
    profile = [(cz - d / 2, cy - h / 2), (cz + d / 2, cy - h / 2), (cz + d / 2, cy + h / 2)]
    obj = prism(name, profile, w, mat)
    obj.location = (cx, 0.0, 0.0)
    bpy.ops.object.transform_apply(location=True, rotation=False, scale=False)
    return obj


def collider(kind, index, center, size, yaw=0.0):
    """kind: box, ramp or cyl. center is the primitive's centre; size its full extent."""
    empty = bpy.data.objects.new(f"col_{kind}_{index}", None)
    empty.empty_display_type = "CUBE"
    empty.empty_display_size = 0.5
    empty.location = g2b(*center)
    empty.scale = g2b_size(*size)
    empty.rotation_euler = (0.0, 0.0, math.radians(yaw))
    bpy.context.collection.objects.link(empty)
    return empty


def export(name):
    pbr_style.bake_scene_meshes(name, res=512, exclude_glow=False)
    OUT.mkdir(parents=True, exist_ok=True)
    path = OUT / f"{name}.glb"
    bpy.ops.export_scene.gltf(
        filepath=str(path),
        export_format="GLB",
        export_yup=True,
        export_apply=True,
        export_animations=False,
        export_cameras=False,
        export_lights=False,
    )
    print(f"make_props: wrote {path.relative_to(ROOT)}")


# --- Props -------------------------------------------------------------------

WOOD = (0.55, 0.38, 0.20)
WOOD_DARK = (0.36, 0.24, 0.12)
CONCRETE = (0.62, 0.62, 0.58)
STRIPE = (0.85, 0.68, 0.12)
METAL = (0.42, 0.45, 0.48)
METAL_DARK = (0.25, 0.27, 0.29)
ROOF = (0.55, 0.20, 0.16)


def crate_geometry(prefix, base, size, yaw=0.0):
    """A crate: a box with darker frame boards on four sides."""
    x, y, z = base
    s = size
    c = (x, y + s / 2, z)
    box(f"{prefix}_body", c, (s * 0.96, s * 0.96, s * 0.96), material("wood", WOOD), yaw)
    t = s * 0.12  # board width
    for dy in (-1, 1):  # top and bottom frame boards running along x and z
        box(f"{prefix}_frame_x{dy}", (x, y + s / 2 + dy * (s / 2 - t / 2), z), (s, t, s * 1.0), material("wood_dark", WOOD_DARK), yaw)
    for corner, (sx, sz) in enumerate(((-1, -1), (-1, 1), (1, -1), (1, 1))):
        ox, oz = sx * (s / 2 - t / 2), sz * (s / 2 - t / 2)
        r = math.radians(yaw)
        wx = x + ox * math.cos(r) + oz * math.sin(r)
        wz = z - ox * math.sin(r) + oz * math.cos(r)
        box(f"{prefix}_post{corner}", (wx, y + s / 2, wz), (t, s, t), material("wood_dark", WOOD_DARK), yaw)


def make_crate():
    reset()
    crate_geometry("crate", (0, 0, 0), 1.6)
    collider("box", 0, (0, 0.8, 0), (1.6, 1.6, 1.6))
    export("crate")


def make_crate_stack():
    reset()
    s = 1.6
    crate_geometry("a", (-0.85, 0, 0), s)
    crate_geometry("b", (0.85, 0, 0.1), s)
    crate_geometry("c", (0.0, s, 0.05), s, yaw=20.0)
    collider("box", 0, (-0.85, s / 2, 0), (s, s, s))
    collider("box", 1, (0.85, s / 2, 0.1), (s, s, s))
    collider("box", 2, (0.0, s * 1.5, 0.05), (s, s, s), yaw=20.0)
    export("crate_stack")


def make_barrier():
    reset()
    length, height = 3.0, 1.1
    # Jersey barrier profile (z, y): wide foot, sloped faces, narrow top.
    profile = [(-0.4, 0.0), (0.4, 0.0), (0.4, 0.08), (0.24, 0.32), (0.15, height), (-0.15, height),
               (-0.24, 0.32), (-0.4, 0.08)]
    prism("barrier_body", profile, length * 0.98, material("concrete", CONCRETE))
    box("barrier_stripe", (0, 0.7, 0), (length, 0.12, 0.42), material("stripe", STRIPE))
    collider("box", 0, (0, height / 2, 0), (length, height, 0.8))
    export("barrier")


def make_tower():
    reset()
    leg, spread, deck = 0.4, 1.6, 5.0
    metal = material("metal", METAL)
    for i, (sx, sz) in enumerate(((-1, -1), (-1, 1), (1, -1), (1, 1))):
        box(f"leg{i}", (sx * spread, deck / 2, sz * spread), (leg, deck, leg), metal)
        collider("box", i, (sx * spread, deck / 2, sz * spread), (leg, deck, leg))
        box(f"post{i}", (sx * 1.9, deck + 1.35, sz * 1.9), (0.18, 2.4, 0.18), metal)
    for i, (dx, dz, w, d) in enumerate(((0, -1.6, 3.6, 0.15), (0, 1.6, 3.6, 0.15), (-1.6, 0, 0.15, 3.6))):
        box(f"brace{i}", (dx, 1.2, dz), (w, 0.15, d), material("metal_dark", METAL_DARK))
    box("deck", (0, deck + 0.15, 0), (4.0, 0.3, 4.0), material("wood", WOOD))
    collider("box", 4, (0, deck + 0.15, 0), (4.0, 0.3, 4.0))
    for i, (dx, dz, w, d) in enumerate(((0, -1.95, 4.0, 0.1), (0, 1.95, 4.0, 0.1), (-1.95, 0, 0.1, 4.0),
                                        (1.95, 0, 0.1, 4.0))):
        box(f"rail{i}", (dx, deck + 1.1, dz), (w, 0.1, d), metal)
    box("roof", (0, deck + 2.65, 0), (4.6, 0.2, 4.6), material("roof", ROOF))
    collider("box", 5, (0, deck + 2.65, 0), (4.6, 0.2, 4.6))
    export("tower")


def make_ramp():
    reset()
    w, h, d = 4.0, 1.5, 6.0
    wedge("ramp_deck", (0, h / 2, 0), (w, h, d), material("metal", METAL))
    for i, sx in enumerate((-1, 1)):
        wedge(f"ramp_rail{i}", (sx * (w / 2 + 0.1), h / 2 + 0.1, 0), (0.2, h + 0.2, d), material("stripe", STRIPE))
    collider("ramp", 0, (0, h / 2, 0), (w, h, d))
    export("ramp")


def make_pillar():
    reset()
    cylinder("pillar_shaft", (0, 2.0, 0), 0.9, 4.0, material("concrete", CONCRETE), segments=20)
    cylinder("pillar_cap", (0, 4.15, 0), 1.05, 0.3, material("metal_dark", METAL_DARK), segments=20)
    collider("cyl", 0, (0, 2.0, 0), (1.8, 4.0, 1.8))
    collider("cyl", 1, (0, 4.15, 0), (2.1, 0.3, 2.1))
    export("pillar")


def make_bunker():
    """A concrete bunker, open at the back, with a firing slit in the front.

    No col_ empties: its colliders come from bunker.model.json, made in the
    editor's model inspector."""
    reset()
    concrete = material("concrete", CONCRETE)
    w, d, wall, h, slit_lo, slit_hi, roof = 8.0, 6.0, 0.5, 2.2, 1.2, 1.7, 0.4
    front = d / 2 - wall / 2
    box("front_low", (0, slit_lo / 2, front), (w, slit_lo, wall), concrete)
    box("front_lintel", (0, (slit_hi + h) / 2, front), (w, h - slit_hi, wall), concrete)
    for i, sx in enumerate((-1, 1)):
        box(f"side{i}", (sx * (w / 2 - wall / 2), h / 2, 0), (wall, h, d), concrete)
        # the slit's ends, so it is a slit and not a gap between walls
        box(f"slit_post{i}", (sx * (w / 2 - 0.75), (slit_lo + slit_hi) / 2, front), (1.0, slit_hi - slit_lo, wall),
            concrete)
    box("roof", (0, h + roof / 2, 0), (w + 0.4, roof, d + 0.4), material("metal_dark", METAL_DARK))
    box("stripe", (0, slit_lo - 0.1, d / 2 + 0.01), (w, 0.2, 0.02), material("stripe", STRIPE))
    export("bunker")


PROPS = {"crate": make_crate, "crate_stack": make_crate_stack, "barrier": make_barrier, "tower": make_tower,
         "ramp": make_ramp, "pillar": make_pillar, "bunker": make_bunker}

if __name__ == "__main__":
    names = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else list(PROPS)
    for name in names:
        if name not in PROPS:
            sys.exit(f"make_props: no prop '{name}' (props: {', '.join(PROPS)})")
        PROPS[name]()
    sys.exit(0)
