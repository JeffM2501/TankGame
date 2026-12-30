# The editor

`editor` edits the game's content: maps, the collision and attachment
points of models, and room scripts as node graphs. It can play-test a map
on a local server and debug that room's scripts while it runs. It runs on
Windows and Linux, from the same build as the game (`bin/<platform>-<config>/editor`).

```
editor                         # a new map
editor data/maps/twin_bases.json
editor data/prefabs/twin_bases/base.json
editor data/models/props/bunker.glb
editor data/scripts/maps/gatehouse.json
```

The editor works on files in `data/`. Everything it saves is the same JSON
the game loads, written back in its original key order with any fields it
doesn't know kept, so files edited by hand and in the editor mix freely.

The walkthrough at the end builds the shipped Crossroads map, its bunker
prop and its Juggernaut script, start to finish. The guides in
[guides/](guides/MAPS.md) make a map, a script, a model and a weapon
from start to finish.

## The window

Entities and Add are on the left, the inspector and Materials on the
right, and Problems and Log under the viewport. Panels dock anywhere; View > Reset layout puts
them back. The title bar shows the open file, marked `*` while it has
unsaved changes. New, Open and quitting ask before they drop them.

Every change is one undo step: Ctrl+Z undoes, Ctrl+Y (or Ctrl+Shift+Z)
redoes. A drag with a handle is one step, and so is typing a value.

Number fields: drag sideways to change the value, or click once to type it.
Ctrl+click also types.

## Maps

### The camera

| Input | Does |
|---|---|
| Right drag | Orbit; while held, WASD QE fly (Shift is faster) |
| Alt + left drag | Orbit |
| Middle drag | Pan |
| Wheel | Zoom |
| F | Frame the selection |
| H, or Whole map | Show the whole map |

### Placing

The Add panel lists entity kinds (box, ramp, cylinder, spawn, pickups, flag,
target, trigger, empty), prefabs from `data/prefabs/` and models from
`data/models/`. Its filter narrows the list. To place one:

- drag it into the viewport (a preview shows where it lands, on the grid);
- or click it, then click in the viewport. Shift+click keeps placing; Esc
  stops.

### Selecting and changing

Click picks an entity, using the same collision shapes the game uses. Ctrl
or Shift adds to the selection. Ctrl+A selects everything, and Esc selects
nothing. A click on any piece of a prefab instance selects the whole
instance. The Entities list selects too, and its filter finds an entity by
name or kind.

| Key | Tool or action |
|---|---|
| Q | Select |
| W | Move |
| E | Turn about the vertical |
| R | Resize (shapes and triggers) |
| G | Snapping on or off (Ctrl while dragging flips it) |
| Ctrl+D | Duplicate (the copy is offset by 1 m) |
| Delete | Delete |

Grid and angle steps are in the viewport toolbar. So is Fog: the game's
distance fog is off in the editor, so the far side of the map stays clear.
Effects (bloom, ambient occlusion and edge smoothing) are off too, so the map
is sharp when zoomed out. Tick both to see the map as players will.

The inspector edits the selection: its name, its position (the bottom
centre) and its yaw (90° turns the front from +Z to +X), then each of its
components. The fields come from the same schema the map loader checks,
with the loader's limits. "Add a component..." adds one; the × on a
component's header removes it. Team fields name the team: Red, Blue, Green
or Yellow, and for triggers, Any team.

With nothing selected, the inspector shows the map:
- its header (name, author, licence, web page) and size;
- its script (Create or Edit `data/scripts/maps/<map>.json`);
- each team's spawn and flag counts.

### Problems

The Problems panel runs mapc's own checks as you edit: whether the map
parses, its manifest (models and their setups found) and whether it
compiles. It also warns about:
- entities outside the map's area;
- a map with no spawns;
- two flags for one team;
- flags without spawns for their team.

Clicking a problem selects its entity. "No problems: mapc would accept
this" means `mapc --check` would pass.

### Prefabs

