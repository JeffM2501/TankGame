"""Build the projectile, drone, flag and team marker models in Blender.

Run headless from the repository root:
    blender -b --factory-startup --python tools/blender/make_gameplay_models.py [-- NAME...]
(names, such as "proj_rocket", build only those).

defs/visuals.json names them:
- "projectiles" gives each projectile weapon a model (data/models/projectiles):
  origin at its centre, nose along +Z. The game turns it to face where it is
  flying. Tracers and bolts are all glow; shells, rockets and missiles have a
  glowing tracer or exhaust at the back so they read at speed.
- "drone" is the Drone Turret (data/models/objects/drone_turret): origin at its
  bottom centre, front +Z, about 1.2 m across like its hitbox. Its "turret"
  node (pivot 1 m up, where the gun fires from) turns to aim. The painted parts
  take the owner's team colour; the metal ones don't.
- "flag" is the capture-the-flag flag (data/models/objects/flag): a 4 m metal
  pole, origin at its foot, and a "cloth" node (pivot on the pole, 3.5 m up)
  that the game sways. The cloth takes the team colour, so it is light grey.
- "marker" is the team marker over tanks in team modes
  (data/models/objects/team_marker): a downward arrow, origin at its tip, that
  spins slowly. It takes the team colour, so it is light grey too.

Each is exported as glb (+Y up), with no colliders. The helpers (materials,
boxes, cylinders, cones, game-to-Blender axes) are make_pickups.py's.
"""
import math
import sys
from pathlib import Path

import bpy

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pbr_style
from make_pickups import box, cone, cylinder, finish, g2b, material, reset

ROOT = Path(__file__).resolve().parent.parent.parent
MODELS = ROOT / "data" / "models"


def export(folder, name):
    pbr_style.bake_scene_meshes(name, res=512, exclude_glow=True)
    out = MODELS / folder
    out.mkdir(parents=True, exist_ok=True)
    path = out / f"{name}.glb"
    bpy.ops.export_scene.gltf(filepath=str(path), export_format="GLB", export_yup=True,
                              export_apply=True, export_animations=False)
    print(f"wrote {path}")


def glow(name, rgb, strength=5.0):
    return material(name, rgb, roughness=0.3, glow=strength)


def tube(name, z0, z1, radius, mat, segments=12, y=0.0, x=0.0):
    """A cylinder lying along +Z from z0 to z1."""
    bpy.ops.mesh.primitive_cylinder_add(vertices=segments, radius=radius, depth=z1 - z0,
                                        location=g2b(x, y, (z0 + z1) / 2))
    obj = bpy.context.active_object
    obj.name = name
    obj.rotation_euler = (math.radians(90.0), 0.0, 0.0)
    return finish(obj, mat)


def nose(name, z0, z1, radius, mat, segments=12, top=0.0, y=0.0, x=0.0):
    """A cone lying along Z: `radius` at z0, `radius * top` at z1 (z1 < z0 points it backwards)."""
    length = abs(z1 - z0)
    bpy.ops.mesh.primitive_cone_add(vertices=segments, radius1=radius, radius2=radius * top, depth=length,
                                    location=g2b(x, y, (z0 + z1) / 2))
    obj = bpy.context.active_object
    obj.name = name
    obj.rotation_euler = (math.radians(90.0 if z1 > z0 else -90.0), 0.0, 0.0)
    return finish(obj, mat)


def fins(name, z, length, span, thick, radius, mat, count=4, turn=45.0):
    """Flat fins round a body of `radius`, centred at z along the body."""
    r = radius + span / 2
    for i in range(count):
        a = math.radians(turn + i * 360.0 / count)
        bpy.ops.mesh.primitive_cube_add(size=1.0, location=g2b(math.cos(a) * r, math.sin(a) * r, z))
        obj = bpy.context.active_object
        obj.name = f"{name}_{i}"
        obj.scale = (span, length, thick)  # Blender axes: radial, along the body, thickness
        obj.rotation_euler = (0.0, -a, 0.0)  # its radial side out from the body's axis
        finish(obj, mat)


