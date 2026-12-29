# Adding a weapon

Weapons are data: one entry in `data/defs/weapons.json` says how a
weapon behaves, and one in `data/defs/visuals.json` how it looks. No code
changes. Several things follow from those two entries by themselves:
- the loadout menu offers the weapon on the chassis it fits;
- bots use it;
- the HUD shows its ammunition;
- its shots, sound and impacts follow from how it behaves.

This guide adds a Rail Gun: a slow, hard-hitting hitscan gun for medium
and heavy tanks, with limited rounds.

## How weapons work

- **Slots.** A tank carries a main weapon (left mouse) and may carry an
  alternate (right mouse). Each weapon says which chassis may mount it,
  and in which slot.
- **Charge.** Firing draws energy from the tank's capacitor, which
  recharges over time. Each chassis has its own size and rate in
  `defs/chassis.json`:

  | Chassis | Capacitor | Recharge |
  |---|---|---|
  | Light | 50 J | 10 J/s |
  | Medium | 100 J | 15 J/s |
  | Heavy | 200 J | 20 J/s |

  A weapon whose shot costs 45 J fires twice from a full medium
  capacitor, then about once every 3 seconds.
- **Ammunition.** A weapon with `specialAmmo` also carries that many
  rounds. Ammo pickups refill part of them, and the Ammo Rack accessory
  carries more. A weapon without it never runs out.
- **Damage** comes from a direct hit, from splash, or both. Scripts can
  change what any hit does with `hook.damage` ([SCRIPTS.md](SCRIPTS.md)).

## The Rail Gun

### Its behaviour

Add the weapon to `data/defs/weapons.json`, under `"weapons"`. Its key,
`railgun`, is its id: loadouts and the other files name it by that.

```json
"railgun": {
  "name": "Rail Gun", "type": "hitscan",
  "slots": { "medium": "main", "heavy": "main" },
  "chargeCost": 45, "specialAmmo": 12, "cooldown": 2.0,
  "damage": 70, "range": 320,
  "color": [0.55, 0.7, 1.0]
},
```

- `name` is what players see.
- `hitscan` hits at once, along the aim, out to `range` metres. Its
  beam takes the weapon's `color`, and its look follows what it does:
  a laser if it does damage, marching dashes if it only marks
  (`designate`), a wide wavy stream if it only repairs (`heal`).
- It mounts as the main weapon on medium and heavy tanks, not on the
  light.
- Each shot costs 45 J and one of its 12 rounds, and it fires at most
  once every 2 seconds.
- A hit does 70 damage: most of a medium's 100 hit points.
- `color` tints its beam and its light.

### Its look

Every weapon needs an entry in `data/defs/visuals.json`, under
`"weapons"`: the kit part drawn on the tank.

```json
"railgun":      { "part": "weapons/wpn_lance", "scale": 1.2 },
```

