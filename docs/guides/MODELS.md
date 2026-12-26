# Making models

Everything drawn in the game, apart from a map's plain shapes, is a glTF
model in `data/models/`. There are six kinds:

| Kind | Folder | Used by | Collides by |
|---|---|---|---|
| Props | `props/` | Maps, as `model` entities | Colliders authored with the model |
| Tank hulls | `tanks/` | A chassis, in `defs/visuals.json` | The chassis' hitbox in `defs/chassis.json` |
| Kit parts | `weapons/`, `accessories/` | A weapon or accessory, in `defs/visuals.json` | Nothing: they are only drawn |
| Pickups | `pickups/` | A pickup type, in `defs/visuals.json` | Nothing: a pickup is collected by touch |
| Projectiles | `projectiles/` | A projectile weapon's shots, in `defs/visuals.json` | Nothing: the weapon's `radius` |
| Drone, flag and marker | `objects/` | The Drone Turret, the capture-the-flag flag and the team marker over tanks, in `defs/visuals.json` | Nothing: the game's own sizes |

This guide makes a prop from start to finish, a sandbag wall, and then
covers what hulls, kit parts, pickups, projectiles, the drone, the
flag and the team marker need.

## What every model needs

- **The file.** glTF 2.0, as a single binary `.glb`. Models are named
  by their path under
  `data/models/`, without the extension: `props/sandbags` is
  `data/models/props/sandbags.glb`.
- **Units and axes.** Metres, with Y up. Blender's glTF exporter, with
  "+Y Up" ticked (the default), turns Blender's Z up into Y up for you.
- **Materials.** glTF's metallic-roughness materials. The game reads:
  - base colour, metallic and roughness;
  - normal, occlusion and emissive maps.

  Textures must be PNG, embedded in the `.glb` or beside it. Any other
  image is dropped with a warning in the log, and the material falls
  back to its plain colours. Materials without textures keep their
  colour factors, which is enough for simple props.
- **Meshes.** Positions, normals and UVs. Normal maps also need
  tangents: the game makes them from the UVs when a mesh has none.
- **No animation.** Animations, cameras and lights in the file are
  ignored. Tank treads and wheels move by other means (below).
- **Size.** A player downloads each prop a map uses, so keep props
  light. Each file may be up to 64 MB, and a map's files 256 MB in all.

## A prop: sandbags

Props stand on the map, so:
- the model's **origin is its bottom centre**: the entity's position
  puts that point on the ground;
- its **front faces +Z** in the game, which is −Y in Blender.

### Building it

This Blender script builds the sandbag wall and exports it. It is
three rows of squashed spheres sharing one material, plus one box
collider. Run it headless from the repository root:

```
blender -b --factory-startup --python sandbags.py -- data/models/props/sandbags.glb
```

```python
# A sandbag wall: three rows of bags, 6 m wide and 1.4 m high, with one box collider.
import sys
import bpy

out = sys.argv[sys.argv.index("--") + 1]
bpy.ops.wm.read_factory_settings(use_empty=True)

mat = bpy.data.materials.new("Sandbag")
mat.use_nodes = True
bsdf = next(n for n in mat.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
bsdf.inputs["Base Color"].default_value = (0.55, 0.47, 0.32, 1.0)
bsdf.inputs["Roughness"].default_value = 0.9

# Blender is Z up and the prop's front is -Y; the exporter turns that into the game's Y up, +Z front.
for row, (count, z) in enumerate([(6, 0.25), (5, 0.72), (4, 1.18)]):
    width = 1.0
    start = -(count - 1) * width / 2
    for i in range(count):
        bpy.ops.mesh.primitive_uv_sphere_add(segments=12, ring_count=6,
                                             location=(start + i * width, 0.0, z))
        bag = bpy.context.object
        bag.name = f"bag_{row}_{i}"
        bag.scale = (0.5, 0.45, 0.24)
        bag.data.materials.append(mat)

# The collider: an empty named col_box*, whose scale is the box's full size (a unit cube under its transform).
col = bpy.data.objects.new("col_box_wall", None)
col.empty_display_type = "CUBE"
col.empty_display_size = 0.5
col.location = (0.0, 0.0, 0.7)   # the box's centre: half its 1.4 m height
col.scale = (6.0, 0.9, 1.4)      # width, depth, height in Blender's axes
bpy.context.collection.objects.link(col)

bpy.ops.export_scene.gltf(filepath=out, export_format="GLB", export_yup=True,
                          export_apply=True, export_animations=False)
```

