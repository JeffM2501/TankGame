// Script compiler and VM (Phase 7 milestone 2): running events against a
// fake game host, maths and logic, flow (sequence, branch, for-each, gate,
// do-once), variables, delays and timers, layers and hooks with
// call_previous, budgets, nesting limits, determinism, and damaged scripts.

#include "core/Json.h"
#include "core/Paths.h"
#include "script/Program.h"
#include "script/Runtime.h"

#include <doctest/doctest.h>

#include <map>
#include <set>

using namespace tg;
using namespace tg::script;

namespace {

using Inputs = std::map<std::string, Json>;

Json node(const std::string& id, const std::string& type, Inputs inputs = {}, const std::string& variable = {})
{
    Json n{{"id", id}, {"type", type}};
    if (!inputs.empty())
        n["inputs"] = Json(inputs);
    if (!variable.empty())
        n["settings"] = Json::object({{"variable", variable}});
    return n;
}

Json wire(const std::string& from, const std::string& to)
{
    return {{"from", from}, {"to", to}};
}

Json var(const std::string& name, const std::string& type, const std::string& scope = "room", Json initial = nullptr)
{
    Json v{{"name", name}, {"type", type}, {"scope", scope}};
    if (!initial.is_null())
        v["default"] = initial;
    return v;
}

Json graph(Json nodes, Json links, Json variables = Json::array(), const std::string& name = "test")
{
    return {{"format", 1}, {"name", name}, {"variables", variables}, {"nodes", nodes}, {"links", links}};
}

std::shared_ptr<const Program> build(const Json& g, const CompileOptions& options = {})
{
    const CheckResult checked = checkGraph(g);
    std::string text;
    for (const auto& d : checked.diagnostics)
        text += d.text() + "\n";
    REQUIRE_MESSAGE(checked.ok(), text);
    CompileResult r = compile(checked, options);
    for (const auto& d : r.diagnostics)
        text += d.text() + "\n";
    REQUIRE_MESSAGE(r.program, text);
    return std::make_shared<const Program>(std::move(*r.program));
}

// A game with tanks 1..tankCount: tank n is called "T<n>", on team n % 2.
struct FakeHost : Host {
    struct Call {
        std::string type;
        std::vector<Value> in;
    };
    std::vector<Call> calls;
    std::vector<std::string> logs;
    std::uint32_t seed = 1;
    int tankCount = 3;
    Runtime* runtime = nullptr; // for actions that raise events
    float defaultDamage = -1.0f;

    void call(const NodeDecl& node, const Value* in, Value* out, std::uint32_t) override
    {
        std::size_t inputs = 0;
        for (const auto& p : node.inputs)
            inputs += p.type.isExec() ? 0 : 1;
        calls.push_back({node.type, std::vector<Value>(in, in + inputs)});
        const std::string& t = node.type;
        if (t == "tanks.all") {
            std::vector<Value> tanks;
            for (int i = 1; i <= tankCount; ++i)
                tanks.push_back(Value::tank(static_cast<std::uint32_t>(i)));
            out[0] = Value::items(std::move(tanks));
        } else if (t == "tank.name") {
            out[0] = Value::text("T" + std::to_string(in[0].i));
        } else if (t == "tank.team") {
            out[0] = Value::team(in[0].i % 2);
        } else if (t == "tank.is_enemy") {
            out[0] = Value::boolean(in[0].i != 0 && in[1].i != 0 && in[0].i != in[1].i);
        } else if (t == "tank.damage" && runtime) {
            // As the game will: damaging a tank raises the damaged event.
            runtime->raise("event.tank_damaged", {in[0], in[2], in[1]});
        }
    }
    std::uint32_t random() override
    {
        seed = seed * 1664525u + 1013904223u;
        return seed;
    }
    Value hookDefault(std::string_view hook, const std::vector<Value>& args) override
    {
        if (hook == "hook.damage")
            return defaultDamage >= 0.0f ? Value::number(defaultDamage) : args[2];
        return Value::boolean(true);
    }
    void log(const std::string&, const std::string& text) override { logs.push_back(text); }

    std::vector<const Call*> callsOf(const std::string& type) const
    {
        std::vector<const Call*> r;
        for (const auto& c : calls)
            if (c.type == type)
                r.push_back(&c);
        return r;
    }
};

} // namespace

