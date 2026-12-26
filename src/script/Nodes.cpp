#include "script/Nodes.h"

#include <unordered_map>

namespace tg::script
{

namespace
{

using namespace types;

PinDecl Pin(std::string name, ValueType type, std::string description = {})
{
    PinDecl p;
    p.name = std::move(name);
    p.type = type;
    p.description = std::move(description);
    return p;
}

// A wildcard pin: T, or list<T> with `list`.
PinDecl Wild(std::string name, std::string description = {}, bool list = false)
{
    PinDecl p = Pin(std::move(name), ValueType{BaseType::BOOL, list}, std::move(description));
    p.wildcard = true;
    return p;
}

PinDecl ExecIn(std::string name = "exec")
{
    return Pin(std::move(name), EXEC);
}

PinDecl ExecOut(std::string name = "then", std::string description = {})
{
    return Pin(std::move(name), EXEC, std::move(description));
}

const std::vector<ValueType> NUMBERS{INT, FLOAT};
const std::vector<ValueType> ARITHMETIC{INT, FLOAT, VEC3};
const std::vector<std::string> PICKUP_KINDS{"armor", "ammo"};
const std::vector<std::string> STATS{"kills", "deaths", "captures"};

struct Builder
{
    std::vector<NodeDecl>& out;

    void Event(std::string type, std::string title, std::string description, std::vector<PinDecl> values)
    {
        NodeDecl d;
        d.type = std::move(type);
        d.category = "Events";
        d.title = std::move(title);
        d.description = std::move(description);
        d.kind = NodeKind::EVENT;
        d.outputs.push_back(ExecOut());
        for (auto& v : values)
        {
            d.outputs.push_back(std::move(v));
        }
        out.push_back(std::move(d));
    }

    void Hook(std::string type, std::string title, std::string description, std::vector<PinDecl> values,
              ValueType result)
    {
        NodeDecl d;
        d.type = std::move(type);
        d.category = "Hooks";
        d.title = std::move(title);
        d.description = std::move(description);
        d.kind = NodeKind::HOOK;
        d.hookResult = result;
        d.outputs.push_back(ExecOut());
        for (auto& v : values)
        {
            d.outputs.push_back(std::move(v));
        }
        out.push_back(std::move(d));
    }

    void Action(std::string type, std::string category, std::string title, std::string description,
                std::vector<PinDecl> inputs, std::vector<PinDecl> outputs = {})
    {
        NodeDecl d;
        d.type = std::move(type);
        d.category = std::move(category);
        d.title = std::move(title);
        d.description = std::move(description);
        d.kind = NodeKind::ACTION;
        d.inputs.push_back(ExecIn());
        for (auto& p : inputs)
        {
            d.inputs.push_back(std::move(p));
        }
        d.outputs.push_back(ExecOut());
        for (auto& p : outputs)
        {
            d.outputs.push_back(std::move(p));
        }
        out.push_back(std::move(d));
    }

    NodeDecl& Pure(std::string type, std::string category, std::string title, std::string description,
                   std::vector<PinDecl> inputs, std::vector<PinDecl> outputs, std::vector<ValueType> allowed = {})
    {
        NodeDecl d;
        d.type = std::move(type);
        d.category = std::move(category);
        d.title = std::move(title);
        d.description = std::move(description);
        d.kind = NodeKind::PURE_VALUE;
        d.inputs = std::move(inputs);
        d.outputs = std::move(outputs);
        d.wildcardAllowed = std::move(allowed);
        out.push_back(std::move(d));
        return out.back();
    }

