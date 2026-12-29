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

namespace
{

Json Port(const std::string& name, const std::string& type, Json initial = nullptr)
{
    Json p{{"name", name}, {"type", type}};
    if (!initial.is_null())
    {
        p["default"] = std::move(initial);
    }
    return p;
}

// A function; an action unless `pure`. Its entry is "in" and its return, if it has one, "out".
Json MakeFunction(const std::string& name, Json inputs, Json outputs, Json nodes, Json links,
                  Json locals = Json::array(), bool pure = false)
{
    nodes.push_back(MakeNode("in", "function.entry"));
    return {{"name", name},   {"pure", pure},   {"inputs", inputs}, {"outputs", outputs},
            {"nodes", nodes}, {"links", links}, {"locals", locals}};
}

Json CallOf(const std::string& id, const std::string& function, Inputs inputs = {})
{
    Json n = MakeNode(id, "function.call", std::move(inputs));
    n["settings"] = Json::object({{"function", function}});
    return n;
}

Json WithFunctions(Json g, Json functions)
{
    g["functions"] = std::move(functions);
    return g;
}

// A script on a fake game, with its errors.
struct Rig
{
    FakeHost host;
    Runtime rt{host};
    std::vector<ScriptError> errors;

    explicit Rig(const Json& g)
    {
        rt.onError = [this](const ScriptError& e)
        {
            errors.push_back(e);
        };
        rt.Add(Build(g));
    }
    void Start()
    {
        rt.BeginTick();
        rt.Raise("event.match_started");
    }
    int Get(const std::string& variable)
    {
        return rt.GetVariable(0, variable).i;
    }
};

// Counts tanks up to `limit` in a loop inside a sequence, and returns from
// inside both: first(limit) = the first tank whose place reaches `limit`.
// Logs "loop" for each tank looked at, and "after" if the sequence went on.
Json FirstFunction()
{
    return MakeFunction(
        "first", Json::array({Port("limit", "int")}), Json::array({Port("place", "int"), Port("found", "bool")}),
        Json::array({MakeNode("seq", "flow.sequence"), MakeNode("all", "tanks.all"), MakeNode("each", "flow.for_each"),
                     MakeNode("look", "debug.log", {{"text", "loop"}}), MakeNode("far", "compare.greater_equal"),
                     MakeNode("is", "flow.branch"), MakeNode("out", "function.return", {{"found", true}}),
                     MakeNode("after", "debug.log", {{"text", "after"}})}),
        Json::array({Wire("in.then", "seq.exec"), Wire("seq.then1", "each.exec"), Wire("seq.then2", "after.exec"),
                     Wire("all.result", "each.list"), Wire("each.body", "look.exec"), Wire("look.then", "is.exec"),
                     Wire("each.index", "far.a"), Wire("in.limit", "far.b"), Wire("far.result", "is.condition"),
                     Wire("is.true", "out.exec"), Wire("each.index", "out.place")}));
}

} // namespace

TEST_CASE("Script functions: inputs, outputs, defaults and fresh locals")
{
    // bump(by = 5): runs = runs + 1; n = n + by; returns n. n starts at 100 each call.
    const Json bump = MakeFunction(
        "bump", Json::array({Port("by", "int", 5)}), Json::array({Port("n", "int")}),
        Json::array({MakeNode("runs", "var.get", {}, "runs"), MakeNode("more", "math.add", {{"b", 1}}),
                     MakeNode("setRuns", "var.set", {}, "runs"), MakeNode("n", "var.get", {}, "n"),
                     MakeNode("sum", "math.add"), MakeNode("setN", "var.set", {}, "n"),
                     MakeNode("out", "function.return")}),
        Json::array({Wire("in.then", "setRuns.exec"), Wire("runs.value", "more.a"), Wire("more.result", "setRuns.value"),
                     Wire("setRuns.then", "setN.exec"), Wire("n.value", "sum.a"), Wire("in.by", "sum.b"),
                     Wire("sum.result", "setN.value"), Wire("setN.then", "out.exec"), Wire("n.value", "out.n")}),
        Json::array({Port("n", "int", 100)}));
    // Called once with the default, once with 1, and once for each tank.
    Rig rig(WithFunctions(
        MakeGraph(Json::array({MakeNode("s", "event.match_started"), CallOf("a", "bump"), CallOf("b", "bump", {{"by", 1}}),
                               MakeNode("setA", "var.set", {}, "a"), MakeNode("setB", "var.set", {}, "b"),
                               MakeNode("all", "tanks.all"), MakeNode("each", "flow.for_each"), CallOf("c", "bump"),
                               MakeNode("setC", "var.set", {}, "c")}),
                  Json::array({Wire("s.then", "a.exec"), Wire("a.then", "b.exec"), Wire("b.then", "setA.exec"),
                               Wire("a.n", "setA.value"), Wire("setA.then", "setB.exec"), Wire("b.n", "setB.value"),
                               Wire("setB.then", "each.exec"), Wire("all.result", "each.list"),
                               Wire("each.body", "c.exec"), Wire("c.then", "setC.exec"), Wire("c.n", "setC.value")}),
                  Json::array({Var("runs", "int"), Var("a", "int"), Var("b", "int"), Var("c", "int")})),
        Json::array({bump})));
    rig.Start();
    CHECK(rig.errors.empty());
    CHECK(rig.Get("a") == 105); // a's outputs outlive the call to b
    CHECK(rig.Get("b") == 101);
    CHECK(rig.Get("c") == 105); // the third time round the loop too
    CHECK(rig.Get("runs") == 5);
    rig.Start();
    CHECK(rig.Get("a") == 105);
    CHECK(rig.Get("runs") == 10);
}