TEST_CASE("The kill streak example runs")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    CompileResult r = compileFile(scriptPath(*dir, "examples/kill_streak"));
    REQUIRE(r.program);
    FakeHost host;
    Runtime rt(host);
    rt.add(std::make_shared<const Program>(std::move(*r.program)));
    std::vector<ScriptError> errors;
    rt.onError = [&](const ScriptError& e) { errors.push_back(e); };

    auto kill = [&](std::uint32_t victim, std::uint32_t killer) {
        rt.beginTick();
        rt.raise("event.tank_destroyed", {Value::tank(victim), Value::tank(killer)});
    };
    kill(2, 1);
    kill(3, 1);
    CHECK(rt.variable(0, "streak", 1).i == 2);
    CHECK(host.callsOf("message.all").empty());
    kill(2, 1); // the third: announced, a bonus point
    CHECK(rt.variable(0, "streak", 1).i == 3);
    REQUIRE(host.callsOf("message.all").size() == 1);
    CHECK(host.callsOf("message.all")[0]->in[0].str() == "T1 is on a kill streak!");
    REQUIRE(host.callsOf("score.add_tank").size() == 1);
    CHECK(host.callsOf("score.add_tank")[0]->in[0].tankId() == 1);
    CHECK(host.callsOf("score.add_tank")[0]->in[1].i == 1);
    kill(2, 1);
    CHECK(host.callsOf("message.all").size() == 2);

    // Dying resets the streak; suicides and no-killer deaths count for nobody.
    kill(1, 2);
    CHECK(rt.variable(0, "streak", 1).i == 0);
    CHECK(rt.variable(0, "streak", 2).i == 1);
    kill(3, 3);
    kill(3, 0);
    CHECK(rt.variable(0, "streak", 3).i == 0);
    CHECK(rt.variable(0, "streak", 0).i == 0);
    CHECK(errors.empty());

    rt.forgetTank(2);
    CHECK(rt.variable(0, "streak", 2).i == 0);
    rt.resetMatch();
    CHECK(rt.variable(0, "streak", 1).i == 0);
}

