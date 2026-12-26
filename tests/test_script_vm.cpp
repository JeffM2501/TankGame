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

namespace
{

using Inputs = std::map<std::string, Json>;

Json MakeNode(const std::string& id, const std::string& type, Inputs inputs = {}, const std::string& variable = {})
{
    Json n{{"id", id}, {"type", type}};
    if (!inputs.empty())
    {
        n["inputs"] = Json(inputs);
    }
    if (!variable.empty())
    {
        n["settings"] = Json::object({{"variable", variable}});
    }
    return n;
}

Json Wire(const std::string& from, const std::string& to)
{
    return {{"from", from}, {"to", to}};
}

Json Var(const std::string& name, const std::string& type, const std::string& scope = "room", Json initial = nullptr)
{
    Json v{{"name", name}, {"type", type}, {"scope", scope}};
    if (!initial.is_null())
    {
        v["default"] = initial;
    }
    return v;
}

Json MakeGraph(Json nodes, Json links, Json variables = Json::array(), const std::string& name = "test")
{
    return {{"format", 1}, {"name", name}, {"variables", variables}, {"nodes", nodes}, {"links", links}};
}

std::shared_ptr<const Program> Build(const Json& g, const CompileOptions& options = {})
{
    const CheckResult checked = CheckGraph(g);
    std::string text;
    for (const auto& d : checked.diagnostics)
    {
        text += d.Text() + "\n";
    }
    REQUIRE_MESSAGE(checked.Ok(), text);
    CompileResult r = Compile(checked, options);
    for (const auto& d : r.diagnostics)
    {
        text += d.Text() + "\n";
    }
    REQUIRE_MESSAGE(r.program, text);
    return std::make_shared<const Program>(std::move(*r.program));
}

// A game with tanks 1..tankCount: tank n is called "T<n>", on team n % 2.
struct FakeHost : Host
{
    struct Call
    {
        std::string type;
        std::vector<Value> in;
    };
    std::vector<Call> calls;
    std::vector<std::string> logs;
    std::uint32_t seed = 1;
    int tankCount = 3;
    Runtime* runtime = nullptr; // for actions that raise events
    float defaultDamage = -1.0f;

    void CallNode(const NodeDecl& node, const Value* in, Value* out, std::uint32_t) override
    {
        std::size_t inputs = 0;
        for (const auto& p : node.inputs)
        {
            inputs += p.type.IsExec() ? 0 : 1;
        }
        calls.push_back({node.type, std::vector<Value>(in, in + inputs)});
        const std::string& t = node.type;
        if (t == "tanks.all")
        {
            std::vector<Value> tanks;
            for (int i = 1; i <= tankCount; ++i)
            {
                tanks.push_back(Value::Tank(static_cast<std::uint32_t>(i)));
            }
            out[0] = Value::Items(std::move(tanks));
        }
        else if (t == "tank.name")
        {
            out[0] = Value::Text("T" + std::to_string(in[0].i));
        }
        else if (t == "tank.team")
        {
            out[0] = Value::Team(in[0].i % 2);
        }
        else if (t == "tank.is_enemy")
        {
            out[0] = Value::Boolean(in[0].i != 0 && in[1].i != 0 && in[0].i != in[1].i);
        }
        else if (t == "tank.damage" && runtime)
        {
            // As the game will: damaging a tank raises the damaged event.
            runtime->Raise("event.tank_damaged", {in[0], in[2], in[1]});
        }
    }
    std::uint32_t Random() override
    {
        seed = seed * 1664525u + 1013904223u;
        return seed;
    }
    Value HookDefault(std::string_view hook, const std::vector<Value>& args) override
    {
        if (hook == "hook.damage")
        {
            return defaultDamage >= 0.0f ? Value::Number(defaultDamage) : args[2];
        }
        return Value::Boolean(true);
    }
    void Log(const std::string&, const std::string& text) override
    {
        logs.push_back(text);
    }

    std::vector<const Call*> CallsOf(const std::string& type) const
    {
        std::vector<const Call*> r;
        for (const auto& c : calls)
        {
            if (c.type == type)
            {
                r.push_back(&c);
            }
        }
        return r;
    }
};

} // namespace