TEST_CASE("Script functions: a return leaves the loops it is in, and only those")
{
    // For each of three tanks: first(1), then add the answer to a total. The caller's own loop goes on.
    const Json g = WithFunctions(
        MakeGraph(Json::array({MakeNode("s", "event.match_started"), MakeNode("all", "tanks.all"),
                               MakeNode("each", "flow.for_each"), CallOf("find", "first"), MakeNode("t", "var.get", {}, "total"),
                               MakeNode("sum", "math.add"), MakeNode("store", "var.set", {}, "total"),
                               MakeNode("done", "debug.log", {{"text", "done"}}), MakeNode("no", "debug.log", {{"text", "none"}}),
                               MakeNode("ok", "flow.branch")}),
                  Json::array({Wire("s.then", "each.exec"), Wire("all.result", "each.list"), Wire("each.body", "find.exec"),
                               Wire("each.index", "find.limit"), Wire("find.then", "ok.exec"),
                               Wire("find.found", "ok.condition"), Wire("ok.true", "store.exec"), Wire("ok.false", "no.exec"),
                               Wire("t.value", "sum.a"), Wire("find.place", "sum.b"), Wire("sum.result", "store.value"),
                               Wire("each.completed", "done.exec")}),
                  Json::array({Var("total", "int")})),
        Json::array({FirstFunction()}));
    Rig rig(g);
    rig.Start();
    CHECK(rig.errors.empty());
    CHECK(rig.Get("total") == 0 + 1 + 2);
    // One, two and three looks; never the rest of the function's sequence; the caller finishes once.
    CHECK(rig.host.logs == std::vector<std::string>{"loop", "loop", "loop", "loop", "loop", "loop", "done"});

    // A chain that ends without a return carries on in the caller, with nothing left of the last call's outputs.
    Json never = g;
    never["links"][3] = Wire("shift.result", "find.limit"); // limits 1, 3, 5: found, not, not
    never["nodes"].push_back(MakeNode("twice", "math.multiply", {{"b", 2}}));
    never["nodes"].push_back(MakeNode("shift", "math.add", {{"b", 1}}));
    never["links"].push_back(Wire("each.index", "twice.a"));
    never["links"].push_back(Wire("twice.result", "shift.a"));
    Rig late(never);
    late.Start();
    CHECK(late.errors.empty());
    CHECK(late.Get("total") == 1);
    CHECK(late.host.logs == std::vector<std::string>{"loop", "loop", "loop", "loop", "loop", "after", "none", "loop", "loop",
                                                     "loop", "after", "none", "done"});
}