You can model the same thing by hand in Blender and export it from
File > Export > glTF 2.0. Choose the "glTF Binary (.glb)" format, and
tick Apply Modifiers.

`tools/blender/make_props.py` builds all of the shipped props this way.
It is a longer example, with ramps, cylinders and colliders at an angle.

### Collision

Tanks and shots meet a prop only where it has colliders. These are kept
apart from what is drawn, so a detailed model can collide as a few
simple boxes. There are two ways to give a model colliders.

**Nodes in the model**, as above. A node whose name starts with:

| Name | Shape |
|---|---|
| `col_box` | A box |
| `col_ramp` | A ramp, rising from its −Z end to its +Z end (in the game's axes) |
| `col_cyl` | A cylinder |

Each is the unit shape, −0.5 to 0.5 on each axis, under that node's
transform:
- In Blender, an empty with "Cube" display and display size 0.5 shows
  exactly the box it describes.
- The transform may move, scale and turn about the vertical axis only:
  colliders can't tilt.
- A cylinder's two horizontal scales must match: that is its diameter.
- A node starting `col_` with any other name is an error, so a typo
  can't silently lose a wall. Collider nodes are never drawn.
- A model may have up to 256 colliders.

**A setup file beside the model**, made in the editor: `editor
data/models/props/sandbags.glb`. In the model inspector:
- add boxes, ramps and cylinders from the Add panel;
- move and size them with the usual handles;
- turn on X-ray to see colliders inside the model.

Ctrl+S saves them as `sandbags.model.json` beside the `.glb`, which is
never changed. If that file lists colliders, even none, they replace the
model's `col_` nodes. This is the way to give collision to a model you
can't or don't want to re-export: the shipped bunker's colliders were
made this way. See [EDITOR.md](../EDITOR.md#models).

### Placing it

A map places it like any prop ([MAPS.md](MAPS.md)):

```json
{ "id": "7c0b3f7e-2a51-4f2b-9a7e-0d6c1e5b8a11", "name": "sandbags",
  "transform": { "position": [0, 0, 24], "yaw": 0 },
  "model": { "name": "props/sandbags" } }
```

`mapc --info quarry` then lists `props/sandbags` among the models the
map sends, and counts its collider. In the editor, the prop appears in
the Add panel. Ctrl+R reloads models changed on disk.

### Team colours

Tanks take their team's colour: the game repaints part of each hull and
kit part. Which parts depends on the material:
- **Textured with a metallic-roughness map:** everywhere it isn't
  metal.
- **Colour factors only:** materials whose name contains "armor" or
  "armour", such as the kit's `Armor_Olive`.

Props are never team-painted.

## Tank hulls

A chassis' look is a hull model, named in `defs/visuals.json`:

```json
"chassis": {
  "light":  { "hull": "tanks/tank_light_4x4", "scale": 0.85 },
  "medium": { "hull": "tanks/tank_medium_camo" },
  "heavy":  { "hull": "tanks/tank_heavy_b50" }
}
```

How the game uses a hull:

- **Facing.** Hulls and kit parts are modelled facing **−Z**, which the
  hull's `yaw` (default 180) turns to the tank's +Z. `scale` sizes the
  hull and everything mounted on it.
- **Nodes the game moves**, by name:
  - `turret` turns with the aim. However it was modelled, it is drawn
    pointing straight ahead.
  - `barrel` pitches with the aim. It is hidden when the main weapon
    mounts its own barrel.
  - Treads and wheels, named in the sidecar (below).

  A hull without these nodes still works: it just doesn't move.
- **Points**, in the sidecar `<hull>.model.json`. Edit them in the
  editor's model inspector, in kit space with the turret straight:
  - `turret`: the pivot the turret turns about;
  - `muzzle`: the barrel's tip at rest. From the two, the game knows
    where shots leave the gun.
  - `main` and `alt`: where the weapons mount. The main weapon pitches
    about `main`.
  - `turret_top`, `turret_back`, `turret_left`, `turret_right`, `front`,
    `rear` and `deck`: where accessories mount. A hull without one of
    these points just can't carry what mounts there.

  Without `turret` and `muzzle` points, `defs/chassis.json` must give
  `turretPivot` and `muzzleLength` instead. If neither does, the game
  stops at start-up and says which chassis.
- **Collision isn't the model's.** Tanks collide by the hitbox and
  radius in `defs/chassis.json`, whatever the hull looks like. Keep
  the two close.

### Treads and wheels

Treads slide and wheels turn as each side of the tank rolls. Both are
set in the sidecar, by node name:

```json
"treads": [
  { "node": "treads_L", "scroll": [-2.47, 0] },
  { "node": "treads_R", "scroll": [-2.47, 0] }
],
"wheels": [
  { "node": "wheel_L_0", "radius": 0.36 },
  { "node": "sprocket_L_front", "radius": 0.37, "axis": [1, 0, 0] }
]
```

- **A tread** is a mesh whose texture slides along it. `scroll` is how
  far its UVs move per metre the tank travels, in U and V. Measure one
  link of the tread texture against the model to find it. The texture
  must repeat every 1 in the direction it scrolls.
- **A wheel** turns about its `axis` (default +X) through its `pivot`
  (default the node's origin), one full turn every 2π × `radius`
  metres. Give each wheel its own node, with its origin at the wheel's
  centre, so it turns in place.
- Each side moves by itself: turning on the spot runs the two sides in
  opposite directions.
- These only change what is drawn. The simulation never sees them.

The shipped hulls were split this way from single meshes by the artist's
Blender export script. It joins each wheel's parts into one node with its
origin at the centre, and exports the tread strips as `treads_L` and
`treads_R`.

## Kit parts

A weapon or accessory is drawn as a kit part on its mount point:

```json
"weapons": {
  "cannon": { "part": "weapons/wpn_cannon_ribbed" },
  "heavygrenade": { "part": "weapons/turret_mortar", "scale": 0.6 }
},
"accessories": {
  "sensors": { "part": "accessories/acc_sensors_radar", "mounts": ["turret_back", "turret_top"] }
}
```

- A part faces **−Z** like the hulls. Its **origin goes on the mount
  point**, so model the part with its mounting face at the origin.
- Each mount has its own scale in `visuals.json` (the `alt` mount draws
  at 0.6), which multiplies the part's own `scale`.
- An accessory takes the first of its `mounts` still free on the hull.
  If none is free, it isn't drawn: it still works.
- Every weapon and accessory needs a visual, and every visual must name
  a real one. The game checks both at start-up. [WEAPONS.md](WEAPONS.md)
  adds a weapon.
- Turbo Boost and Jump Jets fire from their part's nozzles, listed as
  `exhausts`: each nozzle's mouth (`at`) and the way its flame points
  (`dir`, default `[0, 0, 1]`, out of the back), in the part's own
  space. The flames follow the part wherever it is mounted:

  ```json
  "jumpjets": { "part": "accessories/acc_turbo_jumpjets", "mounts": ["rear", "deck"],
                "exhausts": [ { "at": [0.34, 0.26, 0.54], "dir": [0, -1, 0.35] },
                              { "at": [-0.34, 0.26, 0.54], "dir": [0, -1, 0.35] } ] }
  ```

  The model inspector shows a node's position: put `at` where a
  nozzle's opening is. Without `exhausts`, the flames come from the
  back of the hull.
- An exhaust with `"mount"` sits on that hull mount point instead, `at`
  being its offset from the point in the hull's kit space. Jump Jets
  use this for a second pair under the nose:
  `{ "mount": "front", "at": [0.7, -0.05, 0.3], "dir": [0, -1, -0.2] }`.
  Each hull's own `front` point keeps them in place on every chassis.

## Pickups

Each pickup type, `armor` and `ammo`, is drawn as a model, spinning and
bobbing above the pickup:

```json
"pickups": {
  "armor": { "model": "pickups/pickup_armor" },
  "ammo":  { "model": "pickups/pickup_ammo" }
}
```

- A pickup model's **origin is at its bottom centre** and its front is
  **+Z**, like a prop. Keep it under a metre: as it bobs, its bottom
  rises and falls between the ground and 0.4 m above it, and it turns
  about its origin.
- It has no colliders. A tank collects a pickup by touching it.
- Make it read from every side and at a distance, because players see it
  spinning, often from far away. Emissive materials (Blender's Emission
  Color and Strength) glow in the game.
- `scale` sizes it, as for kit parts. A type with no entry is drawn as a
  plain coloured cube.
- `tools/blender/make_pickups.py` builds the two shipped pickups. Run it
  with `blender -b --factory-startup --python tools/blender/make_pickups.py`.
  The editor draws the same models, standing still, at each pickup.

## Projectiles, the drone, the flag and the marker

```json
"projectiles": {
  "rockets":      { "model": "projectiles/proj_rocket",
                    "trail": { "at": -0.44, "color": [1.0, 0.5, 0.15] } },
  "heavygrenade": { "model": "projectiles/proj_grenade", "scale": 1.5 }
},
"drone": { "model": "objects/drone_turret" },
"flag":  { "model": "objects/flag" },
"marker": { "model": "objects/team_marker" }
```

- **Projectiles** are keyed by weapon id, and only weapons of type
  `projectile` may have one. A projectile model's **origin is at its
  centre** and its **nose points +Z**: the game turns it to face the
  way the shot is flying, so lobbed shells tip over as they fall. Hits
  still use the weapon's `radius`, whatever the model's size. Shots move
  fast, so give them something glowing (a tracer, an exhaust) to read
  at speed. A weapon with no entry shoots cubes of its `color`.
- A projectile's **`trail`** streams fire and smoke from its nozzle, as
  rockets and missiles do. `at` is how far along the model's Z the nozzle
  is (negative: behind the centre), `color` the flame's colour, and
  `scale` (default 1) the size of the flame and smoke.
- **The drone** is the Drone Turret accessory. Its origin is at its
  bottom centre, front +Z, and it should be about 1.2 m across, like its
  hitbox. A node named **`turret`** turns to aim. Put its pivot 1 m up,
  where the shots start.
- **The flag** is a pole with its origin at its foot, about 4 m tall.
  A node named **`cloth`**, pivoting on the pole, sways. The game turns
  the whole flag slowly, and draws it smaller on a tank that carries it.
  The translucent pad under it is the capture zone, sized by the
  match rules, so it isn't part of the model.
- **The marker** floats over every tank in team modes so players can
  tell teams apart at a distance. Its origin is at its bottom, which sits
  0.75 m above the tank's hitbox, and the game spins it slowly. Keep it
  under a metre.
- The drone, flag and marker take their **team's colour** (see
  [Team colours](#team-colours)), the drone only in team modes. Keep the
  parts that shouldn't change metal. The flag's cloth and the marker are
  light grey, so the colour comes through bright.
- Without an entry, the drone and flag are drawn as boxes and the marker
  as a diamond.
- `tools/blender/make_gameplay_models.py` builds the shipped ones. Run
  it with `blender -b --factory-startup --python tools/blender/make_gameplay_models.py`.

## How models reach players

A room offers its players the compiled map, the props it places and the
whole kit (every model `defs/visuals.json` names). Each
player downloads what they don't already have and keeps it in a cache,
by its hash. So:

- **A new or changed prop** needs only the server to have it.
- **A changed hull or part**, under the same name, needs only the
  server too. Players draw the server's version while they are there.
- **Anything in `data/defs` is different.** That includes which model a
  chassis or weapon uses (`visuals.json`), and the hull sidecars'
  points, treads and wheels. Client and server must have the same, and
  a client whose defs differ is refused with "game rules (data/defs)
  differ from the server's". Changing these means a new release of the
  game.

## Checking

- `mapc --check <map>` loads every prop the map uses, with its colliders
  and sidecar, and reports bad colliders by node name.
- The editor's model inspector shows the node tree, size, bounds,
  triangle count and materials. Its Problems panel checks the setup the
  way the game loads it.
- Start the game: it loads every hull and part named in
  `defs/visuals.json`, and stops with "tank model '<name>' failed to
  load" if one is missing or broken. A prop that fails to load is drawn
  as nothing, with a warning in the log naming it.
- In the tests, `test_props.cpp` checks the shipped props' collision,
  and `test_render.cpp` the shipped hulls' nodes and materials.