TEST_CASE("Script maths, logic, text and lists")
{
    // Each result goes into a room variable through a chain of var.set nodes.
    Json nodes = Json::array({node("tick", "event.tick"), node("seq", "flow.sequence")});
    Json links = Json::array({wire("tick.then", "seq.exec")});
    Json vars = Json::array();
    int step = 0;
    std::string last = "seq.then1";
    auto store = [&](const std::string& name, const std::string& type, const std::string& from) {
        vars.push_back(var(name, type));
        const std::string id = "set_" + name;
        nodes.push_back(node(id, "var.set", {}, name));
        links.push_back(wire(last, id + ".exec"));
        links.push_back(wire(from, id + ".value"));
        last = id + ".then";
        ++step;
    };
    auto pure = [&](const std::string& id, const std::string& type, Inputs inputs = {}) {
        nodes.push_back(node(id, type, std::move(inputs)));
    };

    pure("wrap", "math.add", {{"a", 2147483647}, {"b", 1}});
    store("wrapped", "int", "wrap.result");
    pure("div0", "math.divide", {{"a", 7}, {"b", 0}});
    store("divZero", "int", "div0.result");
    pure("idiv", "math.divide", {{"a", -7}, {"b", 2}});
    store("intDiv", "int", "idiv.result");
    pure("mod", "math.modulo", {{"a", 17}, {"b", 5}});
    store("mod", "int", "mod.result");
    pure("half", "math.multiply");
    links.push_back(wire("mod.result", "half.a")); // an int and a float meet: T is float
    links.push_back(wire("tick.dt", "half.b"));
    store("half", "float", "half.result");
    pure("clamped", "math.clamp", {{"value", 15}, {"low", 0}, {"high", 10}});
    store("clamped", "int", "clamped.result");
    for (const char* mode : {"nearest", "down", "up", "toward_zero"}) {
        const std::string id = std::string("round_") + mode;
        pure(id, "math.round", {{"value", -2.5}, {"mode", mode}});
        store(id, "int", id + ".result");
    }
    pure("vec", "vec.make", {{"x", 1}, {"y", 2}, {"z", 3}});
    pure("dist", "math.distance", {{"b", Json::array({4, 6, 3})}});
    links.push_back(wire("vec.result", "dist.a"));
    store("distance", "float", "dist.result");
    pure("split", "vec.split");
    links.push_back(wire("vec.result", "split.vector"));
    store("y", "float", "split.y");
    pure("less", "compare.less", {{"a", 2}, {"b", 3}});
    pure("eq", "compare.equal", {{"a", "x"}, {"b", "x"}});
    pure("both", "logic.and");
    links.push_back(wire("less.result", "both.a"));
    links.push_back(wire("eq.result", "both.b"));
    store("both", "bool", "both.result");
    pure("pick", "logic.select", {{"a", "yes"}, {"b", "no"}});
    links.push_back(wire("both.result", "pick.condition"));
    pure("vtext", "text.from");
    links.push_back(wire("vec.result", "vtext.value"));
    pure("join", "text.join");
    links.push_back(wire("pick.result", "join.a"));
    links.push_back(wire("vtext.result", "join.b"));
    store("text", "string", "join.result");
    pure("all", "tanks.all");
    pure("count", "list.length");
    links.push_back(wire("all.result", "count.list"));
    store("count", "int", "count.result");
    pure("second", "list.get", {{"index", 1}});
    links.push_back(wire("all.result", "second.list"));
    pure("name", "tank.name");
    links.push_back(wire("second.result", "name.tank"));
    store("secondName", "string", "name.result");
    pure("outside", "list.get", {{"index", 9}});
    links.push_back(wire("all.result", "outside.list"));
    pure("valid", "compare.equal");
    pure("none", "tanks.none");
    links.push_back(wire("outside.result", "valid.a"));
    links.push_back(wire("none.result", "valid.b"));
    store("outsideIsNone", "bool", "valid.result");
    pure("has", "list.contains");
    links.push_back(wire("all.result", "has.list"));
    links.push_back(wire("second.result", "has.item"));
    store("contains", "bool", "has.result");
    pure("dice", "math.random_int", {{"min", 6}, {"max", 1}});
    store("dice", "int", "dice.result");
    pure("dtNeg", "math.negate");
    links.push_back(wire("tick.dt", "dtNeg.value"));
    store("negDt", "float", "dtNeg.result");

    const auto program = build(graph(nodes, links, vars));
    FakeHost host;
    Runtime rt(host);
    rt.add(program);
    rt.beginTick();
    rt.raise("event.tick", {Value::number(0.25f)});
    auto v = [&](const char* name) { return rt.variable(0, name); };
    CHECK(v("wrapped").i == -2147483647 - 1);
    CHECK(v("divZero").i == 0);
    CHECK(v("intDiv").i == -3);
    CHECK(v("mod").i == 2);
    CHECK(v("half").f == doctest::Approx(0.5f));
    CHECK(v("clamped").i == 10);
    CHECK(v("round_nearest").i == -3);
    CHECK(v("round_down").i == -3);
    CHECK(v("round_up").i == -2);
    CHECK(v("round_toward_zero").i == -2);
    CHECK(v("distance").f == doctest::Approx(5.0f));
    CHECK(v("y").f == 2.0f);
    CHECK(v("both").asBool());
    CHECK(v("text").str() == "yes(1, 2, 3)");
    CHECK(v("count").i == 3);
    CHECK(v("secondName").str() == "T2");
    CHECK(v("outsideIsNone").asBool());
    CHECK(v("contains").asBool());
    CHECK(v("dice").i >= 1);
    CHECK(v("dice").i <= 6);
    CHECK(v("negDt").f == -0.25f);
    CHECK(rt.errorCount() == 0);
}