This reuses the Blaster's lance, 20% larger. A model of its own goes in
`data/models/weapons/`, made as [MODELS.md](MODELS.md#kit-parts)
describes: facing −Z, its origin at the mounting face. A main weapon
draws on the hull's `main` point and replaces the hull's own barrel. An
alternate draws on `alt`, at 60% size.

Without a visual, the game refuses to start, so a forgotten entry is
found at once:

```
defs: weapon 'railgun' has no visual (defs/visuals.json)
```

A `projectile` weapon can also name a model for its shots, under
`"projectiles"`, such as `"railgun": { "model": "projectiles/proj_bolt" }`.
The shot is drawn nose first along its flight. Without one, it shoots
cubes of its `color`. [MODELS.md](MODELS.md#projectiles-the-drone-the-flag-and-the-marker)
says how to make one.

### A preset (optional)

`data/defs/loadouts.json` holds the starting loadout for each chassis
and the role presets offered in the loadout menu. A preset with the new
weapon:

```json
"railer":  { "name": "Railer",  "chassis": "medium", "main": "railgun", "alt": "designator", "passives": ["generator"], "active": "" },
```

Every preset is checked against the weapons' slots when the game
starts. A preset that puts a weapon somewhere it can't mount stops the
game, with the reason: for example, "Rail Gun can't be the main weapon
on a light chassis".

## Trying it

Bots can be given a preset, which makes a quick test of a weapon:

```
server --no-auth --map proving_ground --bots 4 --bot-loadout railer
client --connect 127.0.0.1 --no-auth
```

In the client, press Tab for the loadout screen: the Rail Gun is offered
as the main weapon on medium and heavy tanks. A change applies at once
inside your spawn zone, otherwise when you next spawn. Things to watch:

- **Pacing.** Is it fun to be on both ends of it? Tune `cooldown`,
  `chargeCost`, `damage` and `specialAmmo` together.
- **Bots.** Bots fire a main weapon at whatever they target. They aim
  lobbed ones (`gravity` above 0) along the ballistic arc.

  As an alternate, bots fire a weapon by its type:
  - attack weapons, sometimes, while on target;
  - shields when an enemy is close and they are hurt;
  - healing fields when they are hurt.
- **Effects.** The sound is chosen from how the weapon behaves:
  - lasers for hitscan, pitched lower the harder it hits;
  - missiles for homing or locking shots;
  - mortars for lobbed shots;
  - shotguns for several pellets;
  - cannons otherwise.

  Beams take `color`, as do shots with no model. Explosions come from
  splash.

## Every field

`weapons.json` itself describes them at its top. In full:

| Field | For | Meaning |
|---|---|---|
| `name` | all | What players see (default: the id) |
| `type` | all | `projectile` (default), `hitscan`, `shield` or `area` |
| `slots` | all | Required. Chassis id → `"main"` or `"alt"` |
| `chargeCost` | all | Required. Joules per shot; per second for shields |
| `cooldown` | all | Required. Seconds between shots |
| `specialAmmo` | all | Rounds carried; 0 (default) for unlimited |
| `damage` | all | Damage of a direct hit |
| `color` | all | Beams, light, and shots with no model, [r, g, b] |
| `casing` | all | A spent shell casing flies out as it fires (looks only): `{ "size": metres long (default 0.22), "color": [r, g, b] (default brass), "metal": shiny, or false for plastic like a shotgun shell (default true) }` |
| `speed` | projectile | Metres per second (default 80) |
| `lifetime` | projectile | Seconds before it vanishes (default 1.5) |
| `radius` | projectile | Size of the shot, metres (default 0.15) |
| `gravity` | projectile | Multiple of world gravity: above 0 lobs it, and the HUD adds a drop crosshair where it will land |
| `pellets` | projectile | Shots per trigger pull (default 1) |
| `spread` | projectile | Cone half-angle, degrees |
| `splashRadius`, `splashDamage` | projectile | An explosion on impact, weaker towards its edge; walls block it |
| `explodeOnExpire` | projectile | Bursts at the end of its `lifetime` (grenades, mortar shells) |
| `homing` | projectile | Turn rate, degrees per second |
| `lock` | projectile | `designated` (marked targets only) or `any` (marked targets first, else the enemy nearest the crosshair) |
| `lockRange`, `lockCone` | projectile | How far, and how far off the aim (half-angle, degrees), a lock reaches |
| `range` | hitscan | Metres (default 200) |
| `designate` | hitscan | Seconds a hit tank stays marked, for locking weapons |
| `heal` | hitscan, area | Hit points restored, instead of damage |
| `arc` | shield | Degrees of the front it covers (default 120) |
| `areaRadius` | area | Metres around the tank |

The shipped weapons are worked examples of each kind:
- `mortar`: lobbed, with splash;
- `missiles`: locking onto marked targets;
- `shotgun`: pellets;
- `dirshield`: a shield;
- `repairfield`: an area.

## Changing values in one room

A room in the server's config file can have its own weapon values, over
those of `data/defs/weapons.json`:

```json
{ "name": "Low gravity", "map": "proving_ground", "mode": "ffa",
  "weapons": {
    "mortar": { "gravity": 0.4, "splashRadius": 9 },
    "cannon": { "damage": 60, "speed": 140 }
  } }
```

- **What can change:** any number in the table above, and
  `explodeOnExpire`. Not `type`, `slots`, `lock`, `name`, `color` or
  `casing`.
- **Where:** in that room only, for players, bots and drones. The lobby
  takes `weapons` too. Rooms that players open use the usual values.
- **Players need nothing.** The server sends the values as they join, so
  their aiming, prediction and loadout screen match.
- **Mistakes stop the server starting**, with the reason: an unknown
  weapon or field, one that weapon type doesn't use, or a value out of
  range (the ranges are in `src/sim/WeaponOverrides.cpp`).

## Releasing it

- **A weapon is a game release.** `data/defs` is not downloaded: client
  and server must have the same, and a player whose defs differ can't
  join ("game rules (data/defs) differ from the server's"). Players get
  the Rail Gun by updating the game. [RELEASE.md](../RELEASE.md) is the
  release checklist.
- **Network ids.** Weapons are numbered on the wire in the order of
  their ids, so adding one renumbers the rest. That is safe for the same
  reason: both sides always have the same list.
- **Tests.** `tests/test_combat.cpp` counts the shipped weapons ("Arsenal
  and accessories match the design doc"). Update the count, and add a
  test of what makes the new weapon different: its damage, its slots, or
  how it flies.
