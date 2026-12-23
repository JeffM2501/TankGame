#include "script/Nodes.h"

#include <unordered_map>

namespace tg::script {

namespace {

using namespace types;

PinDecl pin(std::string name, ValueType type, std::string description = {})
{
    PinDecl p;
    p.name = std::move(name);
    p.type = type;
    p.description = std::move(description);
    return p;
}

// A wildcard pin: T, or list<T> with `list`.
PinDecl wild(std::string name, std::string description = {}, bool list = false)
{
    PinDecl p = pin(std::move(name), ValueType{BaseType::Bool, list}, std::move(description));
    p.wildcard = true;
    return p;
}

PinDecl execIn(std::string name = "exec")
{
    return pin(std::move(name), Exec);
}

PinDecl execOut(std::string name = "then", std::string description = {})
{
    return pin(std::move(name), Exec, std::move(description));
}

const std::vector<ValueType> kNumbers{Int, Float};
const std::vector<ValueType> kArithmetic{Int, Float, Vec3};
const std::vector<std::string> kPickupKinds{"armor", "ammo"};
const std::vector<std::string> kStats{"kills", "deaths", "captures"};

struct Builder {
    std::vector<NodeDecl>& out;

    void event(std::string type, std::string title, std::string description, std::vector<PinDecl> values)
    {
        NodeDecl d;
        d.type = std::move(type);
        d.category = "Events";
        d.title = std::move(title);
        d.description = std::move(description);
        d.kind = NodeKind::Event;
        d.outputs.push_back(execOut());
        for (auto& v : values)
            d.outputs.push_back(std::move(v));
        out.push_back(std::move(d));
    }

    void hook(std::string type, std::string title, std::string description, std::vector<PinDecl> values,
              ValueType result)
    {
        NodeDecl d;
        d.type = std::move(type);
        d.category = "Hooks";
        d.title = std::move(title);
        d.description = std::move(description);
        d.kind = NodeKind::Hook;
        d.hookResult = result;
        d.outputs.push_back(execOut());
        for (auto& v : values)
            d.outputs.push_back(std::move(v));
        out.push_back(std::move(d));
    }

    void action(std::string type, std::string category, std::string title, std::string description,
                std::vector<PinDecl> inputs, std::vector<PinDecl> outputs = {})
    {
        NodeDecl d;
        d.type = std::move(type);
        d.category = std::move(category);
        d.title = std::move(title);
        d.description = std::move(description);
        d.kind = NodeKind::Action;
        d.inputs.push_back(execIn());
        for (auto& p : inputs)
            d.inputs.push_back(std::move(p));
        d.outputs.push_back(execOut());
        for (auto& p : outputs)
            d.outputs.push_back(std::move(p));
        out.push_back(std::move(d));
    }

    NodeDecl& pure(std::string type, std::string category, std::string title, std::string description,
                   std::vector<PinDecl> inputs, std::vector<PinDecl> outputs, std::vector<ValueType> allowed = {})
    {
        NodeDecl d;
        d.type = std::move(type);
        d.category = std::move(category);
        d.title = std::move(title);
        d.description = std::move(description);
        d.kind = NodeKind::Pure;
        d.inputs = std::move(inputs);
        d.outputs = std::move(outputs);
        d.wildcardAllowed = std::move(allowed);
        out.push_back(std::move(d));
        return out.back();
    }