TEST_CASE("The kill streak example runs")
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    CompileResult r = CompileFile(ScriptPath(*dir, "examples/kill_streak"));
    REQUIRE(r.program);
    FakeHost host;
    Runtime rt(host);
    rt.Add(std::make_shared<const Program>(std::move(*r.program)));
    std::vector<ScriptError> errors;
    rt.onError = [&](const ScriptError& e)
    {
        errors.push_back(e);
    };

    auto kill = [&](std::uint32_t victim, std::uint32_t killer)
    {
        rt.BeginTick();
        rt.Raise("event.tank_destroyed", {Value::Tank(victim), Value::Tank(killer)});
    };
    kill(2, 1);
    kill(3, 1);
    CHECK(rt.GetVariable(0, "streak", 1).i == 2);
    CHECK(host.CallsOf("message.all").empty());
    kill(2, 1); // the third: announced, a bonus point
    CHECK(rt.GetVariable(0, "streak", 1).i == 3);
    REQUIRE(host.CallsOf("message.all").size() == 1);
    CHECK(host.CallsOf("message.all")[0]->in[0].Str() == "T1 is on a kill streak!");
    REQUIRE(host.CallsOf("score.add_tank").size() == 1);
    CHECK(host.CallsOf("score.add_tank")[0]->in[0].TankId() == 1);
    CHECK(host.CallsOf("score.add_tank")[0]->in[1].i == 1);
    kill(2, 1);
    CHECK(host.CallsOf("message.all").size() == 2);

    // Dying resets the streak; suicides and no-killer deaths count for nobody.
    kill(1, 2);
    CHECK(rt.GetVariable(0, "streak", 1).i == 0);
    CHECK(rt.GetVariable(0, "streak", 2).i == 1);
    kill(3, 3);
    kill(3, 0);
    CHECK(rt.GetVariable(0, "streak", 3).i == 0);
    CHECK(rt.GetVariable(0, "streak", 0).i == 0);
    CHECK(errors.empty());

    rt.ForgetTank(2);
    CHECK(rt.GetVariable(0, "streak", 2).i == 0);
    rt.ResetMatch();
    CHECK(rt.GetVariable(0, "streak", 1).i == 0);
}