TEST_CASE("Script flow: sequence, branch, for-each, gate and do-once")
{
    // On a timer: log "a"; for each tank, log its name if on team 1; then "end".
    const Json g = graph(
        Json::array({node("t", "event.timer"), node("seq", "flow.sequence"), node("a", "debug.log", {{"text", "a"}}),
                     node("all", "tanks.all"), node("each", "flow.for_each"), node("team", "tank.team"),
                     node("one", "compare.equal", {{"b", 1}}), node("br", "flow.branch"), node("name", "tank.name"),
                     node("say", "debug.log"), node("end", "debug.log", {{"text", "end"}}),
                     node("count", "var.get", {}, "loops"), node("plus", "math.add", {{"b", 1}}),
                     node("store", "var.set", {}, "loops"),
                     // A gate and a do-once, worked by other events.
                     node("start", "event.match_started"), node("gate", "flow.gate", {{"start_open", false}}),
                     node("through", "debug.log", {{"text", "through the gate"}}),
                     node("spawn", "event.tank_spawned"), node("once", "flow.do_once"),
                     node("first", "debug.log", {{"text", "first spawn"}}), node("left", "event.player_left"),
                     node("opener", "flow.sequence")}),
        Json::array({wire("t.then", "seq.exec"), wire("seq.then1", "a.exec"), wire("seq.then2", "each.exec"),
                     wire("seq.then3", "end.exec"), wire("all.result", "each.list"), wire("each.body", "store.exec"),
                     wire("count.value", "plus.a"), wire("plus.result", "store.value"), wire("store.then", "br.exec"),
                     wire("each.item", "team.tank"), wire("team.result", "one.a"), wire("one.result", "br.condition"),
                     wire("br.true", "say.exec"), wire("each.item", "name.tank"), wire("name.result", "say.text"),
                     wire("start.then", "gate.enter"), wire("gate.exit", "through.exec"),
                     wire("left.then", "opener.exec"), wire("opener.then1", "gate.toggle"),
                     wire("spawn.then", "once.exec"), wire("once.then", "first.exec")}),
        Json::array({var("loops", "int")}));
    const auto program = build(g);
    FakeHost host;
    host.tankCount = 4;
    Runtime rt(host);
    rt.add(program);
    rt.beginTick();
    rt.raise("event.timer", {Value::text("x")});
    CHECK(host.logs == std::vector<std::string>{"a", "T1", "T3", "end"});
    CHECK(rt.variable(0, "loops").i == 4);

    host.logs.clear();
    rt.raise("event.match_started");
    CHECK(host.logs.empty()); // the gate starts closed
    rt.raise("event.player_left", {Value::tank(1)}); // toggles it open
    rt.raise("event.match_started");
    CHECK(host.logs == std::vector<std::string>{"through the gate"});
    rt.raise("event.tank_spawned", {Value::tank(1)});
    rt.raise("event.tank_spawned", {Value::tank(2)});
    CHECK(host.logs == std::vector<std::string>{"through the gate", "first spawn"});
    rt.resetMatch(); // gates and do-once nodes start over
    host.logs.clear();
    rt.raise("event.match_started");
    rt.raise("event.tank_spawned", {Value::tank(3)});
    CHECK(host.logs == std::vector<std::string>{"first spawn"});
}

TEST_CASE("Script delays keep their values; timers repeat")
{
    // Each spawned tank gets a point 2 s later (several waiting at once).
    // A repeating timer counts beats.
    const Json g = graph(
        Json::array({node("spawn", "event.tank_spawned"), node("wait", "flow.delay", {{"seconds", 2}}),
                     node("add", "score.add_tank", {{"amount", 1}}), node("start", "event.match_started"),
                     node("timer", "timer.start", {{"name", "beat"}, {"seconds", 0.5}, {"repeat", true}}),
                     node("fired", "event.timer"), node("isBeat", "compare.equal", {{"b", "beat"}}),
                     node("br", "flow.branch"), node("get", "var.get", {}, "beats"),
                     node("plus", "math.add", {{"b", 1}}), node("set", "var.set", {}, "beats"),
                     node("enough", "compare.greater_equal", {{"b", 5}}), node("br2", "flow.branch"),
                     node("stop", "timer.stop", {{"name", "beat"}})}),
        Json::array({wire("spawn.then", "wait.exec"), wire("wait.then", "add.exec"), wire("spawn.tank", "add.tank"),
                     wire("start.then", "timer.exec"), wire("fired.then", "br.exec"), wire("fired.name", "isBeat.a"),
                     wire("isBeat.result", "br.condition"), wire("br.true", "set.exec"), wire("get.value", "plus.a"),
                     wire("plus.result", "set.value"), wire("set.then", "br2.exec"), wire("set.value", "enough.a"),
                     wire("enough.result", "br2.condition"), wire("br2.true", "stop.exec")}),
        Json::array({var("beats", "int")}));
    FakeHost host;
    Runtime rt(host);
    rt.add(build(g));
    rt.beginTick();
    rt.raise("event.tank_spawned", {Value::tank(7)});
    rt.update(1.0f);
    rt.raise("event.tank_spawned", {Value::tank(8)});
    CHECK(rt.pendingDelays(0) == 2);
    rt.update(1.01f);
    REQUIRE(host.callsOf("score.add_tank").size() == 1);
    CHECK(host.callsOf("score.add_tank")[0]->in[0].tankId() == 7);
    rt.update(1.0f);
    REQUIRE(host.callsOf("score.add_tank").size() == 2);
    CHECK(host.callsOf("score.add_tank")[1]->in[0].tankId() == 8);
    CHECK(rt.pendingDelays(0) == 0);

    rt.raise("event.match_started");
    for (int i = 0; i < 20; ++i) {
        rt.beginTick();
        rt.update(0.25f);
    }
    CHECK(rt.variable(0, "beats").i == 5); // stopped itself at 5
    CHECK(rt.errorCount() == 0);
}

