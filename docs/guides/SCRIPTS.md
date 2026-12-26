# Making a script

A room's rules are node-graph scripts: what scores, what players are
told, when the match ends. This guide builds two scripts from nothing:

- **First blood**: the first enemy kill of each match is announced to
  everyone and earns bonus points. It shows events, actions, branches
  and a room variable.
- **Spawn protection**: a tank takes no damage for 3 seconds after it
  spawns. It shows per-tank variables and hooks, which answer the game's
  questions.

[SCRIPTING.md](../SCRIPTING.md) is the reference: every kind of node,
how the stock rules work, the limits and the debugger.

## Where a script runs

A room runs scripts in layers:

1. **The mode's rules**, `data/scripts/modes/<ffa|tdm|ctf>.json`.
2. **The map's script**, `data/scripts/maps/<map>.json`, if there is
   one.
3. **Overrides**: each `--script` the server was given, or a room's
   `scripts` in its config.

A script is a file under `data/scripts/`. Save both of these in
`data/scripts/examples/`, beside the shipped examples. They are
overrides there, which can be added to any room. Saved as
`data/scripts/maps/quarry.json` instead, either one would be part of the
Quarry map ([MAPS.md](MAPS.md)).

## How a graph runs

A script is nodes joined by links.

- **Events** (`event.*`) start a chain when something happens in the
  room: a tank destroyed, a match started, a timer run out.
- **Exec links** (`then` → `exec`) say what runs next, in order. An
  action such as `message.all` runs when the exec link reaches it.
- **Data links** carry values: the tank that was destroyed, a number, a
  piece of text. A node's inputs can also hold typed-in values.
- **Pure nodes** (`tank.name`, `compare.less`, `logic.and`) have no exec
  pins. They work out their output whenever a node that runs needs it.

Every node type and its pins: `scriptc --nodes`.

## First blood

In words: when a tank is destroyed, check that it had a killer and that
the killer was an enemy. If so, and only for the first such kill this
match, tell everyone and add the bonus to the killer's score.

### In the editor

1. File > New script. In the inspector (nothing selected), name it
   "First blood" and add a room variable `bonus`, type int, default 2.
2. From the Add panel, or the right-click list, add **Tank destroyed**.
3. Drag from its `killer` pin onto empty canvas and choose **Is a tank**.
   Drag from `killer` again and choose **Are enemies**, then link
   `victim` to its `b`.
4. Add **And**, and link the two results into it.
5. Add **Branch**. Link Tank destroyed's `then` to its `exec`, and And's
   result to its `condition`.
6. From Branch's `true`, add **Do once**. From that, **Message everyone**,
   then **Add tank score**.
7. For the message: **Name** of the killer, into **Join text** with
   `b` = " drew first blood!", into the message's `text`.