    NodeDecl& raw(NodeDecl d)
    {
        out.push_back(std::move(d));
        return out.back();
    }
};

std::vector<NodeDecl> buildRegistry()
{
    std::vector<NodeDecl> nodes;
    Builder b{nodes};

    // --- Events -------------------------------------------------------------
    b.event("event.match_started", "Match started", "A match begins (also the first one after the room opens).", {});
    b.event("event.match_ended", "Match ended", "The match ended and intermission begins.",
            {pin("winner_team", Team, "The winning team, or -1 (none or a tie)"),
             pin("winner_tank", Tank, "The winning tank in free-for-all, or none")});
    b.event("event.time_limit", "Time limit reached",
            "The match clock reached the room's time limit. Raised again every tick while the match goes on "
            "past it (overtime). Nothing happens unless a script ends the match.", {});
    b.event("event.tick", "Every tick", "Runs every simulation tick (60 a second). Keep it cheap.",
            {pin("dt", Float, "Seconds since the last tick")});
    b.event("event.timer", "Timer fired", "A timer started with timer.start ran out.",
            {pin("name", String, "The timer's name")});
    b.event("event.player_joined", "Player joined", "A player or bot joined the room.",
            {pin("tank", Tank, "Their tank")});
    b.event("event.player_left", "Player left", "A player or bot is leaving the room (their tank still exists).",
            {pin("tank", Tank, "Their tank")});
    b.event("event.tank_spawned", "Tank spawned", "A tank (re)spawned.", {pin("tank", Tank)});
    b.event("event.tank_damaged", "Tank damaged", "A tank took damage (after hooks).",
            {pin("victim", Tank), pin("attacker", Tank, "Who did it, or none"),
             pin("amount", Float, "Hit points lost")});
    b.event("event.tank_destroyed", "Tank destroyed", "A tank was destroyed.",
            {pin("victim", Tank), pin("killer", Tank, "Who did it, or none (or the victim itself)")});
    b.event("event.pickup_collected", "Pickup collected", "A tank collected a pickup.",
            {pin("tank", Tank), pin("kind", String, "\"armor\" or \"ammo\"")});
    b.event("event.flag_touched", "Flag touched", "A live tank is touching a flag (home, dropped or carried by "
            "someone else). Raised every tick while they touch.",
            {pin("tank", Tank), pin("flag", Flag)});
    b.event("event.flag_base_touched", "Flag base touched", "A live tank is on a team's flag base. Raised every "
            "tick while it is there.",
            {pin("tank", Tank), pin("team", Team, "Whose base")});
    b.event("event.trigger_entered", "Trigger entered", "A tank entered a map trigger zone.",
            {pin("tank", Tank), pin("trigger", Entity, "The trigger's map entity")});
    b.event("event.trigger_left", "Trigger left", "A tank left a map trigger zone (or died in it).",
            {pin("tank", Tank), pin("trigger", Entity)});

    // --- Hooks --------------------------------------------------------------
    b.hook("hook.damage", "Damage", "About to damage a tank: answer the hit points it loses (0 cancels).",
           {pin("victim", Tank), pin("attacker", Tank, "Who did it, or none"),
            pin("amount", Float, "The damage the weapon does")},
           Float);
    b.hook("hook.allow_pickup", "Allow pickup", "A tank is about to collect a pickup: answer whether it may.",
           {pin("tank", Tank), pin("kind", String, "\"armor\" or \"ammo\"")}, Bool);
    b.hook("hook.allow_loadout", "Allow loadout change", "A tank asks to change its loadout: answer whether it may.",
           {pin("tank", Tank)}, Bool);
    b.hook("hook.allow_match_end", "Allow match end", "A script ended the match: answer whether it ends now "
           "(false plays on; the script that ended it can end it again later).",
           {pin("winner_team", Team, "-1 for none"), pin("winner_tank", Tank, "Free-for-all winner, or none"),
            pin("time_up", Bool, "Whether the clock has reached the time limit")},
           Bool);
    {
        NodeDecl d;
        d.type = "hook.return";
        d.category = "Hooks";
        d.title = "Return";
        d.description = "Answers the hook this chain belongs to. The chain stops here.";
        d.kind = NodeKind::Action;
        d.special = NodeSpecial::HookReturn;
        d.inputs = {execIn(), wild("value", "The answer")};
        b.raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "hook.call_previous";
        d.category = "Hooks";
        d.title = "Call previous";
        d.description = "Asks the script this hook handler replaced (the stock rule, or the engine's default) for "
                        "its answer, so an override can adjust it.";
        d.kind = NodeKind::Action;
        d.special = NodeSpecial::CallPrevious;
        d.inputs = {execIn()};
        d.outputs = {execOut(), wild("result", "The previous handler's answer")};
        b.raw(std::move(d));
    }

    // --- Flow ---------------------------------------------------------------
    {
        NodeDecl d;
        d.type = "flow.branch";
        d.category = "Flow";
        d.title = "Branch";
        d.description = "Runs \"true\" or \"false\" depending on the condition.";
        d.kind = NodeKind::Flow;
        d.inputs = {execIn(), pin("condition", Bool)};
        d.outputs = {execOut("true"), execOut("false")};
        b.raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "flow.sequence";
        d.category = "Flow";
        d.title = "Sequence";
        d.description = "Runs each connected output in turn, then1 first.";
        d.kind = NodeKind::Flow;
        d.inputs = {execIn()};
        for (int i = 1; i <= 6; ++i)
            d.outputs.push_back(execOut("then" + std::to_string(i)));
        b.raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "flow.for_each";
        d.category = "Flow";
        d.title = "For each";
        d.description = "Runs \"body\" once per item in the list, then \"completed\".";
        d.kind = NodeKind::Flow;
        d.inputs = {execIn(), wild("list", "The items", true)};
        d.outputs = {execOut("body", "Once per item"), wild("item", "The current item"),
                     pin("index", Int, "The current item's position, from 0"),
                     execOut("completed", "After the last item")};
        b.raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "flow.delay";
        d.category = "Flow";
        d.title = "Delay";
        d.description = "Continues after some seconds (event values are kept). A chain may loop back through a "
                        "delay.";
        d.kind = NodeKind::Flow;
        d.latent = true;
        d.inputs = {execIn(), pin("seconds", Float).def(1.0)};
        d.outputs = {execOut()};
        b.raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "flow.gate";
        d.category = "Flow";
        d.title = "Gate";
        d.description = "\"enter\" continues to \"exit\" only while the gate is open; \"open\", \"close\" and "
                        "\"toggle\" change it. Each gate node keeps its own state for the match.";
        d.kind = NodeKind::Flow;
        d.inputs = {execIn("enter"), execIn("open"), execIn("close"), execIn("toggle"),
                    pin("start_open", Bool).def(true)};
        d.outputs = {execOut("exit")};
        b.raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "flow.do_once";
        d.category = "Flow";
        d.title = "Do once";
        d.description = "Continues the first time only, until \"reset\" (or the next match).";
        d.kind = NodeKind::Flow;
        d.inputs = {execIn(), execIn("reset")};
        d.outputs = {execOut()};
        b.raw(std::move(d));
    }

    // --- Variables ----------------------------------------------------------
    {
        NodeDecl d;
        d.type = "var.get";
        d.category = "Variables";
        d.title = "Get variable";
        d.description = "Reads a variable (setting \"variable\"). Per-tank variables need the tank.";
        d.kind = NodeKind::Pure;
        d.special = NodeSpecial::VariableGet;
        d.inputs = {pin("tank", Tank, "Whose value (per-tank variables only)").opt()};
        d.outputs = {wild("value")};
        b.raw(std::move(d));
    }
    {
        NodeDecl d;
        d.type = "var.set";
        d.category = "Variables";
        d.title = "Set variable";
        d.description = "Writes a variable (setting \"variable\"). Per-tank variables need the tank.";
        d.kind = NodeKind::Action;
        d.special = NodeSpecial::VariableSet;
        d.inputs = {execIn(), pin("tank", Tank, "Whose value (per-tank variables only)").opt(), wild("value")};
        d.outputs = {execOut(), wild("value", "The value written")};
        b.raw(std::move(d));
    }

    // --- Maths and logic ----------------------------------------------------
    b.pure("math.add", "Maths", "Add", "a + b", {wild("a"), wild("b")}, {wild("result")}, kArithmetic);
    b.pure("math.subtract", "Maths", "Subtract", "a - b", {wild("a"), wild("b")}, {wild("result")}, kArithmetic);
    b.pure("math.multiply", "Maths", "Multiply", "a * b", {wild("a"), wild("b")}, {wild("result")}, kNumbers);
    b.pure("math.divide", "Maths", "Divide", "a / b (whole numbers round toward zero; dividing by 0 gives 0)",
           {wild("a"), wild("b")}, {wild("result")}, kNumbers);
    b.pure("math.modulo", "Maths", "Remainder", "The remainder of a / b (0 when b is 0)",
           {pin("a", Int), pin("b", Int)}, {pin("result", Int)});
    b.pure("math.negate", "Maths", "Negate", "-value", {wild("value")}, {wild("result")}, kArithmetic);
    b.pure("math.abs", "Maths", "Absolute", "|value|", {wild("value")}, {wild("result")}, kNumbers);
    b.pure("math.min", "Maths", "Minimum", "The smaller of a and b", {wild("a"), wild("b")}, {wild("result")},
           kNumbers);
    b.pure("math.max", "Maths", "Maximum", "The larger of a and b", {wild("a"), wild("b")}, {wild("result")},
           kNumbers);
    b.pure("math.clamp", "Maths", "Clamp", "value kept between low and high",
           {wild("value"), wild("low"), wild("high")}, {wild("result")}, kNumbers);
    b.pure("math.scale", "Maths", "Scale vector", "vector * factor", {pin("vector", Vec3), pin("factor", Float)},
           {pin("result", Vec3)});
    b.pure("math.distance", "Maths", "Distance", "Metres between two points", {pin("a", Vec3), pin("b", Vec3)},
           {pin("result", Float)});
    b.pure("math.random_float", "Maths", "Random number", "A random number from min up to max",
           {pin("min", Float).def(0.0), pin("max", Float).def(1.0)}, {pin("result", Float)});
    b.pure("math.random_int", "Maths", "Random whole number", "A random whole number from min to max, inclusive",
           {pin("min", Int).def(0), pin("max", Int).def(1)}, {pin("result", Int)});
    b.pure("math.to_float", "Maths", "To number", "A whole number as a number", {pin("value", Int)},
           {pin("result", Float)});
    b.pure("math.round", "Maths", "Round", "A number rounded to a whole number",
           {pin("value", Float), pin("mode", String).def("nearest").oneOf({"nearest", "down", "up", "toward_zero"})},
           {pin("result", Int)});

    b.pure("vec.make", "Vectors", "Make vector", "A vector from x, y and z",
           {pin("x", Float).def(0.0), pin("y", Float).def(0.0), pin("z", Float).def(0.0)}, {pin("result", Vec3)});
    b.pure("vec.split", "Vectors", "Split vector", "A vector's x, y and z", {pin("vector", Vec3)},
           {pin("x", Float), pin("y", Float), pin("z", Float)});

    b.pure("compare.equal", "Compare", "Equal", "a == b", {wild("a"), wild("b")}, {pin("result", Bool)});
    b.pure("compare.not_equal", "Compare", "Not equal", "a != b", {wild("a"), wild("b")}, {pin("result", Bool)});
    b.pure("compare.less", "Compare", "Less", "a < b", {wild("a"), wild("b")}, {pin("result", Bool)}, kNumbers);
    b.pure("compare.less_equal", "Compare", "Less or equal", "a <= b", {wild("a"), wild("b")}, {pin("result", Bool)},
           kNumbers);
    b.pure("compare.greater", "Compare", "Greater", "a > b", {wild("a"), wild("b")}, {pin("result", Bool)}, kNumbers);
    b.pure("compare.greater_equal", "Compare", "Greater or equal", "a >= b", {wild("a"), wild("b")},
           {pin("result", Bool)}, kNumbers);

    b.pure("logic.and", "Logic", "And", "a and b", {pin("a", Bool), pin("b", Bool)}, {pin("result", Bool)});
    b.pure("logic.or", "Logic", "Or", "a or b", {pin("a", Bool), pin("b", Bool)}, {pin("result", Bool)});
    b.pure("logic.not", "Logic", "Not", "not value", {pin("value", Bool)}, {pin("result", Bool)});
    b.pure("logic.select", "Logic", "Select", "a if the condition holds, else b",
           {pin("condition", Bool), wild("a"), wild("b")}, {wild("result")});

    b.pure("text.join", "Text", "Join text", "a followed by b", {pin("a", String).def(""), pin("b", String).def("")},
           {pin("result", String)});
    b.pure("text.from", "Text", "To text", "A value as text (a tank gives its name, a team its colour)",
           {wild("value")}, {pin("result", String)});

    b.pure("list.length", "Lists", "Length", "How many items", {wild("list", "", true)}, {pin("result", Int)});
    b.pure("list.get", "Lists", "Get item", "The item at a position (from 0); out of range gives none or zero",
           {wild("list", "", true), pin("index", Int)}, {wild("result")});
    b.pure("list.contains", "Lists", "Contains", "Whether the list holds the item",
           {wild("list", "", true), wild("item")}, {pin("result", Bool)});
    b.pure("list.random", "Lists", "Random item", "A random item (none or zero if the list is empty)",
           {wild("list", "", true)}, {wild("result")});

    // --- Game queries -------------------------------------------------------
    b.pure("tank.is_valid", "Tanks", "Is a tank", "Whether the handle names a tank still in the room",
           {pin("tank", Tank)}, {pin("result", Bool)});
    b.pure("tank.alive", "Tanks", "Is alive", "Whether the tank is alive", {pin("tank", Tank)},
           {pin("result", Bool)});
    b.pure("tank.team", "Tanks", "Team", "The tank's team (-1 in free-for-all)", {pin("tank", Tank)},
           {pin("result", Team)});
    b.pure("tank.name", "Tanks", "Name", "The player's name", {pin("tank", Tank)}, {pin("result", String)});
    b.pure("tank.position", "Tanks", "Position", "Where the tank is", {pin("tank", Tank)}, {pin("result", Vec3)});
    b.pure("tank.health", "Tanks", "Hit points", "The tank's hit points, and its maximum", {pin("tank", Tank)},
           {pin("result", Float), pin("max", Float)});
    b.pure("tank.score", "Tanks", "Score", "The tank's personal score", {pin("tank", Tank)}, {pin("result", Int)});
    b.pure("tank.stat", "Tanks", "Stat", "A scoreboard count",
           {pin("tank", Tank), pin("stat", String).def("kills").oneOf(kStats)}, {pin("result", Int)});
    b.pure("tank.carried_flag", "Tanks", "Carried flag", "The flag the tank carries, or none", {pin("tank", Tank)},
           {pin("result", Flag), pin("carrying", Bool)});
    b.pure("tank.is_bot", "Tanks", "Is a bot", "Whether a bot drives the tank", {pin("tank", Tank)},
           {pin("result", Bool)});
    b.pure("tank.is_enemy", "Tanks", "Are enemies", "Whether two tanks are on opposing sides (in free-for-all, any "
           "two different tanks)",
           {pin("a", Tank), pin("b", Tank)}, {pin("result", Bool)});
    b.pure("tank.in_trigger", "Tanks", "In trigger", "Whether the tank is inside a trigger zone",
           {pin("tank", Tank), pin("trigger", Entity)}, {pin("result", Bool)});
    b.pure("tanks.all", "Tanks", "All tanks", "Every tank in the room", {}, {pin("result", listOf(Tank))});
    b.pure("tanks.on_team", "Tanks", "Team's tanks", "The tanks on a team", {pin("team", Team)},
           {pin("result", listOf(Tank))});
    b.pure("tanks.none", "Tanks", "No tank", "The empty tank handle", {}, {pin("result", Tank)});

    b.pure("team.score", "Teams", "Team score", "A team's score", {pin("team", Team)}, {pin("result", Int)});
    b.pure("team.count", "Teams", "Team count", "How many teams the room has (1 in free-for-all)", {},
           {pin("result", Int)});
    b.pure("team.all", "Teams", "All teams", "Every team in the room (empty in free-for-all)", {},
           {pin("result", listOf(Team))});

    b.pure("flag.of_team", "Flags", "Team's flag", "A team's flag, or none", {pin("team", Team)},
           {pin("result", Flag)});
    b.pure("flags.all", "Flags", "All flags", "Every flag on the map", {}, {pin("result", listOf(Flag))});
    b.pure("flag.team", "Flags", "Flag's team", "Whose flag it is", {pin("flag", Flag)}, {pin("result", Team)});
    b.pure("flag.state", "Flags", "Flag state", "Where the flag is",
           {pin("flag", Flag)},
           {pin("at_home", Bool), pin("carried", Bool), pin("dropped", Bool),
            pin("carrier", Tank, "Who carries it, or none"),
            pin("dropped_for", Float, "Seconds since it was dropped (0 unless dropped)")});
    b.pure("flag.position", "Flags", "Flag position", "Where the flag is now, and its base",
           {pin("flag", Flag)}, {pin("result", Vec3), pin("home", Vec3)});

    b.pure("match.clock", "Match", "Match clock", "Seconds played and the room's limits", {},
           {pin("elapsed", Float), pin("time_limit", Float, "0 for none"), pin("score_limit", Int, "0 for none")});
    b.pure("match.mode", "Match", "Mode", "The room's mode: \"ffa\", \"tdm\" or \"ctf\"", {},
           {pin("result", String)});
    b.pure("match.playing", "Match", "Playing", "Whether a match is on (not intermission)", {},
           {pin("result", Bool)});
    b.pure("match.friendly_fire", "Match", "Friendly fire", "Whether the room allows friendly fire", {},
           {pin("result", Bool)});

    b.pure("entity.position", "Map", "Entity position", "Where a map entity is (a mover: where it is now)",
           {pin("entity", Entity)}, {pin("result", Vec3)});
    b.pure("entity.name", "Map", "Entity name", "A map entity's name", {pin("entity", Entity)},
           {pin("result", String)});

    // --- Game actions -------------------------------------------------------
    b.action("score.add_tank", "Score", "Add tank score", "Adds to a tank's personal score",
             {pin("tank", Tank), pin("amount", Int).def(1)});
    b.action("score.add_stat", "Score", "Add to stat", "Adds to a scoreboard count",
             {pin("tank", Tank), pin("stat", String).def("kills").oneOf(kStats), pin("amount", Int).def(1)});
    b.action("score.add_team", "Score", "Add team score", "Adds to a team's score",
             {pin("team", Team), pin("amount", Int).def(1)});
    b.action("score.set_team", "Score", "Set team score", "Sets a team's score", {pin("team", Team), pin("value", Int)});
    b.action("match.end", "Match", "End match", "Ends the match now; intermission follows",
             {pin("winner_team", Team, "-1 for none").def(-1), pin("winner_tank", Tank, "Free-for-all winner").opt()});

    b.action("message.tank", "Messages", "Message player", "Shows a message on one player's screen",
             {pin("tank", Tank), pin("text", String)});
    b.action("message.team", "Messages", "Message team", "Shows a message to a team", {pin("team", Team),
             pin("text", String)});
    b.action("message.all", "Messages", "Message everyone", "Shows a message to everyone in the room",
             {pin("text", String)});
    b.action("debug.log", "Messages", "Log", "Writes a line to the server log (not shown to players)",
             {pin("text", String)});

    b.action("flag.attach", "Flags", "Give flag", "The tank picks up and carries the flag",
             {pin("flag", Flag), pin("tank", Tank)});
    b.action("flag.drop", "Flags", "Drop flag", "The flag is dropped where it is now (or at a position)",
             {pin("flag", Flag), pin("position", Vec3, "Where; unset: where the flag is").opt(),
              pin("return_after", Float, "Seconds players see counting down until it goes home (the script "
                                         "sends it); unset: no countdown").opt()});
    b.action("flag.send_home", "Flags", "Send flag home", "The flag goes back to its base",
             {pin("flag", Flag), pin("by", Tank, "Who returned it, or none").opt()});
    b.action("flag.captured", "Flags", "Announce capture", "Tells players the flag was captured (sounds, feed) "
             "and sends it home; scoring is up to the script",
             {pin("flag", Flag), pin("by", Tank)});

    b.action("mover.start", "Map", "Start mover", "Starts a triggered mover (as a trigger would)",
             {pin("mover", Entity)});
    b.action("mover.stop", "Map", "Stop mover", "Sends a triggered mover back to its start",
             {pin("mover", Entity)});
    b.action("pickup.spawn", "Map", "Spawn pickup", "Drops a pickup at a position",
             {pin("kind", String).def("armor").oneOf(kPickupKinds), pin("position", Vec3)});

    b.action("tank.heal", "Tanks", "Heal", "Restores hit points (up to the maximum)",
             {pin("tank", Tank), pin("amount", Float)});
    b.action("tank.damage", "Tanks", "Damage", "Damages a tank as if hit (hooks apply)",
             {pin("tank", Tank), pin("amount", Float), pin("attacker", Tank).opt()});
    b.action("tank.destroy", "Tanks", "Destroy", "Destroys a tank", {pin("tank", Tank), pin("attacker", Tank).opt()});
    b.action("tank.give_ammo", "Tanks", "Give ammo", "Refills a share of each special weapon's ammo",
             {pin("tank", Tank), pin("fraction", Float).def(0.5)});

    b.action("timer.start", "Timers", "Start timer", "Raises event.timer with this name after some seconds "
             "(restarts a timer of the same name)",
             {pin("name", String), pin("seconds", Float).def(1.0), pin("repeat", Bool).def(false)});
    b.action("timer.stop", "Timers", "Stop timer", "Cancels a timer", {pin("name", String)});

    return nodes;
}

} // namespace

const char* kindName(NodeKind kind)
{
    switch (kind) {
    case NodeKind::Event: return "event";
    case NodeKind::Hook: return "hook";
    case NodeKind::Action: return "action";
    case NodeKind::Flow: return "flow";
    case NodeKind::Pure: return "pure";
    }
    return "?";
}

int NodeDecl::inputIndex(std::string_view name) const
{
    for (std::size_t i = 0; i < inputs.size(); ++i)
        if (inputs[i].name == name)
            return static_cast<int>(i);
    return -1;
}

int NodeDecl::outputIndex(std::string_view name) const
{
    for (std::size_t i = 0; i < outputs.size(); ++i)
        if (outputs[i].name == name)
            return static_cast<int>(i);
    return -1;
}

bool NodeDecl::hasWildcard() const
{
    for (const auto& p : inputs)
        if (p.wildcard)
            return true;
    for (const auto& p : outputs)
        if (p.wildcard)
            return true;
    return false;
}

const std::vector<NodeDecl>& nodeRegistry()
{
    static const std::vector<NodeDecl> nodes = buildRegistry();
    return nodes;
}

const NodeDecl* findNode(std::string_view type)
{
    static const std::unordered_map<std::string_view, const NodeDecl*> index = [] {
        std::unordered_map<std::string_view, const NodeDecl*> m;
        for (const NodeDecl& d : nodeRegistry())
            m.emplace(d.type, &d);
        return m;
    }();
    const auto it = index.find(type);
    return it == index.end() ? nullptr : it->second;
}

namespace {

Json pinJson(const PinDecl& p)
{
    Json j{{"name", p.name}, {"type", p.wildcard ? (p.type.list ? "list<T>" : "T") : typeName(p.type)}};
    if (!p.description.empty())
        j["description"] = p.description;
    if (!p.defaultValue.is_null())
        j["default"] = p.defaultValue;
    if (p.optional)
        j["optional"] = true;
    if (!p.options.empty())
        j["options"] = p.options;
    return j;
}

} // namespace

Json registryJson()
{
    Json nodes = Json::array();
    for (const NodeDecl& d : nodeRegistry()) {
        Json j{{"type", d.type}, {"category", d.category}, {"title", d.title}, {"kind", kindName(d.kind)},
               {"description", d.description}};
        Json in = Json::array(), out = Json::array();
        for (const auto& p : d.inputs)
            in.push_back(pinJson(p));
        for (const auto& p : d.outputs)
            out.push_back(pinJson(p));
        j["inputs"] = std::move(in);
        j["outputs"] = std::move(out);
        if (d.hasWildcard()) {
            Json allowed = Json::array();
            for (ValueType t : d.wildcardAllowed)
                allowed.push_back(typeName(t));
            j["T"] = allowed.empty() ? Json("any") : allowed;
        }
        if (d.hookResult)
            j["result"] = typeName(*d.hookResult);
        if (d.latent)
            j["latent"] = true;
        if (d.special == NodeSpecial::VariableGet || d.special == NodeSpecial::VariableSet)
            j["settings"] = Json::array({Json{{"name", "variable"}, {"type", "string"}}});
        nodes.push_back(std::move(j));
    }
    return Json{{"format", 1}, {"nodes", std::move(nodes)}};
}

} // namespace tg::script