TEST_CASE("Script layers: events run in each, hooks chain through call_previous")
{
    // Base: damage is halved. Override: whatever the base says, plus 10.
    const Json base = graph(Json::array({node("h", "hook.damage"), node("half", "math.multiply", {{"b", 0.5}}),
                                         node("ret", "hook.return"), node("e", "event.match_started"),
                                         node("log", "debug.log", {{"text", "base"}})}),
                            Json::array({wire("h.then", "ret.exec"), wire("h.amount", "half.a"),
                                         wire("half.result", "ret.value"), wire("e.then", "log.exec")}),
                            Json::array(), "base");
    const Json over = graph(Json::array({node("h", "hook.damage"), node("prev", "hook.call_previous"),
                                         node("plus", "math.add", {{"b", 10}}), node("ret", "hook.return"),
                                         node("e", "event.match_started"),
                                         node("log", "debug.log", {{"text", "override"}})}),
                            Json::array({wire("h.then", "prev.exec"), wire("prev.then", "ret.exec"),
                                         wire("prev.result", "plus.a"), wire("plus.result", "ret.value"),
                                         wire("e.then", "log.exec")}),
                            Json::array(), "override");
    // A handler that never answers: the layer below is asked.
    const Json silent = graph(Json::array({node("h", "hook.damage"), node("log", "debug.log", {{"text", "asked"}})}),
                              Json::array({wire("h.then", "log.exec")}), Json::array(), "silent");
    const std::vector<Value> args{Value::tank(1), Value::tank(2), Value::number(40.0f)};

    FakeHost host;
    {
        Runtime rt(host);
        CHECK(rt.hook("hook.damage", args).f == 40.0f); // nobody handles it: the host's default
        rt.add(build(base));
        CHECK(rt.hook("hook.damage", args).f == 20.0f);
        rt.add(build(over));
        CHECK(rt.hook("hook.damage", args).f == 30.0f);
        rt.add(build(silent));
        CHECK(rt.hook("hook.damage", args).f == 30.0f);
        CHECK(host.logs == std::vector<std::string>{"asked"});
        host.logs.clear();
        rt.raise("event.match_started");
        CHECK(host.logs == std::vector<std::string>{"base", "override"});
        CHECK(rt.handlesHook("hook.damage"));
        CHECK_FALSE(rt.handlesHook("hook.allow_pickup"));
    }
    {
        // call_previous with nothing below reaches the host's default.
        Runtime rt(host);
        host.defaultDamage = 7.0f;
        rt.add(build(over));
        CHECK(rt.hook("hook.damage", args).f == 17.0f);
    }
}

