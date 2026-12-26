"""Build the pickup models (data/models/pickups/*.glb) in Blender.

Run headless from the repository root:
    blender -b --factory-startup --python tools/blender/make_pickups.py [-- NAME...]
(names, such as "pickup_ammo", build only those).

defs/visuals.json's "pickups" names them. The game draws each spinning and
bobbing above its pickup, so they are small (under a metre), bright, and read
from every side: the armour pickup is a green repair case with a glowing cross
on each face, the ammo pickup a yellow crate of shells with glowing tips. Each
is exported as glb (+Y up, origin at the bottom centre, front +Z) with no
colliders: pickups are collected by touch, not collided with.

Coordinates below are in game axes (x right, y up, z forward); Blender is Z up
with -Y forward, so g2b() converts.
"""
import math
import sys
from pathlib import Path

import bpy

ROOT = Path(__file__).resolve().parent.parent.parent
OUT = ROOT / "data" / "models" / "pickups"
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


def material(name, rgb, roughness=0.78, metallic=0.04, glow=0.0, kind="paint"):
    """Tank-matched procedural PBR material; `glow` is its emission strength."""
    if name in _materials:
        return _materials[name]
    if glow > 0.0:
        m = pbr_style.make_styled_material(name, rgb, kind="glow", glow=glow, rough_min=roughness)
    else:
        m = pbr_style.make_styled_material(
            name, rgb, kind=kind, metallic=metallic,
            rough_min=max(0.15, roughness - 0.08),
            rough_max=min(0.96, roughness + 0.08),
            wear_dist=0.06,
        )
    _materials[name] = m
    return m


def finish(obj, mat, bevel=0.0):
    obj.data.materials.append(mat)
    bpy.ops.object.select_all(action="DESELECT")
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj
    bpy.ops.object.transform_apply(location=False, rotation=True, scale=True)
    if bevel > 0.0:
        mod = obj.modifiers.new("bevel", "BEVEL")
        mod.width = bevel
        mod.segments = 2
        mod.limit_method = "ANGLE"
    bpy.ops.object.shade_flat()
    return obj


def box(name, center, size, mat, bevel=0.0, yaw=0.0):
    """Box centred at a game position, size in game axes, turned by yaw degrees."""
    bpy.ops.mesh.primitive_cube_add(size=1.0, location=g2b(*center))
    obj = bpy.context.active_object
    obj.name = name
    obj.scale = g2b_size(*size)
    obj.rotation_euler = (0.0, 0.0, math.radians(yaw))
    return finish(obj, mat, bevel)


def cylinder(name, bottom, radius, height, mat, segments=12):
    """Upright cylinder standing on a game position."""
    x, y, z = bottom
    bpy.ops.mesh.primitive_cylinder_add(vertices=segments, radius=radius, depth=height,
                                        location=g2b(x, y + height / 2, z))
    obj = bpy.context.active_object
    obj.name = name
    return finish(obj, mat)


def cone(name, bottom, radius, height, mat, segments=12, top=0.15):
    """Upright cone standing on a game position; `top` is its top radius over its bottom's."""
    x, y, z = bottom
    bpy.ops.mesh.primitive_cone_add(vertices=segments, radius1=radius, radius2=radius * top, depth=height,
                                    location=g2b(x, y + height / 2, z))
    obj = bpy.context.active_object
    obj.name = name
    return finish(obj, mat)


def export(name):
    pbr_style.bake_scene_meshes(name, res=512, exclude_glow=True)
    OUT.mkdir(parents=True, exist_ok=True)
    path = OUT / f"{name}.glb"
    bpy.ops.export_scene.gltf(filepath=str(path), export_format="GLB", export_yup=True,
                              export_apply=True, export_animations=False)
    print(f"wrote {path}")


def cross(name, center, facing, size, thick, mat):
    """A plus sign on a face: `facing` is the axis it stands out along ("x", "y" or "z")."""
    cx, cy, cz = center
    arm, bar = size, size * 0.32
    if facing == "z":
        box(f"{name}_v", center, (bar, arm, thick), mat)
        box(f"{name}_h", center, (arm, bar, thick), mat)
    elif facing == "x":
        box(f"{name}_v", center, (thick, arm, bar), mat)
        box(f"{name}_h", center, (thick, bar, arm), mat)
    else:
        box(f"{name}_v", center, (bar, thick, arm), mat)
        box(f"{name}_h", center, (arm, thick, bar), mat)


