# Making a map

A map is one JSON file in `data/maps/`. Its file name is its name, so
`data/maps/quarry.json` is the map `quarry`. A server compiles the map
when it opens a room on it. It sends the compiled map, with every model
the map uses, to each player who joins. Players don't need the map
installed: only the server does.

This guide builds a small capture-the-flag map, Quarry, by hand. In it:
- walls and a raised plateau with ramps;
- crate props as cover;
- spawns and flags for two teams;
- an armour pickup;
- a lift that rises when a tank drives onto it.

The same map can be built in the editor without writing any JSON.
[EDITOR.md](../EDITOR.md) covers the editor, and its walkthrough builds
the shipped Crossroads map. Either way you end up with the same file.
The editor writes it back in your key order and keeps fields it doesn't
know, so you can switch between the two freely.

## Space and sizes

- Units are metres. Y is up. The map's playable area, `size: [width,
  depth]`, is centred on the origin.
- An entity's `position` is its **bottom centre**: a 3 m box at
  `[0, 0, 0]` stands on the ground. Nothing needs a floor: the ground at
  y = 0 is always there.
- `yaw` is in degrees about the vertical. At 0 an entity faces +Z, and
  90 turns its front to +X.
- Tanks, for scale (width × height × length):

  | Chassis | Hitbox |
  |---|---|
  | Light | 2.4 × 1.3 × 3.4 m |
  | Medium | 3.0 × 1.6 × 4.2 m |
  | Heavy | 3.6 × 1.9 × 5.0 m |

  Leave gaps of at least 6 m where a heavy should pass, and more where
  tanks fight.
- A tank climbs steps up to 0.35 m and slopes up to 35°. A steeper ramp
  is a wall. A ramp 3 m high needs to be at least 4.3 m long; 10 m drives
  comfortably.

## The file

```json
{
  "format": 2,
  "header": { "name": "Quarry", "author": "You", "license": "CC0-1.0", "url": "" },
  "size": [80, 80],
  "entities": [ ... ]
}
```

The header's name is what players see in the room list. The author,
licence and web page show in the server log and in `mapc --info`.
Choose a licence if others may share or change the map.

Each entity has:
- an `id`: a GUID, unique in the map. Scripts and triggers refer to
  entities by it. The editor makes them; by hand, use any GUID
  generator, for example `python -c "import uuid; print(uuid.uuid4())"`.
- a `name`, optional, for you and for scripts' messages;
- a `transform`;
- any of the components below.

## Building Quarry

### Walls

Four boxes enclose the 80 × 80 m area. A `shape` makes an entity solid:

```json
{ "id": "b1d0ca94-ff45-4234-9650-1faeb38293f6", "name": "north wall",
  "transform": { "position": [0, 0, 40], "yaw": 0 },
  "shape": { "type": "box", "size": [80, 5, 2], "material": "wall" } },
{ "id": "d24b942e-e8ab-419f-96ba-0e1d489a3b9a", "name": "south wall",
  "transform": { "position": [0, 0, -40], "yaw": 0 },
  "shape": { "type": "box", "size": [80, 5, 2], "material": "wall" } },
{ "id": "4a154189-b08d-49dd-9580-b2f472ce2663", "name": "east wall",
  "transform": { "position": [40, 0, 0], "yaw": 0 },
  "shape": { "type": "box", "size": [2, 5, 80], "material": "wall" } },
{ "id": "06b0318b-086d-47f8-bc37-5979c6597f13", "name": "west wall",
  "transform": { "position": [-40, 0, 0], "yaw": 0 },
  "shape": { "type": "box", "size": [2, 5, 80], "material": "wall" } },