TEST_CASE("Script budgets and nesting limits stop runaway scripts")
{
    // Three nested for-each loops over 40 tanks: 64000 bodies, far over a run's budget.
    const Json heavy = graph(
        Json::array({node("t", "event.timer"), node("all", "tanks.all"), node("l1", "flow.for_each"),
                     node("l2", "flow.for_each"), node("l3", "flow.for_each"), node("get", "var.get", {}, "n"),
                     node("plus", "math.add", {{"b", 1}}), node("set", "var.set", {}, "n")}),
        Json::array({wire("t.then", "l1.exec"), wire("all.result", "l1.list"), wire("l1.body", "l2.exec"),
                     wire("all.result", "l2.list"), wire("l2.body", "l3.exec"), wire("all.result", "l3.list"),
                     wire("l3.body", "set.exec"), wire("get.value", "plus.a"), wire("plus.result", "set.value")}),
        Json::array({var("n", "int")}), "heavy");
    FakeHost host;
    host.tankCount = 40;
    Runtime rt(host);
    std::vector<ScriptError> errors;
    rt.onError = [&](const ScriptError& e) { errors.push_back(e); };
    rt.add(build(heavy));
    rt.beginTick();
    rt.raise("event.timer", {Value::text("go")});
    REQUIRE(errors.size() == 1);
    CHECK(errors[0].message.find("instructions in one run") != std::string::npos);
    CHECK(errors[0].script == "heavy");
    CHECK(errors[0].event == "event.timer");
    const int partial = rt.variable(0, "n").i;
    CHECK(partial > 1000);
    CHECK(partial < 64000);

    // A small tick budget: the second run this tick goes over it, later ones are skipped quietly.
    RuntimeLimits tight;
    tight.tickInstructions = 30000;
    Runtime small(host, tight);
    std::vector<ScriptError> tickErrors;
    small.onError = [&](const ScriptError& e) { tickErrors.push_back(e); };
    small.add(build(heavy));
    small.beginTick();
    for (int i = 0; i < 5; ++i)
        small.raise("event.timer", {Value::text("go")});
    CHECK(tickErrors.size() == 2); // the first run's own budget, then the tick's
    CHECK(tickErrors[1].message.find("budget for this tick") != std::string::npos);
    CHECK(small.instructionsThisTick() > 30000);
    small.beginTick();
    CHECK(small.instructionsThisTick() == 0);

    // Damage raises an event whose handler damages again: stopped at the depth limit.
    const Json loop = graph(Json::array({node("hit", "event.tank_damaged"), node("again", "tank.damage",
                                                                                  {{"amount", 1}})}),
                            Json::array({wire("hit.then", "again.exec"), wire("hit.victim", "again.tank")}),
                            Json::array(), "echo");
    Runtime nested(host);
    host.runtime = &nested;
    std::vector<ScriptError> nestErrors;
    nested.onError = [&](const ScriptError& e) { nestErrors.push_back(e); };
    nested.add(build(loop));
    nested.beginTick();
    host.calls.clear();
    nested.raise("event.tank_damaged", {Value::tank(1), Value::tank(0), Value::number(5.0f)});
    host.runtime = nullptr;
    REQUIRE(nestErrors.size() == 1);
    CHECK(nestErrors[0].message.find("nested") != std::string::npos);
    CHECK(host.callsOf("tank.damage").size() == RuntimeLimits{}.depth);

    // Too many delays waiting: the extra ones are dropped and reported.
    const Json waits = graph(Json::array({node("spawn", "event.tank_spawned"),
                                          node("wait", "flow.delay", {{"seconds", 100}}),
                                          node("log", "debug.log", {{"text", "x"}})}),
                             Json::array({wire("spawn.then", "wait.exec"), wire("wait.then", "log.exec")}));
    RuntimeLimits few;
    few.pendingDelays = 3;
    Runtime waiting(host, few);
    waiting.add(build(waits));
    waiting.beginTick();
    for (int i = 0; i < 5; ++i)
        waiting.raise("event.tank_spawned", {Value::tank(1)});
    CHECK(waiting.pendingDelays(0) == 3);
    CHECK(waiting.errorCount() == 2);
}

TEST_CASE("Scripts are deterministic")
{
    const Json g = graph(Json::array({node("t", "event.tick"), node("r", "math.random_float", {{"max", 100}}),
                                      node("all", "tanks.all"), node("pick", "list.random"),
                                      node("name", "tank.name"), node("join", "text.join"),
                                      node("asText", "text.from"), node("log", "debug.log")}),
                         Json::array({wire("t.then", "log.exec"), wire("r.result", "asText.value"),
                                      wire("all.result", "pick.list"), wire("pick.result", "name.tank"),
                                      wire("name.result", "join.a"), wire("asText.result", "join.b"),
                                      wire("join.result", "log.text")}));
    auto runOnce = [&] {
        FakeHost host;
        host.seed = 99;
        Runtime rt(host);
        rt.add(build(g));
        for (int i = 0; i < 50; ++i) {
            rt.beginTick();
            rt.raise("event.tick", {Value::number(1.0f / 60.0f)});
        }
        return host.logs;
    };
    const auto a = runOnce();
    const auto b = runOnce();
    CHECK(a.size() == 50);
    CHECK(a == b);
    CHECK(std::set<std::string>(a.begin(), a.end()).size() > 10); // actually random
}