Make prefab writes the selection to `data/prefabs/<name>.json` and leaves
one instance of it in its place. Edit prefab, on an instance, opens the
prefab in place of the map. Save it, then File > Back to the map: every
instance shows the change. Ctrl+R
reloads prefabs, models and textures changed outside the editor.

### Materials

A shape's Material, in the inspector, is picked from the materials in
`data/defs/materials.json`. The Materials panel, beside the inspector
(View > Materials), edits that file. The viewport shows each change as
you make it.

- **The list** shows each material, with its colour, and on the right how
  many shapes in this map use it. Add, Duplicate, Rename and Delete work
  on the selected one. `ground` (the ground) and `target` (shooting
  targets) can't be renamed or deleted, and nor can the fallback.
  **Fallback** picks what a shape whose material isn't listed looks like.
- **Rename** can also rename the material on this map's shapes, as one
  undoable edit. Other maps that use the old name aren't changed: they
  look like the fallback until you change them too.
- **Colour, Metallic and Roughness** multiply the textures, or are the
  whole look without them. **Grid** draws lines every so many metres on a
  material with no textures.
- **Textures** come from `data/textures/`. **Texture set** fills all four
  from files named `<set>_albedo`, `_normal`, `_roughness` and `_metallic`.
  Each slot can also be picked on its own. **Tile** repeats them in world
  space every **Tile (m)** metres, which suits walls and floors of any
  size. **Face** stretches them once across each face, which suits crates.
  Reload textures (or Ctrl+R) picks up PNGs added or changed since.

Material edits aren't map edits: Ctrl+Z doesn't undo them. **Save** writes
the file, and **Revert** goes back to it. Quitting asks before it drops
unsaved changes. `data/defs` is part of the game rules, so players need
the same file, and the play-test uses the saved file.

### Saving

Ctrl+S saves; Ctrl+Shift+S saves as. A new map is offered a file name
made from its name, in `data/maps/`. The game finds maps by file name, so
`crossroads.json` is the map `crossroads`.

## Play-testing

F5 (or Play) checks the map, saves it and starts a local server on it
(`server --no-auth --watch-maps`, no console window). Once the server is
listening, the game client opens, joined to it. The Play-test panel sets:
- the mode (free for all, team deathmatch, capture the flag);
- the number of teams;
- the bots and how good they are;
- your name;
- the port.

While it runs:
- every save reloads the room in half a second, and players keep their
  loadouts;
- saving one of the room's scripts reloads it too;
- F5 reloads now, or reopens a client you closed;
- Shift+F5 stops the server and the client.

The server's and client's output go to the Log panel. Its checkboxes show
or hide editor, server and client lines. A server that stops before it
listens says why in the status line.

A map that doesn't save cleanly doesn't reload the room; the room plays on
as it was.

## Models

File > Open model (or "Inspect model" on a model in the Add panel or the
Entities list, or `editor some.glb`) opens the model inspector. The map
waits until you go back to it. The model inspector edits the model's
*setup*:
- **colliders**: boxes, ramps and cylinders, each with its bottom-centre
  position, yaw and size;
- **points**: named attachment points. `turret` and `muzzle` place a
  chassis' turret and gun.

The setup is saved beside the model as `<model>.model.json`. The .glb is
never changed.

A setup with a colliders list, even an empty one, replaces the .glb's own
`col_` nodes everywhere the game collides with the model. "Edit them in
the setup" copies the .glb's colliders in to start from; "Use the .glb's
colliders again" drops the list. Servers send setups with the models in
content downloads.

What the inspector shows:
- the node tree;
- size, bounds, triangle count and materials;
- which chassis use the model.

Colliders and points are added from the Add panel. They move, turn and
resize with the same handles and keys as map entities, and Ctrl+A selects
them all. X-ray draws the model see-through, so colliders inside it show.
Problems checks the setup as the game would load it.

## Scripts