```

Shapes are:
- `box`, with `size` [width, height, depth];
- `ramp`, with the same `size`;
- `cylinder`, with `radius` and `height` in place of `size`.

The `material` sets how a shape looks, and nothing else. The shipped
materials are:

| Material | Looks |
|---|---|
| `wall` | Stone blocks |
| `box` (the default) | Brick, for cover |
| `crate` | An explosive crate, one picture across each face: best on crate-sized boxes |
| `metal` | Blue-grey, for doors and moving parts |
| `hazard` | Yellow, for lift pads |

The ground is grass.

`data/defs/materials.json` defines them: each material's colour, grid,
or textures from `data/textures/`. It also sets the ground's look and
the shooting targets'. A name that isn't listed looks like `box`. The
editor's Materials panel edits the file (see
[EDITOR.md](../EDITOR.md#materials)). You can add materials, but
`data/defs` is part of the game rules, so players need the same file:
see [WEAPONS.md](WEAPONS.md#releasing-it).

### A plateau and two ramps

```json
{ "id": "fb6ffec1-f6f6-4726-81bb-0210c28b5a42", "name": "plateau",
  "transform": { "position": [0, 0, 0], "yaw": 0 },
  "shape": { "type": "box", "size": [12, 3, 12], "material": "wall" } },
{ "id": "a7d6f070-89d2-4df0-ae75-bbc570e7774e", "name": "ramp north",
  "transform": { "position": [0, 0, 11], "yaw": 180 },
  "shape": { "type": "ramp", "size": [6, 3, 10], "material": "wall" } },
{ "id": "13087bbe-230f-4fec-8977-d725a985d583", "name": "ramp south",
  "transform": { "position": [0, 0, -11], "yaw": 0 },
  "shape": { "type": "ramp", "size": [6, 3, 10], "material": "wall" } },
```

A ramp rises from 0 to its height along the way it faces, so a tank
drives up it facing its yaw. The south ramp faces +Z (yaw 0), towards
the plateau. The north ramp is turned to face −Z (yaw 180). Each is
10 m long, centred 11 m out, so it runs from 6 m to 16 m: its high end
meets the plateau's edge.

### Cover from props

A `model` places a model from `data/models/`, named without `.glb`:

```json
{ "id": "6f25fe1f-cc21-48e2-a8e0-972d22ed5200", "name": "crates east",
  "transform": { "position": [18, 0, 4], "yaw": 20 },
  "model": { "name": "props/crate_stack" } },
{ "id": "f86b864f-89f4-47d5-94a3-d0d797f345b8", "name": "crates west",
  "transform": { "position": [-18, 0, -4], "yaw": 200 },
  "model": { "name": "props/crate_stack" } },
```

The shipped props are `barrier`, `bunker`, `crate`, `crate_stack`,
`pillar`, `ramp` and `tower`, all under `props/`. A model collides with
the shapes its author gave it ([MODELS.md](MODELS.md)). Other options:
- `"collision": false` makes it decoration that tanks drive through;
- `"tint": [r, g, b]` multiplies its colours.

### Spawns, flags and a pickup

```json
{ "id": "23c517d3-5561-4bbe-885b-66f292c7f24c", "name": "red spawn",
  "transform": { "position": [0, 0, 32], "yaw": 180 },
  "spawn": { "team": 0, "radius": 8 } },
{ "id": "3e8f961c-6b01-410c-91d3-3d4a58f9987f", "name": "blue spawn",
  "transform": { "position": [0, 0, -32], "yaw": 0 },
  "spawn": { "team": 1, "radius": 8 } },
{ "id": "b85d4d6a-88e1-424a-afe1-3c662f733aa9", "name": "red flag",
  "transform": { "position": [-30, 0, 30], "yaw": 0 },
  "flag": { "team": 0 } },
{ "id": "2f9a133e-36a0-42c6-9a04-8aee094d4e94", "name": "blue flag",
  "transform": { "position": [30, 0, -30], "yaw": 0 },
  "flag": { "team": 1 } },
{ "id": "2982040e-1968-4c7a-b960-3135a7953904", "name": "armour",
  "transform": { "position": [0, 3, 0], "yaw": 0 },
  "pickup": { "type": "armor", "respawn": 30 } },
```

- **Spawns.** Teams are numbered 0 to 3: red, blue, green, yellow.
  - In team modes, a tank spawns at its own team's spawns in turn.
  - In free for all, every spawn is used: a tank takes the one furthest
    from the nearest live tank. A free-for-all map needs several spawns,
    spread out, whatever their teams.
  - A spawn faces its yaw. Its `radius` is the zone where a player may
    change loadout, and where tanks are moved to if someone is standing
    on the spawn point.
- **Flags.** A flag is one team's base: the flag stands there, and that
  team captures there. Capture the flag needs one flag per team that
  plays, and only one each.
- **Pickups.** A pickup is `armor` or `ammo`. It comes back `respawn`
  seconds after it is taken. This one sits on the plateau's top, 3 m up.

Practice maps can also have `target`s: destructible boxes that need a
`shape` of type box. Proving Ground has six.

### A lift: a mover and a trigger

A `mover` moves its entity's shape (and model) along a path. A `trigger`
is a zone that starts movers while a tank is inside it:

```json
{ "id": "ea6a2374-a6a8-43f7-8aea-06932f30e3d8", "name": "lift",
  "transform": { "position": [-25, 0, 20], "yaw": 0 },
  "shape": { "type": "box", "size": [5, 0.5, 5], "material": "hazard" },
  "mover": { "mode": "triggered", "hold": 3,
             "path": [ { "time": 0 }, { "time": 2, "position": [0, 6, 0] } ] } },
{ "id": "4dbff6c8-cfab-4689-904f-c0ff7c10fcbe", "name": "lift pad",
  "transform": { "position": [-25, 0.5, 20], "yaw": 0 },
  "trigger": { "size": [5, 2, 5], "team": -1,
               "movers": [ "ea6a2374-a6a8-43f7-8aea-06932f30e3d8" ] } }