TEST_CASE("Script functions: a function's return leaves its caller's loop alone")
{
    // outer(): for each tank: first(1), log; returns at the second tank.
    const Json outer = MakeFunction(
        "outer", Json::array(), Json::array({Port("n", "int")}),
        Json::array({MakeNode("all", "tanks.all"), MakeNode("each", "flow.for_each"), CallOf("find", "first", {{"limit", 1}}),
                     MakeNode("step", "debug.log", {{"text", "step"}}), MakeNode("second", "compare.equal"),
                     MakeNode("is", "flow.branch"), MakeNode("out", "function.return", {{"n", 42}})}),
        Json::array({Wire("in.then", "each.exec"), Wire("all.result", "each.list"), Wire("each.body", "find.exec"),
                     Wire("find.then", "step.exec"), Wire("step.then", "is.exec"), Wire("each.index", "second.a"),
                     Wire("find.place", "second.b"), Wire("second.result", "is.condition"), Wire("is.true", "out.exec")}));
    Rig rig(WithFunctions(MakeGraph(Json::array({MakeNode("s", "event.match_started"), CallOf("go", "outer"),
                                                 MakeNode("store", "var.set", {}, "n")}),
                                    Json::array({Wire("s.then", "go.exec"), Wire("go.then", "store.exec"),
                                                 Wire("go.n", "store.value")}),
                                    Json::array({Var("n", "int")})),
                          Json::array({outer, FirstFunction()})));
    rig.Start();
    CHECK(rig.errors.empty());
    CHECK(rig.Get("n") == 42);
    CHECK(rig.host.logs == std::vector<std::string>{"loop", "loop", "step", "loop", "loop", "step"});
}

TEST_CASE("Script functions: inputs are read once; pure functions are worked out where used")
{
    // keep(n): x = 50; returns n (what x was when it was called).
    const Json keep = MakeFunction("keep", Json::array({Port("n", "int")}), Json::array({Port("was", "int")}),
                                   Json::array({MakeNode("set", "var.set", {{"value", 50}}, "x"),
                                                MakeNode("out", "function.return")}),
                                   Json::array({Wire("in.then", "set.exec"), Wire("set.then", "out.exec"),
                                                Wire("in.n", "out.was")}));
    // half(v: float) = v * by, where by is a local nothing sets; quarter(v) = half(half(v)).
    const Json half = MakeFunction("half", Json::array({Port("v", "float")}), Json::array({Port("r", "float")}),
                                   Json::array({MakeNode("by", "var.get", {}, "by"), MakeNode("m", "math.multiply"),
                                                MakeNode("out", "function.return")}),
                                   Json::array({Wire("in.v", "m.a"), Wire("by.value", "m.b"), Wire("m.result", "out.r")}),
                                   Json::array({Port("by", "float", 0.5)}), true);
    const Json quarter = MakeFunction("quarter", Json::array({Port("v", "float")}), Json::array({Port("r", "float")}),
                                      Json::array({CallOf("h1", "half"), CallOf("h2", "half"),
                                                   MakeNode("out", "function.return")}),
                                      Json::array({Wire("in.v", "h1.v"), Wire("h1.r", "h2.v"), Wire("h2.r", "out.r")}),
                                      Json::array(), true);
    Rig rig(WithFunctions(
        MakeGraph(Json::array({MakeNode("s", "event.match_started"), MakeNode("x", "var.get", {}, "x"),
                               CallOf("k", "keep"), MakeNode("setWas", "var.set", {}, "was"), CallOf("q", "quarter"),
                               MakeNode("setQ", "var.set", {}, "q")}),
                  Json::array({Wire("s.then", "k.exec"), Wire("x.value", "k.n"), Wire("k.then", "setWas.exec"),
                               Wire("k.was", "setWas.value"), Wire("setWas.then", "setQ.exec"), Wire("x.value", "q.v"),
                               Wire("q.r", "setQ.value")}),
                  Json::array({Var("x", "int", "room", 7), Var("was", "int"), Var("q", "float")})),
        Json::array({keep, half, quarter})));
    rig.Start();
    CHECK(rig.errors.empty());
    CHECK(rig.Get("was") == 7);
    CHECK(rig.Get("x") == 50);
    CHECK(rig.rt.GetVariable(0, "q").f == doctest::Approx(12.5f)); // x as it is by then, an int read as a float
}