def node(name, at):
    """An empty: a node the game moves (turret, cloth), pivoting at `at`."""
    empty = bpy.data.objects.new(name, None)
    empty.location = g2b(*at)
    bpy.context.scene.collection.objects.link(empty)
    bpy.context.view_layer.update()
    return empty


def parent_to(parent, objects):
    bpy.context.view_layer.update()
    for obj in objects:
        world = obj.matrix_world.copy()
        obj.parent = parent
        obj.matrix_world = world


# --- Projectiles -------------------------------------------------------------

def proj_bullet():
    """Machine gun, chain gun and shotgun rounds: a thin warm tracer streak."""
    reset()
    core = glow("Tracer", (1.0, 0.85, 0.45), 6.0)
    tube("streak", -0.45, 0.25, 0.035, core, segments=8)
    nose("tip", 0.25, 0.33, 0.035, core, segments=8)
    nose("tail", -0.45, -0.7, 0.035, core, segments=8)
    export("projectiles", "proj_bullet")


def proj_bolt():
    """Blaster: a cyan energy bolt, a bright core in a pointed sheath."""
    reset()
    sheath = glow("Bolt", (0.45, 0.95, 1.0), 4.0)
    core = glow("BoltCore", (0.9, 1.0, 1.0), 8.0)
    tube("sheath", -0.3, 0.3, 0.11, sheath, segments=10)
    nose("front", 0.3, 0.55, 0.11, sheath, segments=10)
    nose("back", -0.3, -0.75, 0.11, sheath, segments=10)
    tube("core", -0.4, 0.42, 0.06, core, segments=8)
    export("projectiles", "proj_bolt")


def proj_shell():
    """Cannon: a steel shell with a copper driving band and a glowing tracer base."""
    reset()
    steel = material("Steel", (0.42, 0.44, 0.46), roughness=0.5, metallic=0.85, kind="metal")
    copper = material("Band", (0.72, 0.42, 0.24), roughness=0.45, metallic=0.85, kind="brass")
    trace = glow("Tracer", (1.0, 0.7, 0.3), 6.0)
    r = 0.1
    tube("body", -0.3, 0.12, r, steel, segments=14)
    nose("ogive", 0.12, 0.38, r, steel, segments=14, top=0.12)
    tube("band", -0.22, -0.16, r * 1.06, copper, segments=14)
    tube("tracer", -0.33, -0.3, r * 0.7, trace, segments=12)
    export("projectiles", "proj_shell")


def proj_mortar():
    """Mortar: a fat olive bomb with a tail boom and four fins."""
    reset()
    body = material("Bomb", (0.34, 0.38, 0.22), roughness=0.75, metallic=0.05, kind="paint")
    steel = material("Steel", (0.3, 0.31, 0.33), roughness=0.55, metallic=0.85, kind="metal")
    fuze = glow("Fuze", (1.0, 0.6, 0.2), 4.0)
    r = 0.14
    tube("body", -0.12, 0.12, r, body, segments=14)
    nose("nose", 0.12, 0.34, r, body, segments=14, top=0.25)
    nose("taper", -0.12, -0.26, r, body, segments=14, top=0.4)
    tube("boom", -0.44, -0.24, 0.045, steel, segments=10)
    fins("fin", -0.38, 0.14, 0.11, 0.012, 0.045, steel)
    tube("fuze", 0.33, 0.38, 0.035, fuze, segments=8)
    tube("tracer", -0.47, -0.44, 0.04, fuze, segments=8)
    export("projectiles", "proj_mortar")