```

- **The path.** Keyframes are offsets from where the entity rests: a
  position, and a yaw for turning parts. The first is at time 0 with no
  offset, and times increase. Here the lift rises 6 m over 2 s.
- **Modes:**
  - `loop`: runs start to end, then again;
  - `pingpong`: runs start to end and back;
  - `triggered`: rests until a trigger starts it, runs to the end, waits
    `hold` seconds there, and comes back.
- **The trigger** is a box placed like a shape, by its bottom centre.
  Its `team` (−1 for any) says whose tanks set it off. Its `movers` list
  names the entities it starts, by id. A trigger with no movers is still
  useful: scripts hear tanks enter and leave it.

## Checking it

```
mapc --check quarry
```

This compiles the map without writing anything. For Quarry it prints
`ok: quarry (16 entities, 1292 bytes)`. Otherwise it stops at the first
problem and names the entity it is on:

```
mapc: quarry.json: map: entity 'red spawn': spawn team must be 0-3 and radius non-negative
```

`mapc --info quarry` counts what the map holds and lists the models it
will send.

Then play it with bots:

```
server --no-auth --map quarry --mode ctf --bots 4 --watch-maps
client --connect 127.0.0.1 --no-auth
```

`--watch-maps` reloads the room each time you save the map, so you can
edit and look again without restarting. A room refuses to open in
capture the flag on a map with no flag for one of its teams: it says,
for example, "map 'Quarry' has no flag base for team 1 (Blue)". The editor does all of this
with F5. Watch the bots for a while: if they get stuck in a corner or never reach
a flag, players will find the same trouble.

## Prefabs

A prefab is a group of entities saved in `data/prefabs/`, placed as one
and changed in one place. Twin Bases and Gatehouse build each team's
base from one:

```json
{ "id": "...", "name": "blue base",
  "transform": { "position": [70, 0, 0], "yaw": 180 },
  "prefab": { "name": "twin_bases/base",
              "overrides": {
                "d7cb15e5-47ef-4675-a2b7-a09a26f53725": { "flag": { "team": 1 } },
                "fa666bc5-7d1c-47d0-bf83-b715344b4dc5": { "spawn": { "team": 1 } },
                "1a7edd59-bbe6-47e1-a432-3cb31fc2bcd7": { "spawn": { "team": 1 } } } } }
```

- A prefab file is `{ "format": 2, "name": "...", "entities": [ ... ] }`,
  with positions relative to where it is placed.
- `overrides` changes single entities inside one instance, as a JSON
  merge patch keyed by the child's id. The base is built for red; this
  instance makes its flag and both its spawns blue's.
- Prefabs may contain prefabs, up to 8 deep.
- Loading expands them, so the game only ever sees plain entities. In
  the editor, Make prefab and Edit prefab do this for you.

## A map script

A map can have rules of its own: `data/scripts/maps/<map>.json` runs in
every room on the map. Gatehouse's script makes its plateau a hill that
scores for whoever holds it. [SCRIPTS.md](SCRIPTS.md) builds a script
from the start.

## Putting it on a server

- Copy the map into `data/maps/` on the server, with any new models and
  prefabs it uses.
- Name it in a room in the server's config file:

  ```json
  { "rooms": [ { "name": "Quarry CTF", "map": "quarry", "mode": "ctf", "bots": 4 } ] }
  ```

  Or, by default, players may open their own rooms on any map in
  `data/maps/`.
- Players download the compiled map and its models when they join. Each
  file may be up to 64 MB, and 256 MB in all.

To ship the map with the game itself, add it to the repository.
`tools/package.py` puts everything in `data/` into the release packages.