TEST_CASE("Script functions: a delay inside keeps each call's values")
{
    // later(who): waits a second, then returns who. The event runs twice before either is due.
    const Json later = MakeFunction("later", Json::array({Port("who", "tank")}), Json::array({Port("name", "string")}),
                                    Json::array({MakeNode("wait", "flow.delay", {{"seconds", 1}}),
                                                 MakeNode("name", "tank.name"), MakeNode("keep", "var.set", {}, "kept"),
                                                 MakeNode("kept", "var.get", {}, "kept"),
                                                 MakeNode("out", "function.return")}),
                                    Json::array({Wire("in.then", "keep.exec"), Wire("in.who", "name.tank"),
                                                 Wire("name.result", "keep.value"), Wire("keep.then", "wait.exec"),
                                                 Wire("wait.then", "out.exec"), Wire("kept.value", "out.name")}),
                                    Json::array({Port("kept", "string")}));
    Rig rig(WithFunctions(MakeGraph(Json::array({MakeNode("s", "event.tank_spawned"), CallOf("l", "later"),
                                                 MakeNode("log", "debug.log")}),
                                    Json::array({Wire("s.then", "l.exec"), Wire("s.tank", "l.who"),
                                                 Wire("l.then", "log.exec"), Wire("l.name", "log.text")})),
                          Json::array({later})));
    rig.rt.BeginTick();
    rig.rt.Raise("event.tank_spawned", {Value::Tank(1)});
    rig.rt.Raise("event.tank_spawned", {Value::Tank(2)});
    CHECK(rig.host.logs.empty());
    CHECK(rig.rt.PendingDelays(0) == 2);
    rig.rt.Update(1.1f);
    CHECK(rig.errors.empty());
    CHECK(rig.host.logs == std::vector<std::string>{"T1", "T2"});
}

TEST_CASE("Script functions: hooks can use them; errors name the call")
{
    // A pure function answers a damage hook, on top of the default.
    const Json more = MakeFunction("more", Json::array({Port("d", "float")}), Json::array({Port("r", "float")}),
                                   Json::array({MakeNode("a", "math.add", {{"b", 1.5}}), MakeNode("out", "function.return")}),
                                   Json::array({Wire("in.d", "a.a"), Wire("a.result", "out.r")}), Json::array(), true);
    Rig hook(WithFunctions(MakeGraph(Json::array({MakeNode("h", "hook.damage"), MakeNode("p", "hook.call_previous"),
                                                  CallOf("m", "more"), MakeNode("r", "hook.return")}),
                                     Json::array({Wire("h.then", "p.exec"), Wire("p.then", "r.exec"), Wire("p.result", "m.d"),
                                                  Wire("m.r", "r.value")})),
                           Json::array({more})));
    hook.host.defaultDamage = 10.0f;
    hook.rt.BeginTick();
    CHECK(hook.rt.Hook("hook.damage", {Value::Tank(1), Value::Tank(2), Value::Number(3.0f)}).f == doctest::Approx(11.5f));

    // A function that runs out of its caller's budget.
    const Json slow = MakeFunction("slow", Json::array(), Json::array(),
                                   Json::array({MakeNode("all", "tanks.all"), MakeNode("each", "flow.for_each"),
                                                MakeNode("log", "debug.log", {{"text", "x"}})}),
                                   Json::array({Wire("in.then", "each.exec"), Wire("all.result", "each.list"),
                                                Wire("each.body", "log.exec")}));
    Rig rig(WithFunctions(MakeGraph(Json::array({MakeNode("s", "event.match_started"), CallOf("go", "slow")}),
                                    Json::array({Wire("s.then", "go.exec")})),
                          Json::array({slow})));
    rig.host.tankCount = 10000;
    rig.Start();
    REQUIRE(rig.errors.size() == 1);
    CHECK(rig.errors[0].node.starts_with("go/"));
    CHECK(rig.errors[0].message.find("instructions in one run") != std::string::npos);
}