def proj_rocket():
    """Rockets: a slim white rocket with a red nose, four tail fins and an orange exhaust."""
    reset()
    body = material("Body", (0.82, 0.82, 0.78), roughness=0.7, metallic=0.05, kind="paint")
    red = material("Nose", (0.72, 0.16, 0.12), roughness=0.7, metallic=0.05, kind="paint")
    steel = material("Steel", (0.25, 0.26, 0.28), roughness=0.55, metallic=0.85, kind="metal")
    flame = glow("Exhaust", (1.0, 0.5, 0.15), 7.0)
    r = 0.075
    tube("body", -0.36, 0.28, r, body, segments=12)
    nose("nose", 0.28, 0.5, r, red, segments=12, top=0.1)
    fins("fin", -0.28, 0.16, 0.08, 0.012, r, steel)
    nose("nozzle", -0.36, -0.44, r * 0.8, steel, segments=12, top=0.75)
    nose("flame", -0.44, -0.8, r * 0.7, flame, segments=10)
    export("projectiles", "proj_rocket")


def proj_missile():
    """Missiles: a larger grey missile with canards, a magenta band and a magenta exhaust."""
    reset()
    body = material("Body", (0.62, 0.64, 0.66), roughness=0.7, metallic=0.1, kind="paint")
    dark = material("Seeker", (0.12, 0.13, 0.15), roughness=0.4, metallic=0.2, kind="paint")
    band = glow("Band", (1.0, 0.3, 0.6), 2.5)
    steel = material("Steel", (0.25, 0.26, 0.28), roughness=0.55, metallic=0.85, kind="metal")
    flame = glow("Exhaust", (1.0, 0.45, 0.7), 7.0)
    r = 0.1
    tube("body", -0.5, 0.36, r, body, segments=14)
    nose("seeker", 0.36, 0.64, r, dark, segments=14, top=0.15)
    tube("band", 0.18, 0.24, r * 1.03, band, segments=14)
    fins("fin", -0.4, 0.2, 0.13, 0.014, r, steel)
    fins("canard", 0.26, 0.09, 0.06, 0.012, r, steel)
    nose("nozzle", -0.5, -0.58, r * 0.8, steel, segments=12, top=0.75)
    nose("flame", -0.58, -1.0, r * 0.7, flame, segments=10)
    export("projectiles", "proj_missile")


def proj_grenade():
    """Grenades: a ribbed green canister with a glowing fuze light (Heavy Grenade scales it up)."""
    reset()
    body = material("Canister", (0.3, 0.42, 0.2), roughness=0.75, metallic=0.05, kind="paint")
    steel = material("Steel", (0.25, 0.26, 0.28), roughness=0.55, metallic=0.85, kind="metal")
    light = glow("Fuze", (0.6, 1.0, 0.35), 5.0)
    r = 0.13
    tube("body", -0.13, 0.13, r, body, segments=14)
    for i, z in enumerate((-0.07, 0.0, 0.07)):
        tube(f"rib_{i}", z - 0.012, z + 0.012, r * 1.06, steel, segments=14)
    nose("cap_front", 0.13, 0.19, r, steel, segments=14, top=0.55)
    nose("cap_back", -0.13, -0.19, r, steel, segments=14, top=0.55)
    tube("fuze", 0.19, 0.23, 0.05, light, segments=10)
    export("projectiles", "proj_grenade")


# --- Drone Turret ------------------------------------------------------------