File > Open script, New script, "Edit the map's script" or the map
inspector's Script row opens a script as a node graph. So does `editor
some_script.json`. [SCRIPTING.md](SCRIPTING.md) explains what scripts do
and how they run; this section is about the canvas.

| Input | Does |
|---|---|
| Wheel | Zoom about the mouse |
| Right or middle drag | Pan |
| Right click | The node list, searchable |
| Drag from a pin to a pin | Link them |
| Alt+click a pin | Break its links |
| Drag a node, or a comment | Move it (a comment moves the nodes inside) |
| F, or Frame | Frame the selection |
| Whole graph | Show every node |
| Every event list, or double-click an event in the outliner | Show one event or hook alone |
| Ctrl+A / Ctrl+D / Delete | Select all, duplicate, delete |

**Adding nodes.** Drag a node from the Add panel or the right-click list.
Each variable has Get and Set entries at the top. In the right-click list,
type to search; Enter adds the best match: the whole title first ("or" is
Or, not For each), then titles that start with what you typed.

**Linking.** A link is checked as you draw it, with the server's own
checks: the pin under the mouse turns green or red, and the reason shows
over the canvas. A link is refused only if it is wrong, never because it
leaves something unfinished. Linking a tank into one side of Equal is fine
though the other side then needs a tank too: that is the next link to
draw. Drop a link on empty canvas to open the node list, filtered to nodes
that can take it; the node you pick arrives linked.

A link into a data input, or out of an exec output, replaces the one
already there.

**One event at a time.** In a big script, choose an event or hook from
the toolbar's Every event list to show only its chain. Its chain is the
nodes its exec links reach, the nodes that feed them values, and values
it works out that nothing uses yet. The nodes of the other events' chains
are hidden, and so are comments that frame only hidden nodes. A pure node
that two chains share, like a Get, shows in both. Nodes that belong to no
event stay visible, including any you add while one event is shown, so
you can wire them in. Hidden nodes can't be selected, so Delete and
Ctrl+A touch only what you can see. Show all, or choosing Every event,
brings everything back. In the outliner, double-click an event to show it
alone, or right-click it for the same choices. Hidden nodes are greyed in
the Nodes list, and clicking one shows every event again.

**Values.** Inputs without links take values, typed in the inspector or on
the pin. Teams, map entities and options are picked from lists.

**The script.** With no node selected, the inspector edits the script's
name, description and variables. Room variables hold one value for the
room; tank variables hold one per tank. Renaming a variable renames it in
its nodes. With a node selected, it edits the node's id, its variable and
its inputs, and lists its problems.

### Functions

A function is a graph of its own that the script uses as one node (see
[SCRIPTING.md](SCRIPTING.md#functions)). The toolbar's graph list shows which
graph is open: the script's own, or a function's.

| To | Do |
|---|---|
| Open a function | Double-click a call, choose it in the toolbar's list, or click it in the outliner |
| Go back | "< Script" |
| Make one of existing nodes | Select them, then "Make function": a call takes their place |
| Make an empty one | "New function", with nothing selected |
| Call it | Drag it from Functions in the Add panel or the right-click list |

With no node selected, the inspector edits the open function: its name,
description, inputs, outputs and locals. Renaming or removing one of these
updates every call and node that uses it. An input with a default can be left
unset by a call. "Only works out values" makes it a pure function, with no
exec pins. A function can't be deleted while something calls it.

"Make function" turns the values the nodes take from outside into inputs, and
the values used outside into outputs. If the nodes can't become a function, it
says why and changes nothing; if something will work differently, a note says
what.

Undo and redo show the graph they change. Clicking a problem opens the
function it is in.

**Shared functions** live in files of their own, in `data/scripts/functions/`,
for any script to import (see [SCRIPTING.md](SCRIPTING.md#shared-functions)).

| To | Do |
|---|---|
| Use one | "Import..." under Shared functions in the script's inspector (no node selected), then call it like any other |
| Stop using one | "Remove" there, once nothing calls it |
| Open one | Double-click a call to it, or "Open" there; "< modes/tdm" (the script you came from) goes back |
| Share a function you have | Open it, then "Move to a shared file" in its inspector, and save the script |
| Start an empty file | File > New shared functions |

"Move to a shared file" writes the new file at once. Undo brings the function
back into the script but leaves the file. The script's functions that it
calls move with it. A function that uses the script's variables, or calls an
imported function, can't be moved.

Renaming a shared function, or changing its inputs or outputs, doesn't update
the scripts that import it. The file's inspector lists them under "Imported
by"; open and check each one.

### Checking

Problems and the toolbar show the checker's verdict as you edit: "Loads",
or the errors. Saving keeps node positions and comments in fields the game
ignores.

## Debugging scripts

The Debug panel connects to a local no-auth server's debug port and
attaches to one room. With "Debug the play-test" ticked it follows the
play-test by itself, on the play-test's port + 1. Other servers need
`--no-auth --debug-port N`; servers with accounts refuse debuggers.

While attached:
- nodes glow as they run and show how often they ran;
- output pins show their latest values.

| Key | Does |
|---|---|
| F9 | Breakpoint on the selected node (or the inspector's Breakpoint box) |
| F8 | Continue, or pause |
| F10 | Step over (to the next action in the same run) |
| F11 | Step (to the next node) |

A breakpoint pauses the room's scripts before the node runs. The room's
simulation and clock wait, while its players stay connected. The paused
node shows its inputs. Events raised while paused run, in order, after
it. Hooks answer mid-step, so they never pause; a breakpoint on one is
reported once.

**In a function**, a node runs once for each call. "Called by" in the toolbar
picks whose runs and values to show: one call's, or every call's together
(how often they ran, with the latest values). A breakpoint there stops in
every call. When the room pauses in a function, the editor opens it and picks
that call; the Debug panel lists the calls that led there, and clicking one
shows it. Those calls are outlined in their own graphs. Step goes into a
function; step over goes past it.

**In a shared function**, "Called by" also names the script, as in
"modes/tdm: leader". A breakpoint stops whichever script calls it. The Debug
panel lists the shared files that have breakpoints, with a button to clear
them.

The editor and the server must be the same version to debug.

## Walkthrough: Crossroads

The Crossroads map, its bunker and its Juggernaut script were made this
way.

**The bunker model.** The geometry comes from Blender:
```
blender -b --factory-startup --python tools/blender/make_props.py -- bunker
```
This writes `data/models/props/bunker.glb` with no `col_` nodes. Open it
with `editor data/models/props/bunker.glb`; Problems warns it has no
colliders. Add seven boxes from the Add panel, each sized in the
inspector:
- the two side walls;
- the low front wall and the lintel above the firing slit;
- two posts in the slit;
- the roof.

The inspector's bounds (8.4 × 2.6 × 6.4 m) give the sizes. Ctrl+S writes
`bunker.model.json`.

**The map.** File > New:
1. Name it Crossroads, 140 × 140 m.
2. Add four boxes as the outer walls (2 m thick, 5 m high).
3. Add four 36 m blocks that leave a plus-shaped crossing.
4. Add the `props/tower` at the centre, and a bunker on each road, turned
   to face the middle.
5. Add three Red spawns along the north edge and three Blue along the
   south; place one, then Ctrl+D and move the copies.
6. Add a flag for each team in front of its spawns, armour pickups east
   and west, ammo near the centre, and crate stacks as cover in the roads.

Problems should end with "No problems: mapc would accept this". Ctrl+S
saves it as `crossroads.json`.

**The script.** In the map inspector, Script > Create opens
`data/scripts/maps/crossroads.json`:
1. Name it Juggernaut.
2. Add a room variable `juggernaut` of type tank.
3. Build two branches from Tank destroyed, through a Sequence:
   - *Crown.* The condition: the victim was the Juggernaut, or there is
     none yet; and the killer is a tank other than the victim. If so:
     - Set juggernaut to the killer;
     - Message everyone "<name> is the Juggernaut! ...";
     - Add tank score 1, a bonus on top of the kill's point.
   - *Repair.* If the killer is the Juggernaut, Heal it 25.

Toolbar "Loads" means it is complete. Save, then F5 to play it with bots.
`scriptc --check maps/crossroads --map crossroads` checks it from the
command line, and the "Shipped scripts" test plays it through.