TEST_CASE("Script maths, logic, text and lists")
{
    // Each result goes into a room variable through a chain of var.set nodes.
    Json nodes = Json::array({MakeNode("tick", "event.tick"), MakeNode("seq", "flow.sequence")});
    Json links = Json::array({Wire("tick.then", "seq.exec")});
    Json vars = Json::array();
    int step = 0;
    std::string last = "seq.then1";
    auto store = [&](const std::string& name, const std::string& type, const std::string& from)
    {
        vars.push_back(Var(name, type));
        const std::string id = "set_" + name;
        nodes.push_back(MakeNode(id, "var.set", {}, name));
        links.push_back(Wire(last, id + ".exec"));
        links.push_back(Wire(from, id + ".value"));
        last = id + ".then";
        ++step;
    };
    auto pure = [&](const std::string& id, const std::string& type, Inputs inputs = {})
    {
        nodes.push_back(MakeNode(id, type, std::move(inputs)));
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
    links.push_back(Wire("mod.result", "half.a")); // an int and a float meet: T is float
    links.push_back(Wire("tick.dt", "half.b"));
    store("half", "float", "half.result");
    pure("clamped", "math.clamp", {{"value", 15}, {"low", 0}, {"high", 10}});
    store("clamped", "int", "clamped.result");
    for (const char* mode : {"nearest", "down", "up", "toward_zero"})
    {
        const std::string id = std::string("round_") + mode;
        pure(id, "math.round", {{"value", -2.5}, {"mode", mode}});
        store(id, "int", id + ".result");
    }
    pure("vec", "vec.make", {{"x", 1}, {"y", 2}, {"z", 3}});
    pure("dist", "math.distance", {{"b", Json::array({4, 6, 3})}});
    links.push_back(Wire("vec.result", "dist.a"));
    store("distance", "float", "dist.result");
    pure("split", "vec.split");
    links.push_back(Wire("vec.result", "split.vector"));
    store("y", "float", "split.y");
    pure("less", "compare.less", {{"a", 2}, {"b", 3}});
    pure("eq", "compare.equal", {{"a", "x"}, {"b", "x"}});
    pure("both", "logic.and");
    links.push_back(Wire("less.result", "both.a"));
    links.push_back(Wire("eq.result", "both.b"));
    store("both", "bool", "both.result");
    pure("pick", "logic.select", {{"a", "yes"}, {"b", "no"}});
    links.push_back(Wire("both.result", "pick.condition"));
    pure("vtext", "text.from");
    links.push_back(Wire("vec.result", "vtext.value"));
    pure("join", "text.join");
    links.push_back(Wire("pick.result", "join.a"));
    links.push_back(Wire("vtext.result", "join.b"));
    store("text", "string", "join.result");
    pure("all", "tanks.all");
    pure("count", "list.length");
    links.push_back(Wire("all.result", "count.list"));
    store("count", "int", "count.result");
    pure("second", "list.get", {{"index", 1}});
    links.push_back(Wire("all.result", "second.list"));
    pure("name", "tank.name");
    links.push_back(Wire("second.result", "name.tank"));
    store("secondName", "string", "name.result");
    pure("outside", "list.get", {{"index", 9}});
    links.push_back(Wire("all.result", "outside.list"));
    pure("valid", "compare.equal");
    pure("none", "tanks.none");
    links.push_back(Wire("outside.result", "valid.a"));
    links.push_back(Wire("none.result", "valid.b"));
    store("outsideIsNone", "bool", "valid.result");
    pure("has", "list.contains");
    links.push_back(Wire("all.result", "has.list"));
    links.push_back(Wire("second.result", "has.item"));
    store("contains", "bool", "has.result");
    pure("dice", "math.random_int", {{"min", 6}, {"max", 1}});
    store("dice", "int", "dice.result");
    pure("dtNeg", "math.negate");
    links.push_back(Wire("tick.dt", "dtNeg.value"));
    store("negDt", "float", "dtNeg.result");

    const auto program = Build(MakeGraph(nodes, links, vars));
    FakeHost host;
    Runtime rt(host);
    rt.Add(program);
    rt.BeginTick();
    rt.Raise("event.tick", {Value::Number(0.25f)});
    auto v = [&](const char* name)
    {
        return rt.GetVariable(0, name);
    };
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
    CHECK(v("both").AsBool());
    CHECK(v("text").Str() == "yes(1, 2, 3)");
    CHECK(v("count").i == 3);
    CHECK(v("secondName").Str() == "T2");
    CHECK(v("outsideIsNone").AsBool());
    CHECK(v("contains").AsBool());
    CHECK(v("dice").i >= 1);
    CHECK(v("dice").i <= 6);
    CHECK(v("negDt").f == -0.25f);
    CHECK(rt.ErrorCount() == 0);
}

TEST_CASE("Script flow: sequence, branch, for-each, gate and do-once")
{
    // On a timer: log "a"; for each tank, log its name if on team 1; then "end".
    const Json g = MakeGraph(
        Json::array({MakeNode("t", "event.timer"), MakeNode("seq", "flow.sequence"),
                     MakeNode("a", "debug.log", {{"text", "a"}}), MakeNode("all", "tanks.all"),
                     MakeNode("each", "flow.for_each"), MakeNode("team", "tank.team"),
                     MakeNode("one", "compare.equal", {{"b", 1}}), MakeNode("br", "flow.branch"),
                     MakeNode("name", "tank.name"), MakeNode("say", "debug.log"),
                     MakeNode("end", "debug.log", {{"text", "end"}}), MakeNode("count", "var.get", {}, "loops"),
                     MakeNode("plus", "math.add", {{"b", 1}}), MakeNode("store", "var.set", {}, "loops"),
                     // A gate and a do-once, worked by other events.
                     MakeNode("start", "event.match_started"), MakeNode("gate", "flow.gate", {{"start_open", false}}),
                     MakeNode("through", "debug.log", {{"text", "through the gate"}}),
                     MakeNode("spawn", "event.tank_spawned"), MakeNode("once", "flow.do_once"),
                     MakeNode("first", "debug.log", {{"text", "first spawn"}}), MakeNode("left", "event.player_left"),
                     MakeNode("opener", "flow.sequence")}),
        Json::array({Wire("t.then", "seq.exec"),          Wire("seq.then1", "a.exec"),
                     Wire("seq.then2", "each.exec"),      Wire("seq.then3", "end.exec"),
                     Wire("all.result", "each.list"),     Wire("each.body", "store.exec"),
                     Wire("count.value", "plus.a"),       Wire("plus.result", "store.value"),
                     Wire("store.then", "br.exec"),       Wire("each.item", "team.tank"),
                     Wire("team.result", "one.a"),        Wire("one.result", "br.condition"),
                     Wire("br.true", "say.exec"),         Wire("each.item", "name.tank"),
                     Wire("name.result", "say.text"),     Wire("start.then", "gate.enter"),
                     Wire("gate.exit", "through.exec"),   Wire("left.then", "opener.exec"),
                     Wire("opener.then1", "gate.toggle"), Wire("spawn.then", "once.exec"),
                     Wire("once.then", "first.exec")}),
        Json::array({Var("loops", "int")}));
    const auto program = Build(g);
    FakeHost host;
    host.tankCount = 4;
    Runtime rt(host);
    rt.Add(program);
    rt.BeginTick();
    rt.Raise("event.timer", {Value::Text("x")});
    CHECK(host.logs == std::vector<std::string>{"a", "T1", "T3", "end"});
    CHECK(rt.GetVariable(0, "loops").i == 4);

    host.logs.clear();
    rt.Raise("event.match_started");
    CHECK(host.logs.empty());                        // the gate starts closed
    rt.Raise("event.player_left", {Value::Tank(1)}); // toggles it open
    rt.Raise("event.match_started");
    CHECK(host.logs == std::vector<std::string>{"through the gate"});
    rt.Raise("event.tank_spawned", {Value::Tank(1)});
    rt.Raise("event.tank_spawned", {Value::Tank(2)});
    CHECK(host.logs == std::vector<std::string>{"through the gate", "first spawn"});
    rt.ResetMatch(); // gates and do-once nodes start over
    host.logs.clear();
    rt.Raise("event.match_started");
    rt.Raise("event.tank_spawned", {Value::Tank(3)});
    CHECK(host.logs == std::vector<std::string>{"first spawn"});
}

TEST_CASE("Script delays keep their values; timers repeat")
{
    // Each spawned tank gets a point 2 s later (several waiting at once).
    // A repeating timer counts beats.
    const Json g = MakeGraph(
        Json::array({MakeNode("spawn", "event.tank_spawned"), MakeNode("wait", "flow.delay", {{"seconds", 2}}),
                     MakeNode("add", "score.add_tank", {{"amount", 1}}), MakeNode("start", "event.match_started"),
                     MakeNode("timer", "timer.start", {{"name", "beat"}, {"seconds", 0.5}, {"repeat", true}}),
                     MakeNode("fired", "event.timer"), MakeNode("isBeat", "compare.equal", {{"b", "beat"}}),
                     MakeNode("br", "flow.branch"), MakeNode("get", "var.get", {}, "beats"),
                     MakeNode("plus", "math.add", {{"b", 1}}), MakeNode("set", "var.set", {}, "beats"),
                     MakeNode("enough", "compare.greater_equal", {{"b", 5}}), MakeNode("br2", "flow.branch"),
                     MakeNode("stop", "timer.stop", {{"name", "beat"}})}),
        Json::array({Wire("spawn.then", "wait.exec"), Wire("wait.then", "add.exec"), Wire("spawn.tank", "add.tank"),
                     Wire("start.then", "timer.exec"), Wire("fired.then", "br.exec"), Wire("fired.name", "isBeat.a"),
                     Wire("isBeat.result", "br.condition"), Wire("br.true", "set.exec"), Wire("get.value", "plus.a"),
                     Wire("plus.result", "set.value"), Wire("set.then", "br2.exec"), Wire("set.value", "enough.a"),
                     Wire("enough.result", "br2.condition"), Wire("br2.true", "stop.exec")}),
        Json::array({Var("beats", "int")}));
    FakeHost host;
    Runtime rt(host);
    rt.Add(Build(g));
    rt.BeginTick();
    rt.Raise("event.tank_spawned", {Value::Tank(7)});
    rt.Update(1.0f);
    rt.Raise("event.tank_spawned", {Value::Tank(8)});
    CHECK(rt.PendingDelays(0) == 2);
    rt.Update(1.01f);
    REQUIRE(host.CallsOf("score.add_tank").size() == 1);
    CHECK(host.CallsOf("score.add_tank")[0]->in[0].TankId() == 7);
    rt.Update(1.0f);
    REQUIRE(host.CallsOf("score.add_tank").size() == 2);
    CHECK(host.CallsOf("score.add_tank")[1]->in[0].TankId() == 8);
    CHECK(rt.PendingDelays(0) == 0);

    rt.Raise("event.match_started");
    for (int i = 0; i < 20; ++i)
    {
        rt.BeginTick();
        rt.Update(0.25f);
    }
    CHECK(rt.GetVariable(0, "beats").i == 5); // stopped itself at 5
    CHECK(rt.ErrorCount() == 0);
}

TEST_CASE("Script layers: events run in each, hooks chain through call_previous")
{
    // Base: damage is halved. Override: whatever the base says, plus 10.
    const Json base =
        MakeGraph(Json::array({MakeNode("h", "hook.damage"), MakeNode("half", "math.multiply", {{"b", 0.5}}),
                               MakeNode("ret", "hook.return"), MakeNode("e", "event.match_started"),
                               MakeNode("log", "debug.log", {{"text", "base"}})}),
                  Json::array({Wire("h.then", "ret.exec"), Wire("h.amount", "half.a"), Wire("half.result", "ret.value"),
                               Wire("e.then", "log.exec")}),
                  Json::array(), "base");
    const Json over = MakeGraph(
        Json::array({MakeNode("h", "hook.damage"), MakeNode("prev", "hook.call_previous"),
                     MakeNode("plus", "math.add", {{"b", 10}}), MakeNode("ret", "hook.return"),
                     MakeNode("e", "event.match_started"), MakeNode("log", "debug.log", {{"text", "override"}})}),
        Json::array({Wire("h.then", "prev.exec"), Wire("prev.then", "ret.exec"), Wire("prev.result", "plus.a"),
                     Wire("plus.result", "ret.value"), Wire("e.then", "log.exec")}),
        Json::array(), "override");
    // A handler that never answers: the layer below is asked.
    const Json silent =
        MakeGraph(Json::array({MakeNode("h", "hook.damage"), MakeNode("log", "debug.log", {{"text", "asked"}})}),
                  Json::array({Wire("h.then", "log.exec")}), Json::array(), "silent");
    const std::vector<Value> args{Value::Tank(1), Value::Tank(2), Value::Number(40.0f)};

    FakeHost host;
    {
        Runtime rt(host);
        CHECK(rt.Hook("hook.damage", args).f == 40.0f); // nobody handles it: the host's default
        rt.Add(Build(base));
        CHECK(rt.Hook("hook.damage", args).f == 20.0f);
        rt.Add(Build(over));
        CHECK(rt.Hook("hook.damage", args).f == 30.0f);
        rt.Add(Build(silent));
        CHECK(rt.Hook("hook.damage", args).f == 30.0f);
        CHECK(host.logs == std::vector<std::string>{"asked"});
        host.logs.clear();
        rt.Raise("event.match_started");
        CHECK(host.logs == std::vector<std::string>{"base", "override"});
        CHECK(rt.HandlesHook("hook.damage"));
        CHECK_FALSE(rt.HandlesHook("hook.allow_pickup"));
    }
    {
        // call_previous with nothing below reaches the host's default.
        Runtime rt(host);
        host.defaultDamage = 7.0f;
        rt.Add(Build(over));
        CHECK(rt.Hook("hook.damage", args).f == 17.0f);
    }
}

TEST_CASE("Script budgets and nesting limits stop runaway scripts")
{
    // Three nested for-each loops over 40 tanks: 64000 bodies, far over a run's budget.
    const Json heavy = MakeGraph(
        Json::array({MakeNode("t", "event.timer"), MakeNode("all", "tanks.all"), MakeNode("l1", "flow.for_each"),
                     MakeNode("l2", "flow.for_each"), MakeNode("l3", "flow.for_each"),
                     MakeNode("get", "var.get", {}, "n"), MakeNode("plus", "math.add", {{"b", 1}}),
                     MakeNode("set", "var.set", {}, "n")}),
        Json::array({Wire("t.then", "l1.exec"), Wire("all.result", "l1.list"), Wire("l1.body", "l2.exec"),
                     Wire("all.result", "l2.list"), Wire("l2.body", "l3.exec"), Wire("all.result", "l3.list"),
                     Wire("l3.body", "set.exec"), Wire("get.value", "plus.a"), Wire("plus.result", "set.value")}),
        Json::array({Var("n", "int")}), "heavy");
    FakeHost host;
    host.tankCount = 40;
    Runtime rt(host);
    std::vector<ScriptError> errors;
    rt.onError = [&](const ScriptError& e)
    {
        errors.push_back(e);
    };
    rt.Add(Build(heavy));
    rt.BeginTick();
    rt.Raise("event.timer", {Value::Text("go")});
    REQUIRE(errors.size() == 1);
    CHECK(errors[0].message.find("instructions in one run") != std::string::npos);
    CHECK(errors[0].script == "heavy");
    CHECK(errors[0].event == "event.timer");
    const int partial = rt.GetVariable(0, "n").i;
    CHECK(partial > 1000);
    CHECK(partial < 64000);

    // A small tick budget: the second run this tick goes over it, later ones are skipped quietly.
    RuntimeLimits tight;
    tight.tickInstructions = 30000;
    Runtime small(host, tight);
    std::vector<ScriptError> tickErrors;
    small.onError = [&](const ScriptError& e)
    {
        tickErrors.push_back(e);
    };
    small.Add(Build(heavy));
    small.BeginTick();
    for (int i = 0; i < 5; ++i)
    {
        small.Raise("event.timer", {Value::Text("go")});
    }
    CHECK(tickErrors.size() == 2); // the first run's own budget, then the tick's
    CHECK(tickErrors[1].message.find("budget for this tick") != std::string::npos);
    CHECK(small.InstructionsThisTick() > 30000);
    small.BeginTick();
    CHECK(small.InstructionsThisTick() == 0);

    // Damage raises an event whose handler damages again: stopped at the depth limit.
    const Json loop = MakeGraph(
        Json::array({MakeNode("hit", "event.tank_damaged"), MakeNode("again", "tank.damage", {{"amount", 1}})}),
        Json::array({Wire("hit.then", "again.exec"), Wire("hit.victim", "again.tank")}), Json::array(), "echo");
    Runtime nested(host);
    host.runtime = &nested;
    std::vector<ScriptError> nestErrors;
    nested.onError = [&](const ScriptError& e)
    {
        nestErrors.push_back(e);
    };
    nested.Add(Build(loop));
    nested.BeginTick();
    host.calls.clear();
    nested.Raise("event.tank_damaged", {Value::Tank(1), Value::Tank(0), Value::Number(5.0f)});
    host.runtime = nullptr;
    REQUIRE(nestErrors.size() == 1);
    CHECK(nestErrors[0].message.find("nested") != std::string::npos);
    CHECK(host.CallsOf("tank.damage").size() == RuntimeLimits{}.depth);

    // Too many delays waiting: the extra ones are dropped and reported.
    const Json waits = MakeGraph(
        Json::array({MakeNode("spawn", "event.tank_spawned"), MakeNode("wait", "flow.delay", {{"seconds", 100}}),
                     MakeNode("log", "debug.log", {{"text", "x"}})}),
        Json::array({Wire("spawn.then", "wait.exec"), Wire("wait.then", "log.exec")}));
    RuntimeLimits few;
    few.pendingDelays = 3;
    Runtime waiting(host, few);
    waiting.Add(Build(waits));
    waiting.BeginTick();
    for (int i = 0; i < 5; ++i)
    {
        waiting.Raise("event.tank_spawned", {Value::Tank(1)});
    }
    CHECK(waiting.PendingDelays(0) == 3);
    CHECK(waiting.ErrorCount() == 2);
}

TEST_CASE("Scripts are deterministic")
{
    const Json g = MakeGraph(
        Json::array({MakeNode("t", "event.tick"), MakeNode("r", "math.random_float", {{"max", 100}}),
                     MakeNode("all", "tanks.all"), MakeNode("pick", "list.random"), MakeNode("name", "tank.name"),
                     MakeNode("join", "text.join"), MakeNode("asText", "text.from"), MakeNode("log", "debug.log")}),
        Json::array({Wire("t.then", "log.exec"), Wire("r.result", "asText.value"), Wire("all.result", "pick.list"),
                     Wire("pick.result", "name.tank"), Wire("name.result", "join.a"), Wire("asText.result", "join.b"),
                     Wire("join.result", "log.text")}));
    auto runOnce = [&]
    {
        FakeHost host;
        host.seed = 99;
        Runtime rt(host);
        rt.Add(Build(g));
        for (int i = 0; i < 50; ++i)
        {
            rt.BeginTick();
            rt.Raise("event.tick", {Value::Number(1.0f / 60.0f)});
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
    const Guid door = Guid::Generate();
    const Json g = MakeGraph(Json::array({MakeNode("s", "event.match_started"),
                                          MakeNode("open", "mover.start", {{"mover", door.ToString()}})}),
                             Json::array({Wire("s.then", "open.exec")}));
    const CheckResult checked = CheckGraph(g);
    REQUIRE(checked.Ok());
    CHECK_FALSE(Compile(checked).program); // no map to resolve the id
    CompileOptions options;
    options.entityIndex = [&](const Guid& id) -> std::optional<int>
    {
        if (id == door)
        {
            return 12;
        }
        return std::nullopt;
    };
    const auto program = Build(g, options);
    FakeHost host;
    Runtime rt(host);
    rt.Add(program);
    rt.BeginTick();
    rt.Raise("event.match_started");
    REQUIRE(host.CallsOf("mover.start").size() == 1);
    CHECK(host.CallsOf("mover.start")[0]->in[0].i == 12);

    const Json linkedGate = MakeGraph(Json::array({MakeNode("s", "event.match_started"), MakeNode("g", "flow.gate"),
                                                   MakeNode("c", "logic.not", {{"value", false}})}),
                                      Json::array({Wire("s.then", "g.enter"), Wire("c.result", "g.start_open")}));
    const CompileResult bad = Compile(CheckGraph(linkedGate));
    CHECK_FALSE(bad.program);
    REQUIRE_FALSE(bad.diagnostics.empty());
    CHECK(bad.diagnostics[0].pin == "start_open");
}

TEST_CASE("Damaged scripts that still check run without harm")
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    const auto good = LoadJsonFile(ScriptPath(*dir, "examples/kill_streak"));
    REQUIRE(good);
    std::uint32_t rng = 777;
    auto next = [&]
    {
        rng = rng * 1664525u + 1013904223u;
        return rng >> 8;
    };
    // Plausible replacements: other node types, pins, values.
    const Json replacements[] = {0,
                                 -1,
                                 2147483647,
                                 1.5,
                                 "x",
                                 true,
                                 "event.tick",
                                 "event.timer",
                                 "flow.delay",
                                 "flow.for_each",
                                 "math.divide",
                                 "list.random",
                                 "tanks.all",
                                 "destroyed.killer",
                                 "check.exec",
                                 "store.value",
                                 "plusOne.result",
                                 "hook.damage",
                                 "hook.return",
                                 "flow.gate",
                                 "timer.start",
                                 Json::array({1, 2, 3})};
    int ran = 0;
    for (int round = 0; round < 2000; ++round)
    {
        Json g = *good;
        for (int e = 0; e < 2; ++e)
        {
            Json* at = &g;
            for (int depth = 0; depth < 4; ++depth)
            {
                if (at->is_object() && !at->empty())
                {
                    auto it = at->begin();
                    std::advance(it, static_cast<long>(next() % at->size()));
                    at = &it.value();
                }
                else if (at->is_array() && !at->empty())
                {
                    at = &(*at)[next() % at->size()];
                }
                else
                {
                    break;
                }
            }
            *at = replacements[next() % std::size(replacements)];
        }
        const CompileResult r = Compile(CheckGraph(g));
        if (!r.program)
        {
            continue;
        }
        ++ran;
        FakeHost host;
        Runtime rt(host);
        rt.Add(std::make_shared<const Program>(*r.program));
        for (int tick = 0; tick < 5; ++tick)
        {
            rt.BeginTick();
            for (const NodeDecl& d : NodeRegistry())
            {
                if (d.kind != NodeKind::EVENT && d.kind != NodeKind::HOOK)
                {
                    continue;
                }
                std::vector<Value> args;
                for (std::size_t p = 1; p < d.outputs.size(); ++p)
                {
                    args.push_back(Value::Tank(static_cast<std::uint32_t>(next() % 4)));
                }
                if (d.kind == NodeKind::EVENT)
                {
                    rt.Raise(d.type, args);
                }
                else
                {
                    (void)rt.Hook(d.type, args);
                }
            }
            rt.Update(0.5f);
        }
    }
    MESSAGE(ran, " of 2000 damaged scripts still compiled and ran");
    CHECK(ran > 100);
}