def drone_turret():
    """A squat tripod gun: a painted pedestal on a steel foot, a turning head with one barrel."""
    reset()
    paint = material("Armor_Drone", (0.5, 0.52, 0.5), roughness=0.78, metallic=0.04, kind="paint")
    steel = material("Steel", (0.22, 0.23, 0.25), roughness=0.6, metallic=0.85, kind="metal")
    eye = glow("Sensor", (1.0, 0.25, 0.2), 5.0)
    # Three splayed feet and a hub.
    for i in range(3):
        a = math.radians(90.0 + i * 120.0)
        # Its length (game z) turned to point out along angle a.
        box(f"leg_{i}", (math.cos(a) * 0.32, 0.12, math.sin(a) * 0.32), (0.12, 0.1, 0.62), steel, bevel=0.01,
            yaw=math.degrees(math.pi / 2 - a))
        box(f"pad_{i}", (math.cos(a) * 0.58, 0.03, math.sin(a) * 0.58), (0.2, 0.06, 0.2), steel)
    cylinder("hub", (0, 0.05, 0), 0.24, 0.2, steel, segments=10)
    cylinder("pedestal", (0, 0.25, 0), 0.2, 0.5, paint, segments=10)
    cylinder("ring", (0, 0.72, 0), 0.26, 0.06, steel, segments=12)

    # The head turns about the pivot 1 m up, where the gun fires from.
    pivot = node("turret", (0, 1.0, 0))
    head = [
        box("head", (0, 1.0, -0.04), (0.66, 0.4, 0.62), paint, bevel=0.03),
        box("roof", (0, 1.23, -0.08), (0.46, 0.08, 0.42), steel, bevel=0.01),
        box("mantlet", (0, 1.0, 0.31), (0.26, 0.24, 0.08), steel, bevel=0.01),
        tube("barrel", 0.3, 0.92, 0.055, steel, segments=10, y=1.0),
        tube("muzzle", 0.86, 0.96, 0.075, steel, segments=10, y=1.0),
        box("ammo_box", (0.4, 0.95, -0.08), (0.14, 0.22, 0.34), steel, bevel=0.01),
        box("eye", (-0.2, 1.08, 0.275), (0.12, 0.07, 0.02), eye),
    ]
    parent_to(pivot, head)
    export("objects", "drone_turret")


# --- Flag ----------------------------------------------------------------------

def flag():
    """A metal pole with a ball on top, and a waving cloth (team-coloured) on the 'cloth' node."""
    reset()
    steel = material("Pole", (0.7, 0.71, 0.74), roughness=0.4, metallic=0.9, kind="metal")
    cloth = material("Cloth", (0.86, 0.86, 0.86), roughness=0.9, metallic=0.0, kind="paint")
    cylinder("foot", (0, 0, 0), 0.16, 0.12, steel, segments=10)
    cylinder("pole", (0, 0.12, 0), 0.06, 3.9, steel, segments=10)
    bpy.ops.mesh.primitive_uv_sphere_add(segments=12, ring_count=8, radius=0.11, location=g2b(0, 4.05, 0))
    ball = bpy.context.active_object
    ball.name = "ball"
    finish(ball, steel)

    # The cloth: strips stepping back and forth, a chunky wave 1.5 m long, 0.9 m tall.
    pivot = node("cloth", (0, 3.5, 0))
    strips = []
    count, length = 6, 1.5
    w = length / count
    for i in range(count):
        x = 0.06 + w * (i + 0.5)
        z = 0.07 * math.sin(i * 1.3)
        sag = 0.03 * i
        strips.append(box(f"strip_{i}", (x, 3.5 - sag / 2, z), (w + 0.01, 0.9 - sag, 0.04), cloth))
    parent_to(pivot, strips)
    export("objects", "flag")


# --- Team marker -------------------------------------------------------------

def team_marker():
    """A chunky arrow pointing down at the tank: a four-sided head and a short shaft, origin at the tip."""
    reset()
    paint = material("Marker", (0.9, 0.9, 0.9), roughness=0.6, metallic=0.0, kind="paint")
    head, width = 0.42, 0.34
    bpy.ops.mesh.primitive_cone_add(vertices=4, radius1=0.0, radius2=width, depth=head,
                                    location=g2b(0, head / 2, 0))
    obj = bpy.context.active_object
    obj.name = "head"
    finish(obj, paint)
    box("shaft", (0, head + 0.17, 0), (0.22, 0.34, 0.22), paint, bevel=0.02)
    export("objects", "team_marker")


BUILDERS = {
    "proj_bullet": proj_bullet,
    "proj_bolt": proj_bolt,
    "proj_shell": proj_shell,
    "proj_mortar": proj_mortar,
    "proj_rocket": proj_rocket,
    "proj_missile": proj_missile,
    "proj_grenade": proj_grenade,
    "drone_turret": drone_turret,
    "flag": flag,
    "team_marker": team_marker,
}

if __name__ == "__main__":
    names = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else list(BUILDERS)
    for n in names:
        BUILDERS[n]()