TEST_CASE("Compiling: entity ids and gate settings")
{
    const Guid door = Guid::generate();
    const Json g = graph(Json::array({node("s", "event.match_started"),
                                      node("open", "mover.start", {{"mover", door.toString()}})}),
                         Json::array({wire("s.then", "open.exec")}));
    const CheckResult checked = checkGraph(g);
    REQUIRE(checked.ok());
    CHECK_FALSE(compile(checked).program); // no map to resolve the id
    CompileOptions options;
    options.entityIndex = [&](const Guid& id) -> std::optional<int> {
        if (id == door)
            return 12;
        return std::nullopt;
    };
    const auto program = build(g, options);
    FakeHost host;
    Runtime rt(host);
    rt.add(program);
    rt.beginTick();
    rt.raise("event.match_started");
    REQUIRE(host.callsOf("mover.start").size() == 1);
    CHECK(host.callsOf("mover.start")[0]->in[0].i == 12);

    const Json linkedGate = graph(Json::array({node("s", "event.match_started"), node("g", "flow.gate"),
                                               node("c", "logic.not", {{"value", false}})}),
                                  Json::array({wire("s.then", "g.enter"), wire("c.result", "g.start_open")}));
    const CompileResult bad = compile(checkGraph(linkedGate));
    CHECK_FALSE(bad.program);
    REQUIRE_FALSE(bad.diagnostics.empty());
    CHECK(bad.diagnostics[0].pin == "start_open");
}

TEST_CASE("Damaged scripts that still check run without harm")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    const auto good = loadJsonFile(scriptPath(*dir, "examples/kill_streak"));
    REQUIRE(good);
    std::uint32_t rng = 777;
    auto next = [&] {
        rng = rng * 1664525u + 1013904223u;
        return rng >> 8;
    };
    // Plausible replacements: other node types, pins, values.
    const Json replacements[] = {0, -1, 2147483647, 1.5, "x", true, "event.tick", "event.timer", "flow.delay",
                                 "flow.for_each", "math.divide", "list.random", "tanks.all", "destroyed.killer",
                                 "check.exec", "store.value", "plusOne.result", "hook.damage", "hook.return",
                                 "flow.gate", "timer.start", Json::array({1, 2, 3})};
    int ran = 0;
    for (int round = 0; round < 2000; ++round) {
        Json g = *good;
        for (int e = 0; e < 2; ++e) {
            Json* at = &g;
            for (int depth = 0; depth < 4; ++depth) {
                if (at->is_object() && !at->empty()) {
                    auto it = at->begin();
                    std::advance(it, static_cast<long>(next() % at->size()));
                    at = &it.value();
                } else if (at->is_array() && !at->empty()) {
                    at = &(*at)[next() % at->size()];
                } else {
                    break;
                }
            }
            *at = replacements[next() % std::size(replacements)];
        }
        const CompileResult r = compile(checkGraph(g));
        if (!r.program)
            continue;
        ++ran;
        FakeHost host;
        Runtime rt(host);
        rt.add(std::make_shared<const Program>(*r.program));
        for (int tick = 0; tick < 5; ++tick) {
            rt.beginTick();
            for (const NodeDecl& d : nodeRegistry()) {
                if (d.kind != NodeKind::Event && d.kind != NodeKind::Hook)
                    continue;
                std::vector<Value> args;
                for (std::size_t p = 1; p < d.outputs.size(); ++p)
                    args.push_back(Value::tank(static_cast<std::uint32_t>(next() % 4)));
                if (d.kind == NodeKind::Event)
                    rt.raise(d.type, args);
                else
                    (void)rt.hook(d.type, args);
            }
            rt.update(0.5f);
        }
    }
    MESSAGE(ran, " of 2000 damaged scripts still compiled and ran");
    CHECK(ran > 100);
}
