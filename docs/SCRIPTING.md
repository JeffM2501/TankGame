# Writing room scripts

A room's rules are node-graph scripts: who scores what, when flags move,
when a match ends. The stock modes are scripts too, so anything they do a
script of yours can change. This guide covers the file format, how scripts
run, and how to test one. To build a first script step by step, start
with [guides/SCRIPTS.md](guides/SCRIPTS.md). The shipped scripts are
worked examples:

| Script | What it shows |
|---|---|
| `data/scripts/modes/ffa.json`, `tdm.json`, `ctf.json` | The stock rules: scoring, flags, ending the match |
| `data/scripts/maps/gatehouse.json` | A map script: a timer, a trigger zone and a loop over tanks |
| `data/scripts/maps/crossroads.json` | A map script made in the editor: a room variable holding a tank, comparing tanks, branches |
| `data/scripts/examples/kill_streak.json` | Per-tank variables and messages |
| `data/scripts/examples/kill_points.json` | Adding to a stock rule from an override |
| `data/scripts/examples/sudden_death.json` | A hook that overrules the stock rules |

## Editing scripts

The editor edits scripts as node graphs: File > Open script (or New script,
or "Edit the map's script" / the map inspector's Script row for
`maps/<map>.json`), or `editor data/scripts/examples/kill_streak.json`.
The viewport becomes a canvas ([EDITOR.md](EDITOR.md) covers it in full):

- **Add nodes** from the Add panel (drag them in, or click then click), or
  right-click the canvas for a searchable list. Variables have their own
  Get and Set entries.
- **Link** by dragging from a pin to a pin. Each link is checked as you
  draw it, with the same checks as `scriptc` and the server: the pin under
  the mouse turns green or red, and the reason shows over the canvas. A link
  dropped on empty canvas opens the list, filtered to nodes that can take
  it, and links the node it adds. Alt+click a pin to break its links.
- **Values**: click the value next to an unlinked input to edit it, or use
  the inspector. Teams, entities (when the script was opened from its map)
  and pins with set options are chosen from lists.
- **Comments** (the toolbar's Comment button) frame the selected nodes;
  moving a comment moves what is inside it.
- Wheel zooms, a right or middle drag pans, F frames the selection, Delete
  deletes, Ctrl+D duplicates and Ctrl+Z undoes. The Problems panel and the
  toolbar show what the game would say about the script as it stands.

The editor keeps node positions and comments in the file (fields the game
ignores) and leaves everything else as written. Scripts written by hand open
laid out by their links.

## Where scripts come from

A room runs its scripts in layers, bottom to top:

1. **The mode's rules**: `data/scripts/modes/<ffa|tdm|ctf>.json`. Every room
   runs one; they load with the game's data, so an error in one stops the
   game from starting.
2. **The map's script**: `data/scripts/maps/<map file name>.json`, if there
   is one. Gatehouse's makes its plateau a hill.
3. **Overrides**: each `server --script NAME` (a name under `data/scripts/`
   without `.json`, or a path to a `.json` file), in the order given.

Offline play runs layers 1 and 2. The server logs each layer as it loads:

```
rules: 'Capture the flag' script (mode)
script 'King of the hill' (map): .../data/scripts/maps/gatehouse.json
script 'Sudden death' (override): .../data/scripts/examples/sudden_death.json
```

## The file

```json
{
  "format": 1,
  "name": "Kill streak",
  "description": "What it does, for the server log and tools",
  "variables": [
    { "name": "streak", "type": "int", "scope": "tank", "description": "Kills since this tank last died" },
    { "name": "announceFrom", "type": "int", "scope": "room", "default": 3 }
  ],
  "nodes": [
    { "id": "destroyed", "type": "event.tank_destroyed" },
    { "id": "bonus", "type": "score.add_tank", "inputs": { "amount": 1 } },
    { "id": "threshold", "type": "var.get", "settings": { "variable": "announceFrom" } }
  ],
  "links": [
    { "from": "destroyed.then", "to": "bonus.exec" },
    { "from": "destroyed.killer", "to": "bonus.tank" }
  ]
}
```

- **Nodes** have an `id` (letters, digits, `_`, `-`) and a `type`. `inputs`
  gives literal values for input pins; a linked pin ignores its literal.
- **Links** join `node.pin` to `node.pin`. Exec links (`then` → `exec`) say
  what runs next; data links carry values. An exec output takes one link: use
  `flow.sequence` to run several things in turn. A data output can feed any
  number of inputs.
- **Variables** have a `type`, a `scope` (`room`: one value; `tank`: one per
  tank, read and written with a `tank` pin) and an optional `default`. They
  reset when a match starts.
- **Types**: `bool`, `int`, `float`, `vec3`, `string`, `tank`, `team`,
  `flag`, `entity`, and `list<…>` of any of them. Teams are numbers from 0
  (red, blue, green, yellow), -1 for none. Some pins are wildcards (`T`):
  the first link decides their type, so `compare.equal` compares tanks,
  numbers or text alike.
- **Map entities** are written by their GUID from the map file (the Gatehouse
  script names its hill trigger `"2ef09536-…"`). Scripts that name entities
  are checked against the room's map when they load.

Fields the loader doesn't know (an editor's positions, comments, colours) are
kept.

## The kinds of node

`scriptc --nodes` lists every node with its pins; `scriptc --nodes --json`
gives the same for tools.

- **Events** (`event.*`) start a chain: `tank_destroyed`, `flag_touched`,
  `trigger_entered`, `timer`, `time_limit`, `tick` and the rest. Every layer
  hears every event, mode first.