TEST_CASE("Script functions: compile errors and size limits")
{
    // Nothing runs this call: it compiles, and does nothing.
    Rig idle(WithFunctions(MakeGraph(Json::array({CallOf("f", "first", {{"limit", 0}})}), Json::array()),
                           Json::array({FirstFunction()})));
    idle.Start();
    CHECK(idle.host.logs.empty());

    // A mistake in a function called twice is said once, with the function's own node id.
    const Json open = MakeFunction("open", Json::array(), Json::array(),
                                   Json::array({MakeNode("door", "mover.start", {{"mover", Guid::Generate().ToString()}})}),
                                   Json::array({Wire("in.then", "door.exec")}));
    const CompileResult bad = Compile(CheckGraph(
        WithFunctions(MakeGraph(Json::array({MakeNode("s", "event.match_started"), CallOf("a", "open"), CallOf("b", "open")}),
                                Json::array({Wire("s.then", "a.exec"), Wire("a.then", "b.exec")})),
                      Json::array({open}))));
    CHECK_FALSE(bad.program);
    REQUIRE(bad.diagnostics.size() == 1);
    CHECK(bad.diagnostics[0].function == "open");
    CHECK(bad.diagnostics[0].node == "door");

    // f0(v) = v + 1; each fN calls the one before twice, so fN adds 2^N.
    auto doubling = [](int levels)
    {
        Json functions = Json::array();
        for (int i = 0; i <= levels; ++i)
        {
            const std::string below = "f" + std::to_string(i - 1);
            const Json ports = Json::array({Port("v", "int")});
            functions.push_back(
                i == 0 ? MakeFunction("f0", ports, ports,
                                      Json::array({MakeNode("a", "math.add", {{"b", 1}}), MakeNode("out", "function.return")}),
                                      Json::array({Wire("in.v", "a.a"), Wire("a.result", "out.v")}), Json::array(), true)
                       : MakeFunction("f" + std::to_string(i), ports, ports,
                                      Json::array({CallOf("a", below), CallOf("b", below), MakeNode("out", "function.return")}),
                                      Json::array({Wire("in.v", "a.v"), Wire("a.v", "b.v"), Wire("b.v", "out.v")}),
                                      Json::array(), true));
        }
        return WithFunctions(
            MakeGraph(Json::array({MakeNode("s", "event.match_started"),
                                   CallOf("top", "f" + std::to_string(levels), {{"v", 0}}), MakeNode("store", "var.set", {}, "n")}),
                      Json::array({Wire("s.then", "store.exec"), Wire("top.v", "store.value")}),
                      Json::array({Var("n", "int")})),
            functions);
    };
    Rig deep(doubling(9)); // 3 + 7 * 2^9 - 4 = 3583 nodes
    deep.Start();
    CHECK(deep.errors.empty());
    CHECK(deep.Get("n") == 512);
    for (const int levels : {10, 200}) // twice as many, and more than could ever be counted
    {
        const CompileResult r = Compile(CheckGraph(doubling(levels)));
        CHECK_FALSE(r.program);
        REQUIRE(r.diagnostics.size() == 1);
        CHECK(r.diagnostics[0].message.find("more than 4096 nodes") != std::string::npos);
    }
    CompileOptions options;
    options.maxLinks = 100;
    CHECK(Compile(CheckGraph(doubling(9)), options).diagnostics.at(0).message.find("links") != std::string::npos);
    options = {};
    options.maxRegisters = 100;
    CHECK(Compile(CheckGraph(doubling(9)), options).diagnostics.at(0).message.find("values") != std::string::npos);
}

TEST_CASE("Damaged scripts that still check run without harm")
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    const auto good = LoadJsonFile(ScriptPath(*dir, "examples/kill_streak"));
    REQUIRE(good);
    const Json functions = WithFunctions(
        MakeGraph(Json::array({MakeNode("s", "event.tick"), MakeNode("all", "tanks.all"), MakeNode("each", "flow.for_each"),
                               CallOf("find", "first"), MakeNode("store", "var.set", {}, "n")}),
                  Json::array({Wire("s.then", "each.exec"), Wire("all.result", "each.list"), Wire("each.body", "find.exec"),
                               Wire("each.index", "find.limit"), Wire("find.then", "store.exec"),
                               Wire("find.place", "store.value")}),
                  Json::array({Var("n", "int")})),
        Json::array({FirstFunction()}));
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
    int ran = 0, ranFunctions = 0;
    for (int round = 0; round < 4000; ++round)
    {
        const bool withFunctions = round >= 2000;
        Json g = withFunctions ? functions : *good;
        for (int e = 0; e < 2; ++e)
        {
            if (withFunctions)
            {
                // Rewire: a link takes an end of another, or goes.
                Json& links = next() % 4 ? g["functions"][0]["links"] : g["links"];
                const std::size_t link = next() % links.size();
                const char* end = next() % 2 ? "from" : "to";
                if (next() % 4)
                {
                    links[link][end] = Json(links[next() % links.size()][end]);
                }
                else
                {
                    links.erase(link);
                }
                continue;
            }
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
        ++(withFunctions ? ranFunctions : ran);
        FakeHost host;
        Runtime rt(host);
        rt.onError = [](const ScriptError& e)
        {
            CHECK_MESSAGE(e.message.find("compiler bug") == std::string::npos, e.Text());
        };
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
    MESSAGE(ranFunctions, " of 2000 damaged scripts with functions still compiled and ran");
    CHECK(ranFunctions > 100);
}