    NodeDecl& Raw(NodeDecl d)
    {
        out.push_back(std::move(d));
        return out.back();
    }
};

std::vector<NodeDecl> BuildRegistry()
{
    std::vector<NodeDecl> nodes;
    Builder b{nodes};

    // --- Events -------------------------------------------------------------
    b.Event("event.match_started", "Match started", "A match begins (also the first one after the room opens).", {});
    b.Event("event.match_ended", "Match ended", "The match ended and intermission begins.",
            {Pin("winner_team", TEAM, "The winning team, or -1 (none or a tie)"),
             Pin("winner_tank", TANK, "The winning tank in free-for-all, or none")});
    b.Event("event.time_limit", "Time limit reached",
            "The match clock reached the room's time limit. Raised again every tick while the match goes on "
            "past it (overtime). Nothing happens unless a script ends the match.",
            {});
    b.Event("event.tick", "Every tick", "Runs every simulation tick (60 a second). Keep it cheap.",
            {Pin("dt", FLOAT, "Seconds since the last tick")});
    b.Event("event.timer", "Timer fired", "A timer started with timer.start ran out.",
            {Pin("name", STRING, "The timer's name")});
    b.Event("event.player_joined", "Player joined", "A player or bot joined the room.",
            {Pin("tank", TANK, "Their tank")});
    b.Event("event.player_left", "Player left", "A player or bot is leaving the room (their tank still exists).",
            {Pin("tank", TANK, "Their tank")});
    b.Event("event.tank_spawned", "Tank spawned", "A tank (re)spawned.", {Pin("tank", TANK)});
    b.Event(
        "event.tank_damaged", "Tank damaged", "A tank took damage (after hooks).",
        {Pin("victim", TANK), Pin("attacker", TANK, "Who did it, or none"), Pin("amount", FLOAT, "Hit points lost")});
    b.Event("event.tank_destroyed", "Tank destroyed", "A tank was destroyed.",
            {Pin("victim", TANK), Pin("killer", TANK, "Who did it, or none (or the victim itself)")});
    b.Event("event.pickup_collected", "Pickup collected", "A tank collected a pickup.",
            {Pin("tank", TANK), Pin("kind", STRING, "\"armor\" or \"ammo\"")});
    b.Event("event.flag_touched", "Flag touched",
            "A live tank is touching a flag (home, dropped or carried by "
            "someone else). Raised every tick while they touch.",
            {Pin("tank", TANK), Pin("flag", FLAG)});
    b.Event("event.flag_base_touched", "Flag base touched",
            "A live tank is on a team's flag base. Raised every "
            "tick while it is there.",
            {Pin("tank", TANK), Pin("team", TEAM, "Whose base")});
    b.Event("event.trigger_entered", "Trigger entered", "A tank entered a map trigger zone.",
            {Pin("tank", TANK), Pin("trigger", ENTITY, "The trigger's map entity")});
    b.Event("event.trigger_left", "Trigger left", "A tank left a map trigger zone (or died in it).",
            {Pin("tank", TANK), Pin("trigger", ENTITY)});

    // --- Hooks --------------------------------------------------------------
    b.Hook("hook.damage", "Damage", "About to damage a tank: answer the hit points it loses (0 cancels).",
           {Pin("victim", TANK), Pin("attacker", TANK, "Who did it, or none"),
            Pin("amount", FLOAT, "The damage the weapon does")},
           FLOAT);
    b.Hook("hook.allow_pickup", "Allow pickup", "A tank is about to collect a pickup: answer whether it may.",
           {Pin("tank", TANK), Pin("kind", STRING, "\"armor\" or \"ammo\"")}, BOOL);
    b.Hook("hook.allow_loadout", "Allow loadout change", "A tank asks to change its loadout: answer whether it may.",
           {Pin("tank", TANK)}, BOOL);
    b.Hook("hook.allow_match_end", "Allow match end",
           "A script ended the match: answer whether it ends now "
           "(false plays on; the script that ended it can end it again later).",
           {Pin("winner_team", TEAM, "-1 for none"), Pin("winner_tank", TANK, "Free-for-all winner, or none"),
            Pin("time_up", BOOL, "Whether the clock has reached the time limit")},
           BOOL);
    {
        NodeDecl d;
        d.type = "hook.return";
        d.category = "Hooks";
        d.title = "Return";
        d.description = "Answers the hook this chain belongs to. The chain stops here.";
        d.kind = NodeKind::ACTION;
        d.special = NodeSpecial::HOOK_RETURN;
        d.inputs = {ExecIn(), Wild("value", "The answer")};
        b.Raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "hook.call_previous";
        d.category = "Hooks";
        d.title = "Call previous";
        d.description = "Asks the script this hook handler replaced (the stock rule, or the engine's default) for "
                        "its answer, so an override can adjust it.";
        d.kind = NodeKind::ACTION;
        d.special = NodeSpecial::CALL_PREVIOUS;
        d.inputs = {ExecIn()};
        d.outputs = {ExecOut(), Wild("result", "The previous handler's answer")};
        b.Raw(std::move(d));
    }

    // --- Flow ---------------------------------------------------------------
    {
        NodeDecl d;
        d.type = "flow.branch";
        d.category = "Flow";
        d.title = "Branch";
        d.description = "Runs \"true\" or \"false\" depending on the condition.";
        d.kind = NodeKind::FLOW;
        d.inputs = {ExecIn(), Pin("condition", BOOL)};
        d.outputs = {ExecOut("true"), ExecOut("false")};
        b.Raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "flow.sequence";
        d.category = "Flow";
        d.title = "Sequence";
        d.description = "Runs each connected output in turn, then1 first.";
        d.kind = NodeKind::FLOW;
        d.inputs = {ExecIn()};
        for (int i = 1; i <= 6; ++i)
        {
            d.outputs.push_back(ExecOut("then" + std::to_string(i)));
        }
        b.Raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "flow.for_each";
        d.category = "Flow";
        d.title = "For each";
        d.description = "Runs \"body\" once per item in the list, then \"completed\".";
        d.kind = NodeKind::FLOW;
        d.inputs = {ExecIn(), Wild("list", "The items", true)};
        d.outputs = {ExecOut("body", "Once per item"), Wild("item", "The current item"),
                     Pin("index", INT, "The current item's position, from 0"),
                     ExecOut("completed", "After the last item")};
        b.Raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "flow.delay";
        d.category = "Flow";
        d.title = "Delay";
        d.description = "Continues after some seconds (event values are kept). A chain may loop back through a "
                        "delay.";
        d.kind = NodeKind::FLOW;
        d.latent = true;
        d.inputs = {ExecIn(), Pin("seconds", FLOAT).Def(1.0)};
        d.outputs = {ExecOut()};
        b.Raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "flow.gate";
        d.category = "Flow";
        d.title = "Gate";
        d.description = "\"enter\" continues to \"exit\" only while the gate is open; \"open\", \"close\" and "
                        "\"toggle\" change it. Each gate node keeps its own state for the match.";
        d.kind = NodeKind::FLOW;
        d.inputs = {ExecIn("enter"), ExecIn("open"), ExecIn("close"), ExecIn("toggle"),
                    Pin("start_open", BOOL).Def(true)};
        d.outputs = {ExecOut("exit")};
        b.Raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "flow.do_once";
        d.category = "Flow";
        d.title = "Do once";
        d.description = "Continues the first time only, until \"reset\" (or the next match).";
        d.kind = NodeKind::FLOW;
        d.inputs = {ExecIn(), ExecIn("reset")};
        d.outputs = {ExecOut()};
        b.Raw(std::move(d));
    }

    // --- Variables ----------------------------------------------------------
    {
        NodeDecl d;
        d.type = "var.get";
        d.category = "Variables";
        d.title = "Get variable";
        d.description = "Reads a variable (setting \"variable\"). Per-tank variables need the tank.";
        d.kind = NodeKind::PURE_VALUE;
        d.special = NodeSpecial::VARIABLE_GET;
        d.inputs = {Pin("tank", TANK, "Whose value (per-tank variables only)").Opt()};
        d.outputs = {Wild("value")};
        b.Raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "var.set";
        d.category = "Variables";
        d.title = "Set variable";
        d.description = "Writes a variable (setting \"variable\"). Per-tank variables need the tank.";
        d.kind = NodeKind::ACTION;
        d.special = NodeSpecial::VARIABLE_SET;
        d.inputs = {ExecIn(), Pin("tank", TANK, "Whose value (per-tank variables only)").Opt(), Wild("value")};
        d.outputs = {ExecOut(), Wild("value", "The value written")};
        b.Raw(std::move(d));
    }

    // --- Maths and logic ----------------------------------------------------
    b.Pure("math.add", "Maths", "Add", "a + b", {Wild("a"), Wild("b")}, {Wild("result")}, ARITHMETIC);
    b.Pure("math.subtract", "Maths", "Subtract", "a - b", {Wild("a"), Wild("b")}, {Wild("result")}, ARITHMETIC);
    b.Pure("math.multiply", "Maths", "Multiply", "a * b", {Wild("a"), Wild("b")}, {Wild("result")}, NUMBERS);
    b.Pure("math.divide", "Maths", "Divide", "a / b (whole numbers round toward zero; dividing by 0 gives 0)",
           {Wild("a"), Wild("b")}, {Wild("result")}, NUMBERS);
    b.Pure("math.modulo", "Maths", "Remainder", "The remainder of a / b (0 when b is 0)",
           {Pin("a", INT), Pin("b", INT)}, {Pin("result", INT)});
    b.Pure("math.negate", "Maths", "Negate", "-value", {Wild("value")}, {Wild("result")}, ARITHMETIC);
    b.Pure("math.abs", "Maths", "Absolute", "|value|", {Wild("value")}, {Wild("result")}, NUMBERS);
    b.Pure("math.min", "Maths", "Minimum", "The smaller of a and b", {Wild("a"), Wild("b")}, {Wild("result")}, NUMBERS);
    b.Pure("math.max", "Maths", "Maximum", "The larger of a and b", {Wild("a"), Wild("b")}, {Wild("result")}, NUMBERS);
    b.Pure("math.clamp", "Maths", "Clamp", "value kept between low and high",
           {Wild("value"), Wild("low"), Wild("high")}, {Wild("result")}, NUMBERS);
    b.Pure("math.scale", "Maths", "Scale vector", "vector * factor", {Pin("vector", VEC3), Pin("factor", FLOAT)},
           {Pin("result", VEC3)});
    b.Pure("math.distance", "Maths", "Distance", "Metres between two points", {Pin("a", VEC3), Pin("b", VEC3)},
           {Pin("result", FLOAT)});
    b.Pure("math.random_float", "Maths", "Random number", "A random number from min up to max",
           {Pin("min", FLOAT).Def(0.0), Pin("max", FLOAT).Def(1.0)}, {Pin("result", FLOAT)});
    b.Pure("math.random_int", "Maths", "Random whole number", "A random whole number from min to max, inclusive",
           {Pin("min", INT).Def(0), Pin("max", INT).Def(1)}, {Pin("result", INT)});
    b.Pure("math.to_float", "Maths", "To number", "A whole number as a number", {Pin("value", INT)},
           {Pin("result", FLOAT)});
    b.Pure("math.round", "Maths", "Round", "A number rounded to a whole number",
           {Pin("value", FLOAT), Pin("mode", STRING).Def("nearest").OneOf({"nearest", "down", "up", "toward_zero"})},
           {Pin("result", INT)});

    b.Pure("vec.make", "Vectors", "Make vector", "A vector from x, y and z",
           {Pin("x", FLOAT).Def(0.0), Pin("y", FLOAT).Def(0.0), Pin("z", FLOAT).Def(0.0)}, {Pin("result", VEC3)});
    b.Pure("vec.split", "Vectors", "Split vector", "A vector's x, y and z", {Pin("vector", VEC3)},
           {Pin("x", FLOAT), Pin("y", FLOAT), Pin("z", FLOAT)});

    b.Pure("compare.equal", "Compare", "Equal", "a == b", {Wild("a"), Wild("b")}, {Pin("result", BOOL)});
    b.Pure("compare.not_equal", "Compare", "Not equal", "a != b", {Wild("a"), Wild("b")}, {Pin("result", BOOL)});
    b.Pure("compare.less", "Compare", "Less", "a < b", {Wild("a"), Wild("b")}, {Pin("result", BOOL)}, NUMBERS);
    b.Pure("compare.less_equal", "Compare", "Less or equal", "a <= b", {Wild("a"), Wild("b")}, {Pin("result", BOOL)},
           NUMBERS);
    b.Pure("compare.greater", "Compare", "Greater", "a > b", {Wild("a"), Wild("b")}, {Pin("result", BOOL)}, NUMBERS);
    b.Pure("compare.greater_equal", "Compare", "Greater or equal", "a >= b", {Wild("a"), Wild("b")},
           {Pin("result", BOOL)}, NUMBERS);

    b.Pure("logic.and", "Logic", "And", "a and b", {Pin("a", BOOL), Pin("b", BOOL)}, {Pin("result", BOOL)});
    b.Pure("logic.or", "Logic", "Or", "a or b", {Pin("a", BOOL), Pin("b", BOOL)}, {Pin("result", BOOL)});
    b.Pure("logic.not", "Logic", "Not", "not value", {Pin("value", BOOL)}, {Pin("result", BOOL)});
    b.Pure("logic.select", "Logic", "Select", "a if the condition holds, else b",
           {Pin("condition", BOOL), Wild("a"), Wild("b")}, {Wild("result")});

    b.Pure("text.join", "Text", "Join text", "a followed by b", {Pin("a", STRING).Def(""), Pin("b", STRING).Def("")},
           {Pin("result", STRING)});
    b.Pure("text.from", "Text", "To text", "A value as text (a tank gives its name, a team its colour)",
           {Wild("value")}, {Pin("result", STRING)});

    b.Pure("list.length", "Lists", "Length", "How many items", {Wild("list", "", true)}, {Pin("result", INT)});
    b.Pure("list.get", "Lists", "Get item", "The item at a position (from 0); out of range gives none or zero",
           {Wild("list", "", true), Pin("index", INT)}, {Wild("result")});
    b.Pure("list.contains", "Lists", "Contains", "Whether the list holds the item",
           {Wild("list", "", true), Wild("item")}, {Pin("result", BOOL)});
    b.Pure("list.random", "Lists", "Random item", "A random item (none or zero if the list is empty)",
           {Wild("list", "", true)}, {Wild("result")});

    // --- Game queries -------------------------------------------------------
    b.Pure("tank.is_valid", "Tanks", "Is a tank", "Whether the handle names a tank still in the room",
           {Pin("tank", TANK)}, {Pin("result", BOOL)});
    b.Pure("tank.alive", "Tanks", "Is alive", "Whether the tank is alive", {Pin("tank", TANK)}, {Pin("result", BOOL)});
    b.Pure("tank.team", "Tanks", "Team", "The tank's team (-1 in free-for-all)", {Pin("tank", TANK)},
           {Pin("result", TEAM)});
    b.Pure("tank.name", "Tanks", "Name", "The player's name", {Pin("tank", TANK)}, {Pin("result", STRING)});
    b.Pure("tank.position", "Tanks", "Position", "Where the tank is", {Pin("tank", TANK)}, {Pin("result", VEC3)});
    b.Pure("tank.health", "Tanks", "Hit points", "The tank's hit points, and its maximum", {Pin("tank", TANK)},
           {Pin("result", FLOAT), Pin("max", FLOAT)});
    b.Pure("tank.score", "Tanks", "Score", "The tank's personal score", {Pin("tank", TANK)}, {Pin("result", INT)});
    b.Pure("tank.stat", "Tanks", "Stat", "A scoreboard count",
           {Pin("tank", TANK), Pin("stat", STRING).Def("kills").OneOf(STATS)}, {Pin("result", INT)});
    b.Pure("tank.carried_flag", "Tanks", "Carried flag", "The flag the tank carries, or none", {Pin("tank", TANK)},
           {Pin("result", FLAG), Pin("carrying", BOOL)});
    b.Pure("tank.is_bot", "Tanks", "Is a bot", "Whether a bot drives the tank", {Pin("tank", TANK)},
           {Pin("result", BOOL)});
    b.Pure("tank.is_enemy", "Tanks", "Are enemies",
           "Whether two tanks are on opposing sides (in free-for-all, any "
           "two different tanks)",
           {Pin("a", TANK), Pin("b", TANK)}, {Pin("result", BOOL)});
    b.Pure("tank.in_trigger", "Tanks", "In trigger", "Whether the tank is inside a trigger zone",
           {Pin("tank", TANK), Pin("trigger", ENTITY)}, {Pin("result", BOOL)});
    b.Pure("tanks.all", "Tanks", "All tanks", "Every tank in the room", {}, {Pin("result", ListOf(TANK))});
    b.Pure("tanks.on_team", "Tanks", "Team's tanks", "The tanks on a team", {Pin("team", TEAM)},
           {Pin("result", ListOf(TANK))});
    b.Pure("tanks.none", "Tanks", "No tank", "The empty tank handle", {}, {Pin("result", TANK)});

    b.Pure("team.score", "Teams", "Team score", "A team's score", {Pin("team", TEAM)}, {Pin("result", INT)});
    b.Pure("team.count", "Teams", "Team count", "How many teams the room has (1 in free-for-all)", {},
           {Pin("result", INT)});
    b.Pure("team.all", "Teams", "All teams", "Every team in the room (empty in free-for-all)", {},
           {Pin("result", ListOf(TEAM))});

    b.Pure("flag.of_team", "Flags", "Team's flag", "A team's flag, or none", {Pin("team", TEAM)},
           {Pin("result", FLAG)});
    b.Pure("flags.all", "Flags", "All flags", "Every flag on the map", {}, {Pin("result", ListOf(FLAG))});
    b.Pure("flag.team", "Flags", "Flag's team", "Whose flag it is", {Pin("flag", FLAG)}, {Pin("result", TEAM)});
    b.Pure("flag.state", "Flags", "Flag state", "Where the flag is", {Pin("flag", FLAG)},
           {Pin("at_home", BOOL), Pin("carried", BOOL), Pin("dropped", BOOL),
            Pin("carrier", TANK, "Who carries it, or none"),
            Pin("dropped_for", FLOAT, "Seconds since it was dropped (0 unless dropped)")});
    b.Pure("flag.position", "Flags", "Flag position", "Where the flag is now, and its base", {Pin("flag", FLAG)},
           {Pin("result", VEC3), Pin("home", VEC3)});

    b.Pure("match.clock", "Match", "Match clock", "Seconds played and the room's limits", {},
           {Pin("elapsed", FLOAT), Pin("time_limit", FLOAT, "0 for none"), Pin("score_limit", INT, "0 for none")});
    b.Pure("match.mode", "Match", "Mode", "The room's mode: \"ffa\", \"tdm\" or \"ctf\"", {}, {Pin("result", STRING)});
    b.Pure("match.playing", "Match", "Playing", "Whether a match is on (not intermission)", {}, {Pin("result", BOOL)});
    b.Pure("match.friendly_fire", "Match", "Friendly fire", "Whether the room allows friendly fire", {},
           {Pin("result", BOOL)});

    b.Pure("entity.position", "Map", "Entity position", "Where a map entity is (a mover: where it is now)",
           {Pin("entity", ENTITY)}, {Pin("result", VEC3)});
    b.Pure("entity.name", "Map", "Entity name", "A map entity's name", {Pin("entity", ENTITY)},
           {Pin("result", STRING)});

    // --- Game actions -------------------------------------------------------
    b.Action("score.add_tank", "Score", "Add tank score", "Adds to a tank's personal score",
             {Pin("tank", TANK), Pin("amount", INT).Def(1)});
    b.Action("score.add_stat", "Score", "Add to stat", "Adds to a scoreboard count",
             {Pin("tank", TANK), Pin("stat", STRING).Def("kills").OneOf(STATS), Pin("amount", INT).Def(1)});
    b.Action("score.add_team", "Score", "Add team score", "Adds to a team's score",
             {Pin("team", TEAM), Pin("amount", INT).Def(1)});
    b.Action("score.set_team", "Score", "Set team score", "Sets a team's score",
             {Pin("team", TEAM), Pin("value", INT)});
    b.Action("match.end", "Match", "End match", "Ends the match now; intermission follows",
             {Pin("winner_team", TEAM, "-1 for none").Def(-1), Pin("winner_tank", TANK, "Free-for-all winner").Opt()});

    b.Action("message.tank", "Messages", "Message player", "Shows a message on one player's screen",
             {Pin("tank", TANK), Pin("text", STRING)});
    b.Action("message.team", "Messages", "Message team", "Shows a message to a team",
             {Pin("team", TEAM), Pin("text", STRING)});
    b.Action("message.all", "Messages", "Message everyone", "Shows a message to everyone in the room",
             {Pin("text", STRING)});
    b.Action("debug.log", "Messages", "Log", "Writes a line to the server log (not shown to players)",
             {Pin("text", STRING)});

    b.Action("flag.attach", "Flags", "Give flag", "The tank picks up and carries the flag",
             {Pin("flag", FLAG), Pin("tank", TANK)});
    b.Action("flag.drop", "Flags", "Drop flag", "The flag is dropped where it is now (or at a position)",
             {Pin("flag", FLAG), Pin("position", VEC3, "Where; unset: where the flag is").Opt(),
              Pin("return_after", FLOAT,
                  "Seconds players see counting down until it goes home (the script "
                  "sends it); unset: no countdown")
                  .Opt()});
    b.Action("flag.send_home", "Flags", "Send flag home", "The flag goes back to its base",
             {Pin("flag", FLAG), Pin("by", TANK, "Who returned it, or none").Opt()});
    b.Action("flag.captured", "Flags", "Announce capture",
             "Tells players the flag was captured (sounds, feed) "
             "and sends it home; scoring is up to the script",
             {Pin("flag", FLAG), Pin("by", TANK)});

    b.Action("mover.start", "Map", "Start mover", "Starts a triggered mover (as a trigger would)",
             {Pin("mover", ENTITY)});
    b.Action("mover.stop", "Map", "Stop mover", "Sends a triggered mover back to its start", {Pin("mover", ENTITY)});
    b.Action("pickup.spawn", "Map", "Spawn pickup", "Drops a pickup at a position",
             {Pin("kind", STRING).Def("armor").OneOf(PICKUP_KINDS), Pin("position", VEC3)});

    b.Action("tank.heal", "Tanks", "Heal", "Restores hit points (up to the maximum)",
             {Pin("tank", TANK), Pin("amount", FLOAT)});
    b.Action("tank.damage", "Tanks", "Damage", "Damages a tank as if hit (hooks apply)",
             {Pin("tank", TANK), Pin("amount", FLOAT), Pin("attacker", TANK).Opt()});
    b.Action("tank.destroy", "Tanks", "Destroy", "Destroys a tank", {Pin("tank", TANK), Pin("attacker", TANK).Opt()});
    b.Action("tank.give_ammo", "Tanks", "Give ammo", "Refills a share of each special weapon's ammo",
             {Pin("tank", TANK), Pin("fraction", FLOAT).Def(0.5)});

    b.Action("timer.start", "Timers", "Start timer",
             "Raises event.timer with this name after some seconds "
             "(restarts a timer of the same name)",
             {Pin("name", STRING), Pin("seconds", FLOAT).Def(1.0), Pin("repeat", BOOL).Def(false)});
    b.Action("timer.stop", "Timers", "Stop timer", "Cancels a timer", {Pin("name", STRING)});

    return nodes;
}

} // namespace

const char* KindName(NodeKind kind)
{
    switch (kind)
    {
    case NodeKind::EVENT:
        return "event";
    case NodeKind::HOOK:
        return "hook";
    case NodeKind::ACTION:
        return "action";
    case NodeKind::FLOW:
        return "flow";
    case NodeKind::PURE_VALUE:
        return "pure";
    }
    return "?";
}

int NodeDecl::InputIndex(std::string_view name) const
{
    for (std::size_t i = 0; i < inputs.size(); ++i)
    {
        if (inputs[i].name == name)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int NodeDecl::OutputIndex(std::string_view name) const
{
    for (std::size_t i = 0; i < outputs.size(); ++i)
    {
        if (outputs[i].name == name)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool NodeDecl::HasWildcard() const
{
    for (const auto& p : inputs)
    {
        if (p.wildcard)
        {
            return true;
        }
    }
    for (const auto& p : outputs)
    {
        if (p.wildcard)
        {
            return true;
        }
    }
    return false;
}

const std::vector<NodeDecl>& NodeRegistry()
{
    static const std::vector<NodeDecl> nodes = BuildRegistry();
    return nodes;
}

const NodeDecl* FindNode(std::string_view type)
{
    static const std::unordered_map<std::string_view, const NodeDecl*> index = []
    {
        std::unordered_map<std::string_view, const NodeDecl*> m;
        for (const NodeDecl& d : NodeRegistry())
        {
            m.emplace(d.type, &d);
        }
        return m;
    }();
    const auto it = index.find(type);
    return it == index.end() ? nullptr : it->second;
}

namespace
{

Json PinJson(const PinDecl& p)
{
    Json j{{"name", p.name}, {"type", p.wildcard ? (p.type.list ? "list<T>" : "T") : TypeName(p.type)}};
    if (!p.description.empty())
    {
        j["description"] = p.description;
    }
    if (!p.defaultValue.is_null())
    {
        j["default"] = p.defaultValue;
    }
    if (p.optional)
    {
        j["optional"] = true;
    }
    if (!p.options.empty())
    {
        j["options"] = p.options;
    }
    return j;
}

} // namespace

Json RegistryJson()
{
    Json nodes = Json::array();
    for (const NodeDecl& d : NodeRegistry())
    {
        Json j{{"type", d.type},
               {"category", d.category},
               {"title", d.title},
               {"kind", KindName(d.kind)},
               {"description", d.description}};
        Json in = Json::array(), out = Json::array();
        for (const auto& p : d.inputs)
        {
            in.push_back(PinJson(p));
        }
        for (const auto& p : d.outputs)
        {
            out.push_back(PinJson(p));
        }
        j["inputs"] = std::move(in);
        j["outputs"] = std::move(out);
        if (d.HasWildcard())
        {
            Json allowed = Json::array();
            for (ValueType t : d.wildcardAllowed)
            {
                allowed.push_back(TypeName(t));
            }
            j["T"] = allowed.empty() ? Json("any") : allowed;
        }
        if (d.hookResult)
        {
            j["result"] = TypeName(*d.hookResult);
        }
        if (d.latent)
        {
            j["latent"] = true;
        }
        if (d.special == NodeSpecial::VARIABLE_GET || d.special == NodeSpecial::VARIABLE_SET)
        {
            j["settings"] = Json::array({Json{{"name", "variable"}, {"type", "string"}}});
        }
        nodes.push_back(std::move(j));
    }
    return Json{{"format", 1}, {"nodes", std::move(nodes)}};
}

} // namespace tg::script