- **Hooks** (`hook.*`) answer a question the game asks on the spot: how much
  damage a hit does, whether a tank may take a pickup or change its loadout,
  whether the match may end now. Only the top layer that handles a hook is
  asked. Its chain ends in `hook.return` with the answer;
  `hook.call_previous` asks the layer below (in the end, the game's default)
  so an override can adjust an answer instead of replacing it.
- **Actions** change the game: scores, flags, messages, movers, timers,
  damage and healing, `match.end`.
- **Flow**: `flow.branch`, `flow.sequence`, `flow.for_each`, `flow.delay`
  (continues later, keeping the event's values), `flow.gate`,
  `flow.do_once`.
- **Pure nodes** compute values and run when something needs their output:
  queries (`tank.position`, `flag.state`, `match.clock`), maths, comparisons,
  logic, text and lists.

## How the stock rules work

Reading the mode scripts is the quickest way to learn what a rule needs:

- **Kills** (`event.tank_destroyed`): the victim gets a death; a killer who
  is an enemy gets a kill and a point (and the team a point in team
  deathmatch); destroying yourself or a teammate costs a point.
- **Flags** (capture the flag): `event.flag_touched` fires every tick a live
  tank touches a flag it isn't carrying. Your own dropped flag goes home
  (`flag.send_home`, `returnScore` points); an enemy flag nobody carries is
  taken (`flag.attach`). `event.flag_base_touched` with your own flag at home
  and an enemy flag in hand is a capture (`flag.captured`, a capture stat,
  `captureScore` points and a team point). A carrier who dies or leaves drops
  the flag (`flag.drop` with `return_after`, the countdown players see), and
  `event.tick` sends home any flag dropped for `returnTime` seconds.
  Flag and base touches run one by one as they happen, each seeing what the
  touches before it did: a flag captured or sent home this tick is no longer
  where a later touch found it, so that touch doesn't fire.
- **Ending the match**: every tick, the leading tank (or team) is compared
  with the score limit from `match.clock`; when the clock runs out
  (`event.time_limit`), the leader wins and a shared lead is a draw. Either
  way it's `match.end`.

What the game itself still does: moving flags with their carriers, counting
how long a flag has lain dropped, touching and trigger zones, and everything
about driving, shooting and damage.

## Changing a stock rule

Overrides layer on top, so there are three ways to change what the mode
does:

- **Add to it.** Every layer hears every event, so an override can do more
  on top of the mode's response. `kill_points` gives each enemy kill one
  extra point (and the team one in team deathmatch): the mode already gave
  the first.
- **Answer a hook.** `sudden_death` handles `hook.allow_match_end`: when the
  clock has run out (`time_up`) and the score is level (no winner), it
  answers false and the match plays on. While a match runs past its time
  limit, `event.time_limit` fires every tick, so the mode's script tries
  again each tick and ends the match as soon as someone leads.
- **Adjust a hook.** A `hook.damage` handler that calls
  `hook.call_previous` and adds one to the answer makes every hit stronger
  by one, whatever the layers below decided.

## Limits

Scripts can't stall or crash a room. Each run (an event or hook chain) has a
budget of 20,000 instructions, and all scripts together 200,000 per tick;
hooks may nest 8 deep; each script may hold 256 pending delays and 64
timers. A script that goes over is stopped for that run and the error is
logged. Per tick, scripts may send 8 messages and write 16 log lines; at
most 10,000 queued events run in one go. Each distinct error is logged at
most every 10 s, with a count of repeats. Random numbers (`math.random_int`, `math.random_float`,
`list.random`) come from the room's own generator, so a match replays the
same way.

## Debugging

The editor's Debug panel watches a room's scripts run. Play-test (F5) starts
its server with a debug port, and the panel connects and attaches to the
Play-test room by itself ("Debug the play-test"). Any other local server
started with `server --no-auth --debug-port N` works too: type its address
and pick a room. A server with accounts refuses `--debug-port`, because a
breakpoint stops a room for everyone in it.

- **Trace** (on by default): nodes that ran glow green for a moment, show
  how many times they ran (`x12`) and the latest value on each output.
  Values are sampled ten times a second and long ones are cut short, so
  it is a picture of what the room is doing, not a full log.
- **Breakpoints**: F9 (or the inspector's Breakpoint box) toggles one on
  the selected nodes; they show as a red dot. When a script reaches one,
  the room pauses there: the editor comes to the front with the node
  outlined in yellow and its input values beside it. The room's
  simulation waits while paused (players stay connected and see the game
  frozen), and events that happen meanwhile wait their turn.
- **Stepping**: F11 steps to the next node, F10 steps over (stays in this
  event, skipping pure nodes and what nested sequences run), F8
  continues, or pauses a running room. Detaching, disconnecting or
  closing the editor lets the room carry on.
- Hooks (the nodes that answer the game, such as `hook.can_pick_up`) run
  in the middle of the simulation and can't wait, so a breakpoint inside
  one is noted in the log and passed over.

Breakpoints are kept per script while the editor runs, and are sent again
when the play-test restarts. Saving a script during a play-test reloads
the room with it.

## Checking and testing

```
scriptc --check examples/sudden_death                         # types, links, unreachable nodes
scriptc --check maps/gatehouse --map data/maps/gatehouse.json  # entity ids against a map
scriptc --print examples/kill_points                          # each event's chain, as text
scriptc --diagram modes/ctf -o ctf.html                        # the graph, drawn
```

Then run it: `server --map gatehouse --mode tdm --bots 5 --script
examples/sudden_death --time-limit 1`. Messages show in the players' message
feed; errors go to the server log. `tests/test_world_scripts.cpp` runs each
shipped script against a `World`; a test of your own can load scripts the
same way (`LoadRoomScripts`, then `World::SetScripts`).