def pickup_armor():
    """A green repair case with strapped corners, a carry handle and a glowing cross on every face."""
    reset()
    body = material("Case", (0.16, 0.52, 0.22), roughness=0.78, metallic=0.04, kind="paint")
    strap = material("Strap", (0.12, 0.13, 0.14), roughness=0.68, metallic=0.62, kind="metal")
    glow = material("Cross", (0.75, 1.0, 0.8), roughness=0.3, glow=3.0)
    w, h, d = 0.7, 0.46, 0.46
    box("case", (0, h / 2, 0), (w, h, d), body, bevel=0.04)
    # Two straps around the case, left and right of the crosses.
    for i, x in enumerate((-0.27, 0.27)):
        box(f"strap_{i}", (x, h / 2, 0), (0.06, h + 0.02, d + 0.02), strap, bevel=0.01)
    # The handle: two posts and a grip.
    for i, x in enumerate((-0.14, 0.14)):
        box(f"post_{i}", (x, h + 0.04, 0), (0.04, 0.08, 0.05), strap)
    box("grip", (0, h + 0.09, 0), (0.34, 0.04, 0.06), strap, bevel=0.01)
    # A cross on the front, back, both ends and the lid.
    t = 0.02
    cross("cross_front", (0, h / 2, d / 2 + t / 2), "z", 0.26, t, glow)
    cross("cross_back", (0, h / 2, -d / 2 - t / 2), "z", 0.26, t, glow)
    cross("cross_left", (-w / 2 - t / 2, h / 2, 0), "x", 0.24, t, glow)
    cross("cross_right", (w / 2 + t / 2, h / 2, 0), "x", 0.24, t, glow)
    cross("cross_top_l", (-0.2, h + t / 2, 0), "y", 0.12, t, glow)
    cross("cross_top_r", (0.2, h + t / 2, 0), "y", 0.12, t, glow)
    export("pickup_armor")


def pickup_ammo():
    """A yellow crate with a dark rim and band, holding six brass shells with glowing tips."""
    reset()
    crate = material("Crate", (0.82, 0.58, 0.14), roughness=0.78, metallic=0.04, kind="paint")
    rim = material("Rim", (0.12, 0.12, 0.13), roughness=0.68, metallic=0.62, kind="metal")
    brass = material("Brass", (0.76, 0.58, 0.26), roughness=0.48, metallic=0.82, kind="brass")
    tip = material("Tip", (1.0, 0.55, 0.15), roughness=0.3, glow=3.0)
    w, h, d = 0.74, 0.3, 0.5
    box("crate", (0, h / 2, 0), (w, h, d), crate, bevel=0.03)
    # A dark band round the top edge, and another round the middle.
    box("rim", (0, h - 0.03, 0), (w + 0.02, 0.06, d + 0.02), rim, bevel=0.01)
    box("band", (0, h * 0.4, 0), (w + 0.012, 0.05, d + 0.012), rim)
    # Six shells standing up out of the crate, in two rows of three: a brass
    # case, a dark driving band, and a short blunt glowing tip.
    shell, band, nose = 0.2, 0.025, 0.09
    for row, z in enumerate((-0.11, 0.11)):
        for col, x in enumerate((-0.22, 0.0, 0.22)):
            y = h - 0.06
            cylinder(f"shell_{row}_{col}", (x, y, z), 0.065, shell, brass)
            cylinder(f"band_{row}_{col}", (x, y + shell, z), 0.068, band, rim)
            cone(f"tip_{row}_{col}", (x, y + shell + band, z), 0.065, nose, tip, top=0.35)
    export("pickup_ammo")


BUILDERS = {"pickup_armor": pickup_armor, "pickup_ammo": pickup_ammo}

if __name__ == "__main__":
    names = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else list(BUILDERS)
    for n in names:
        BUILDERS[n]()