8. For the score: link `killer` to its `tank`, and a **Get bonus** to its
   `amount` (the variable's Get entry, at the top of the list).
9. Add **Match started** → **Message everyone**, "First blood earns a
   bonus!".

Save it as `data/scripts/examples/first_blood.json`. The toolbar says
"Loads" once the script is complete. While it doesn't, the Problems
panel says what is missing.

### The file

The editor writes this, plus each node's position:

```json
{
  "format": 1,
  "name": "First blood",
  "description": "The first enemy kill of each match is announced and earns bonus points.",
  "variables": [
    { "name": "bonus", "type": "int", "scope": "room", "default": 2, "description": "Extra points for first blood" }
  ],
  "nodes": [
    { "id": "started", "type": "event.match_started" },
    { "id": "announce", "type": "message.all", "inputs": { "text": "First blood earns a bonus!" } },

    { "id": "destroyed", "type": "event.tank_destroyed" },
    { "id": "killerHere", "type": "tank.is_valid" },
    { "id": "enemies", "type": "tank.is_enemy" },
    { "id": "isKill", "type": "logic.and" },
    { "id": "branch", "type": "flow.branch" },
    { "id": "once", "type": "flow.do_once" },
    { "id": "name", "type": "tank.name" },
    { "id": "text", "type": "text.join", "inputs": { "b": " drew first blood!" } },
    { "id": "tell", "type": "message.all" },
    { "id": "amount", "type": "var.get", "settings": { "variable": "bonus" } },
    { "id": "reward", "type": "score.add_tank" }
  ],
  "links": [
    { "from": "started.then", "to": "announce.exec" },

    { "from": "destroyed.then", "to": "branch.exec" },
    { "from": "destroyed.killer", "to": "killerHere.tank" },
    { "from": "destroyed.killer", "to": "enemies.a" },
    { "from": "destroyed.victim", "to": "enemies.b" },
    { "from": "killerHere.result", "to": "isKill.a" },
    { "from": "enemies.result", "to": "isKill.b" },
    { "from": "isKill.result", "to": "branch.condition" },
    { "from": "branch.true", "to": "once.exec" },
    { "from": "once.then", "to": "tell.exec" },
    { "from": "destroyed.killer", "to": "name.tank" },
    { "from": "name.result", "to": "text.a" },
    { "from": "text.result", "to": "tell.text" },
    { "from": "tell.then", "to": "reward.exec" },
    { "from": "destroyed.killer", "to": "reward.tank" },
    { "from": "amount.value", "to": "reward.amount" }
  ]
}
```

What each part does:

- **The killer check.**
  - A tank destroyed with nobody to blame, such as by a script's
    `tank.destroy`, has no killer, so `killer` is not a valid tank.
  - Destroying yourself makes the killer the victim, and destroying a
    teammate makes it a friend. `tank.is_enemy` is false for both. In
    free for all, any two different tanks are enemies.
- **`flow.do_once`** lets the chain through the first time only. It
  opens again at the next match, as every variable resets then too.
- **The bonus comes on top.** Every layer hears every event, so the
  mode's own rules still give the kill its usual point. This script
  only adds to it.
- **Everything that ran keeps its values.** The message and the score
  both read `destroyed.killer`: an event's outputs hold for its whole
  chain.

## Checking and running it

```
scriptc --check examples/first_blood
```

This checks the script the way the server will: types, links, nodes
nothing can reach. It prints `ok: examples/first_blood ("First blood",
13 nodes, 16 links, 0 warnings)`. Errors name the node and pin.
`scriptc --print` writes each chain out as text, a quick way to read a
graph back:

```
on Tank destroyed [destroyed] (victim: tank, killer: tank)
  Branch [branch]  condition: logic.and(a: tank.is_valid(tank: destroyed.killer), b: tank.is_enemy(a: destroyed.killer, b: destroyed.victim))
  true:
    Do once [once]
    Message everyone [tell]  text: text.join(a: tank.name(tank: destroyed.killer), b: " drew first blood!")
    Add tank score [reward]  tank: destroyed.killer, amount: var bonus
```

`scriptc --diagram examples/first_blood -o first_blood.html` draws the
graph as a web page.

Then play it:

```
server --no-auth --map quarry --mode ffa --bots 6 --script examples/first_blood --watch-maps
client --connect 127.0.0.1 --no-auth
```

The server log lists the layers as it loads them:

```
rules: 'Free-for-all' script (mode)
script 'First blood' (override): .../data/scripts/examples/first_blood.json
```

Messages show in the players' message feed, not in the server log. To
see a chain run from the log, add a `debug.log` action to it.
`--watch-maps` reloads the room when the script is saved.

## Spawn protection

In words: when a tank spawns, remember the time. When a tank is about to
take damage, the game asks how much it should lose. If the tank spawned
less than 3 seconds ago, the answer is none; otherwise it is whatever
the game would have done.

```json
{
  "format": 1,
  "name": "Spawn protection",
  "description": "Tanks take no damage for a few seconds after they spawn.",
  "variables": [
    { "name": "spawnedAt", "type": "float", "scope": "tank", "description": "When this tank last spawned (match seconds)" },
    { "name": "protectFor", "type": "float", "scope": "room", "default": 3.0, "description": "Seconds of protection" }
  ],
  "nodes": [
    { "id": "spawned", "type": "event.tank_spawned" },
    { "id": "spawnClock", "type": "match.clock" },
    { "id": "mark", "type": "var.set", "settings": { "variable": "spawnedAt" } },

    { "id": "hit", "type": "hook.damage" },
    { "id": "previous", "type": "hook.call_previous" },
    { "id": "hitClock", "type": "match.clock" },
    { "id": "since", "type": "var.get", "settings": { "variable": "spawnedAt" } },
    { "id": "age", "type": "math.subtract" },
    { "id": "window", "type": "var.get", "settings": { "variable": "protectFor" } },
    { "id": "fresh", "type": "compare.less" },
    { "id": "answer", "type": "logic.select", "inputs": { "a": 0.0 } },
    { "id": "reply", "type": "hook.return" }
  ],
  "links": [
    { "from": "spawned.then", "to": "mark.exec" },
    { "from": "spawned.tank", "to": "mark.tank" },
    { "from": "spawnClock.elapsed", "to": "mark.value" },

    { "from": "hit.then", "to": "previous.exec" },
    { "from": "previous.then", "to": "reply.exec" },
    { "from": "hit.victim", "to": "since.tank" },
    { "from": "hitClock.elapsed", "to": "age.a" },
    { "from": "since.value", "to": "age.b" },
    { "from": "age.result", "to": "fresh.a" },
    { "from": "window.value", "to": "fresh.b" },
    { "from": "fresh.result", "to": "answer.condition" },
    { "from": "previous.result", "to": "answer.b" },
    { "from": "answer.result", "to": "reply.value" }
  ]
}
```

What's new here:

- **A tank variable.** `spawnedAt` has `"scope": "tank"`: every tank has
  its own. `var.set` and `var.get` take a `tank` pin to say whose.
- **A hook.** `hook.damage` isn't news of something done: the game asks
  it, mid-hit, how much damage this hit does. Its chain must end in
  `hook.return` with the answer. Only the top layer that handles a hook
  is asked.
- **`hook.call_previous`** asks the layer below for its answer: a lower
  script's, or in the end the game's own (the weapon's damage). Using
  it, rather than `hit.amount`, means another script that changes
  damage still works under this one.
- **`logic.select`** picks `a` (0, no damage) when the condition holds,
  otherwise `b` (the usual answer). Its pins take their type, float,
  from what is linked to them.

Hooks run in the middle of the simulation and must answer at once. A
hook chain that ends without `hook.return`, or waits at a `flow.delay`,
gives no answer, and the layer below answers instead. Breakpoints inside
hooks are passed over. The other hooks:
- `hook.allow_pickup`: may this tank take this pickup?
- `hook.allow_loadout`: may this tank change its loadout?
- `hook.allow_match_end`: may the match end now?

Check the script, then run both together, in the order given:

```
scriptc --check examples/spawn_protection
server --no-auth --map quarry --mode ffa --bots 6 --script examples/spawn_protection --script examples/first_blood
```

## Debugging

- **`debug.log`** writes a line to the server log, which players never
  see.
- **The editor's Debug panel** shows a running room's scripts live:
  - nodes glow as they run, and show their latest values;
  - F9 sets a breakpoint, which pauses the room when a chain reaches it;
  - F10 and F11 step from there.

  Play-test with F5 and it attaches by itself. For a server you started
  yourself, give it `--no-auth --debug-port N`. See
  [SCRIPTING.md](../SCRIPTING.md#debugging).
- **Scripts can't hang a room.** A chain that runs too long is stopped,
  and messages over the limit for one tick are dropped. Both are logged,
  and the room plays on. The limits are in
  [SCRIPTING.md](../SCRIPTING.md#limits).

## Putting it on a server

- **For one room:** `server --script examples/first_blood`.
- **In a config file:** name it in a room's `scripts`:

  ```json
  { "rooms": [ { "name": "Quarry", "map": "quarry", "mode": "ffa",
                 "scripts": ["examples/first_blood", "examples/spawn_protection"] } ] }
  ```

- **For player-opened rooms:** list it under `playerRooms.scripts`.
  Players can then add it to rooms they open.

Scripts run only on the server: players don't download them and don't
need them installed. A map's own script travels with the map, on the
server.

## Testing it in code

`tests/test_world_scripts.cpp` plays each shipped script against a
`World`. A script you add to the repository should get a test there too.
Load it with `LoadRoomScripts`, give it to the world with
`World::SetScripts`, and check what it did.
