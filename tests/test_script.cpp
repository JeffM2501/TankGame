// Node-graph scripts (Phase 7 milestone 1): value types, the node registry,
// the file format, checking (each kind of mistake is reported with its node
// and pin), the readable listing and diagram, and damaged input.

#include "core/Json.h"
#include "core/Paths.h"
#include "script/Describe.h"
#include "script/Graph.h"

#include <doctest/doctest.h>

#include <map>
#include <set>

using namespace tg;
using namespace tg::script;

namespace
{

// Inputs as a map: a braced {{"pin", value}} passed as Json is an array under GCC.
using Inputs = std::map<std::string, Json>;

Json MakeNode(const std::string& id, const std::string& type, Inputs inputs = {}, Json settings = nullptr)
{
    Json n{{"id", id}, {"type", type}};
    if (!inputs.empty())
    {
        n["inputs"] = Json(inputs);
    }
    if (!settings.is_null())
    {
        n["settings"] = std::move(settings);
    }
    return n;
}

Json Wire(const std::string& from, const std::string& to)
{
    return {{"from", from}, {"to", to}};
}

Json MakeGraph(Json nodes, Json links, Json variables = Json::array())
{
    return {{"format", 1}, {"name", "test"}, {"variables", variables}, {"nodes", nodes}, {"links", links}};
}

Json Var(const std::string& name, const std::string& type, const std::string& scope = "room")
{
    return {{"name", name}, {"type", type}, {"scope", scope}};
}

Json Setting(const std::string& variable)
{
    return Json::object({{"variable", variable}});
}

std::string AllText(const CheckResult& r)
{
    std::string s;
    for (const auto& d : r.diagnostics)
    {
        s += d.Text() + "\n";
    }
    return s;
}

// Checks that a graph fails with an error mentioning `node` and `text`.
void ExpectError(const Json& g, const std::string& nodeId, const std::string& text)
{
    const CheckResult r = CheckGraph(g);
    bool found = false;
    for (const auto& d : r.diagnostics)
    {
        found = found || (d.severity == Diagnostic::Severity::FAILURE && d.node == nodeId &&
                          d.Text().find(text) != std::string::npos);
    }
    CHECK_MESSAGE(found, "expected an error on '", nodeId, "' about \"", text, "\", got:\n", AllText(r));
}

void ExpectWarning(const Json& g, const std::string& nodeId, const std::string& text)
{
    const CheckResult r = CheckGraph(g);
    bool found = false;
    for (const auto& d : r.diagnostics)
    {
        found = found || (d.severity == Diagnostic::Severity::WARNING && d.node == nodeId &&
                          d.Text().find(text) != std::string::npos);
    }
    CHECK_MESSAGE(found, "expected a warning on '", nodeId, "' about \"", text, "\", got:\n", AllText(r));
}

// An event that adds a literal to a tank's score: a known-good base.
Json Scoring()
{
    return MakeGraph(
        Json::array({MakeNode("spawned", "event.tank_spawned"), MakeNode("add", "score.add_tank", {{"amount", 2}})}),
        Json::array({Wire("spawned.then", "add.exec"), Wire("spawned.tank", "add.tank")}));
}

} // namespace

TEST_CASE("Script value types")
{
    for (const char* name : {"exec", "bool", "int", "float", "vec3", "string", "tank", "team", "flag", "entity",
                             "list<tank>", "list<int>"})
    {
        const auto t = ParseType(name);
        REQUIRE_MESSAGE(t, name);
        CHECK(TypeName(*t) == name);
    }
    for (const char* bad : {"", "list<exec>", "list<>", "Tank", "list<list<int>>", "number"})
    {
        CHECK_FALSE_MESSAGE(ParseType(bad), bad);
    }

    CHECK(CanConvert(types::INT, types::FLOAT));
    CHECK(CanConvert(types::INT, types::TEAM));
    CHECK(CanConvert(types::TEAM, types::INT));
    CHECK_FALSE(CanConvert(types::FLOAT, types::INT));
    CHECK_FALSE(CanConvert(types::TANK, types::FLAG));
    CHECK_FALSE(CanConvert(types::ListOf(types::INT), types::ListOf(types::FLOAT)));

    CHECK_FALSE(CheckLiteral(types::INT, 3));
    CHECK(CheckLiteral(types::INT, 3.5));
    CHECK(CheckLiteral(types::INT, 1e12));
    CHECK_FALSE(CheckLiteral(types::FLOAT, 3));
    CHECK(CheckLiteral(types::FLOAT, "3"));
    CHECK_FALSE(CheckLiteral(types::TEAM, -1));
    CHECK(CheckLiteral(types::TEAM, 4));
    CHECK_FALSE(CheckLiteral(types::VEC3, Json::array({1, 2.5, 3})));
    CHECK(CheckLiteral(types::VEC3, Json::array({1, 2})));
    CHECK_FALSE(CheckLiteral(types::ENTITY, "9219079e-80de-41f8-9fe2-152f0bd984fe"));
    CHECK(CheckLiteral(types::ENTITY, "north wall"));
    CHECK(CheckLiteral(types::STRING, std::string(MAX_STRING_LENGTH + 1, 'x')));
    CHECK(CheckLiteral(types::TANK, nullptr)); // tanks only come from links
}

TEST_CASE("The node registry is consistent")
{
    const auto& nodes = NodeRegistry();
    CHECK(nodes.size() > 90);
    std::set<std::string> types;
    for (const NodeDecl& d : nodes)
    {
        INFO(d.type);
        CHECK(types.insert(d.type).second);
        CHECK(FindNode(d.type) == &d);
        CHECK_FALSE(d.description.empty());
        CHECK_FALSE(d.title.empty());
        std::set<std::string> in, out;
        for (const auto& p : d.inputs)
        {
            CHECK(in.insert(p.name).second);
            if (!p.defaultValue.is_null() && !p.wildcard)
            {
                CHECK_FALSE(CheckLiteral(p.type, p.defaultValue));
            }
        }
        for (const auto& p : d.outputs)
        {
            CHECK(out.insert(p.name).second);
        }
        const bool execIn = std::any_of(d.inputs.begin(), d.inputs.end(),
                                        [](auto& p)
                                        {
                                            return p.type.IsExec();
                                        });
        const bool execOut = std::any_of(d.outputs.begin(), d.outputs.end(),
                                         [](auto& p)
                                         {
                                             return p.type.IsExec();
                                         });
        switch (d.kind)
        {
        case NodeKind::EVENT:
        case NodeKind::HOOK:
            CHECK_FALSE(execIn);
            REQUIRE_FALSE(d.outputs.empty());
            CHECK(d.outputs[0].name == "then");
            CHECK(d.hookResult.has_value() == (d.kind == NodeKind::HOOK));
            break;
        case NodeKind::PURE_VALUE:
            CHECK_FALSE(execIn);
            CHECK_FALSE(execOut);
            break;
        default:
            CHECK(execIn);
            break;
        }
        if (!d.wildcardAllowed.empty())
        {
            CHECK(d.HasWildcard());
        }
    }
    CHECK(FindNode("no.such") == nullptr);
    const Json exported = RegistryJson();
    CHECK(exported["nodes"].size() == nodes.size());
    CHECK(DescribeRegistry().find("event.tank_destroyed") != std::string::npos);
}

TEST_CASE("A good script checks cleanly and types its wildcards")
{
    const CheckResult r = CheckGraph(Scoring());
    CHECK_MESSAGE(r.Ok(), AllText(r));
    CHECK(r.diagnostics.empty());
    CHECK(r.graph.nodes.size() == 2);
    CHECK(r.graph.links.size() == 2);
    CHECK(r.graph.nodes[1].owners == std::vector<std::size_t>{0});

    // math.add: an int and a float meet as float; the result feeds a float pin.
    const Json g = MakeGraph(Json::array({MakeNode("spawned", "event.tank_spawned"), MakeNode("hp", "tank.health"),
                                          MakeNode("plus", "math.add", {{"b", 5}}), MakeNode("heal", "tank.heal"),
                                          MakeNode("count", "list.length"), MakeNode("all", "tanks.all"),
                                          MakeNode("bigger", "compare.greater"), MakeNode("pick", "flow.branch")}),
                             Json::array({Wire("spawned.then", "pick.exec"), Wire("all.result", "count.list"),
                                          Wire("count.result", "bigger.a"), Wire("hp.max", "bigger.b"),
                                          Wire("bigger.result", "pick.condition"), Wire("pick.true", "heal.exec"),
                                          Wire("spawned.tank", "hp.tank"), Wire("hp.result", "plus.a"),
                                          Wire("plus.result", "heal.amount"), Wire("spawned.tank", "heal.tank")}));
    const CheckResult typed = CheckGraph(g);
    REQUIRE_MESSAGE(typed.Ok(), AllText(typed));
    const Graph& graph = typed.graph;
    CHECK(graph.nodes[static_cast<std::size_t>(graph.FindNode("plus"))].wildcard == types::FLOAT);
    CHECK(graph.nodes[static_cast<std::size_t>(graph.FindNode("count"))].wildcard == types::TANK);
    CHECK(graph.nodes[static_cast<std::size_t>(graph.FindNode("bigger"))].wildcard == types::FLOAT);
    // The pure nodes belong to the event that uses them.
    CHECK(graph.nodes[static_cast<std::size_t>(graph.FindNode("all"))].owners == std::vector<std::size_t>{0});

    // A wildcard typed by literals alone.
    const Json lit =
        MakeGraph(Json::array({MakeNode("t", "event.timer"), MakeNode("eq", "compare.equal", {{"b", "go"}}),
                               MakeNode("br", "flow.branch")}),
                  Json::array({Wire("t.then", "br.exec"), Wire("t.name", "eq.a"), Wire("eq.result", "br.condition")}));
    const CheckResult lr = CheckGraph(lit);
    CHECK_MESSAGE(lr.Ok(), AllText(lr));
}

TEST_CASE("Variables, hooks and delays")
{
    // Per-tank and room variables, a hook answered through call_previous.
    const Json g = MakeGraph(
        Json::array({MakeNode("dmg", "hook.damage"), MakeNode("prev", "hook.call_previous"),
                     MakeNode("half", "math.multiply", {{"b", 0.5}}), MakeNode("ret", "hook.return"),
                     MakeNode("hits", "var.get", {}, Setting("hits")), MakeNode("more", "math.add", {{"b", 1}}),
                     MakeNode("store", "var.set", {}, Setting("hits")), MakeNode("seq", "flow.sequence")}),
        Json::array({Wire("dmg.then", "seq.exec"), Wire("seq.then1", "store.exec"), Wire("seq.then2", "prev.exec"),
                     Wire("dmg.victim", "hits.tank"), Wire("hits.value", "more.a"), Wire("more.result", "store.value"),
                     Wire("dmg.victim", "store.tank"), Wire("prev.then", "ret.exec"), Wire("prev.result", "half.a"),
                     Wire("half.result", "ret.value")}),
        Json::array({Var("hits", "int", "tank")}));
    const CheckResult r = CheckGraph(g);
    REQUIRE_MESSAGE(r.Ok(), AllText(r));
    const Graph& graph = r.graph;
    CHECK(graph.nodes[static_cast<std::size_t>(graph.FindNode("prev"))].wildcard == types::FLOAT);
    CHECK(graph.nodes[static_cast<std::size_t>(graph.FindNode("ret"))].wildcard == types::FLOAT);
    CHECK(graph.nodes[static_cast<std::size_t>(graph.FindNode("store"))].wildcard == types::INT);
    CHECK(graph.variables[0].scope == VariableScope::TANK);
    CHECK(graph.variables[0].initial == 0);

    // A loop through a delay is fine (a repeating chain).
    const Json loop = MakeGraph(
        Json::array({MakeNode("start", "event.match_started"), MakeNode("wait", "flow.delay"),
                     MakeNode("say", "message.all", {{"text", "tick"}})}),
        Json::array({Wire("start.then", "wait.exec"), Wire("wait.then", "say.exec"), Wire("say.then", "wait.exec")}));
    const CheckResult lr = CheckGraph(loop);
    CHECK_MESSAGE(lr.Ok(), AllText(lr));
}

TEST_CASE("Mistakes are reported with their node and pin")
{
    const Json base = Scoring();
    auto with = [&](auto&& change)
    {
        Json g = base;
        change(g);
        return g;
    };

    SUBCASE("file structure")
    {
        CHECK_FALSE(CheckGraph(Json::array()).Ok());
        CHECK_FALSE(CheckGraph(with(
                                   [](Json& g)
                                   {
                                       g["format"] = 2;
                                   }))
                        .Ok());
        CHECK_FALSE(CheckGraph(with(
                                   [](Json& g)
                                   {
                                       g.erase("nodes");
                                   }))
                        .Ok());
        CHECK_FALSE(CheckGraph(with(
                                   [](Json& g)
                                   {
                                       g["name"] = "";
                                   }))
                        .Ok());
        const auto extra = CheckGraph(with(
            [](Json& g)
            {
                g["editor"] = Json::object({{"zoom", 2}});
            }));
        CHECK(extra.Ok());
        CHECK(extra.graph.extra["editor"]["zoom"] == 2);
    }
    SUBCASE("nodes")
    {
        ExpectError(with(
                        [](Json& g)
                        {
                            g["nodes"].push_back(MakeNode("add", "logic.not"));
                        }),
                    "add", "two nodes");
        ExpectError(with(
                        [](Json& g)
                        {
                            g["nodes"].push_back(MakeNode("x", "event.nope"));
                        }),
                    "x", "unknown node type");
        CHECK_FALSE(CheckGraph(with(
                                   [](Json& g)
                                   {
                                       g["nodes"].push_back(MakeNode("bad id", "logic.not"));
                                   }))
                        .Ok());
        ExpectError(with(
                        [](Json& g)
                        {
                            g["nodes"][1]["inputs"]["amount"] = 1.5;
                        }),
                    "add", "whole number");
        ExpectError(with(
                        [](Json& g)
                        {
                            g["nodes"][1]["inputs"]["colour"] = 1;
                        }),
                    "add", "no such input");
        ExpectError(with(
                        [](Json& g)
                        {
                            g["nodes"][1]["inputs"]["exec"] = 1;
                        }),
                    "add", "exec pins take links");
        ExpectError(with(
                        [](Json& g)
                        {
                            g["nodes"].push_back(MakeNode("st", "tank.stat", {{"stat", "goals"}}));
                        }),
                    "st", "must be one of");
    }
    SUBCASE("links")
    {
        ExpectError(with(
                        [](Json& g)
                        {
                            g["links"].push_back(Wire("spawned.tank", "add.exec"));
                        }),
                    "add", "can't link a data output");
        ExpectError(with(
                        [](Json& g)
                        {
                            g["links"].push_back(Wire("spawned.then", "add.amount"));
                        }),
                    "add", "can't link an exec output");
        ExpectError(with(
                        [](Json& g)
                        {
                            g["links"].push_back(Wire("add.tank", "add.tank"));
                        }),
                    "add", "is an input");
        ExpectError(with(
                        [](Json& g)
                        {
                            g["links"].push_back(Wire("spawned.wheel", "add.tank"));
                        }),
                    "spawned", "no such output");
        ExpectError(with(
                        [](Json& g)
                        {
                            g["nodes"].push_back(MakeNode("other", "event.tank_spawned"));
                            g["links"].push_back(Wire("other.tank", "add.tank"));
                        }),
                    "add", "takes one link");
        ExpectError(with(
                        [](Json& g)
                        {
                            g["nodes"].push_back(MakeNode("log", "debug.log", {{"text", "x"}}));
                            g["links"].push_back(Wire("spawned.then", "log.exec"));
                        }),
                    "spawned", "an exec output takes one link");
        CHECK_FALSE(CheckGraph(with(
                                   [](Json& g)
                                   {
                                       g["links"].push_back(Wire("ghost.then", "add.exec"));
                                   }))
                        .Ok());
        CHECK_FALSE(CheckGraph(with(
                                   [](Json& g)
                                   {
                                       g["links"].push_back(Wire("spawned", "add.exec"));
                                   }))
                        .Ok());
        ExpectWarning(with(
                          [](Json& g)
                          {
                              g["links"].push_back(Wire("spawned.then", "add.exec"));
                          }),
                      "add", "the same link twice");
    }
    SUBCASE("types")
    {
        ExpectError(with(
                        [](Json& g)
                        {
                            g["nodes"].push_back(MakeNode("pos", "tank.position"));
                            g["links"][1] = Wire("spawned.tank", "pos.tank");
                            g["links"].push_back(Wire("pos.result", "add.tank"));
                        }),
                    "add", "can't take vec3");
        ExpectError(with(
                        [](Json& g)
                        {
                            g["links"].erase(1);
                        }),
                    "add", "needs a link (tank)");
        ExpectError(MakeGraph(Json::array({MakeNode("eq", "compare.equal")}), Json::array()), "eq",
                    "can't tell what type");
        ExpectError(MakeGraph(Json::array({MakeNode("s", "event.tank_spawned"), MakeNode("n", "tank.name"),
                                           MakeNode("less", "compare.less"), MakeNode("b", "flow.branch")}),
                              Json::array({Wire("s.then", "b.exec"), Wire("s.tank", "n.tank"),
                                           Wire("n.result", "less.a"), Wire("less.result", "b.condition")})),
                    "less", "doesn't work on string");
        ExpectError(MakeGraph(Json::array({MakeNode("s", "event.tank_spawned"), MakeNode("add", "score.add_tank")}),
                              Json::array({Wire("s.then", "add.exec"), Wire("s.tank", "add.tank"),
                                           Wire("s.tank", "add.amount")})),
                    "add", "can't take tank");
    }
    SUBCASE("variables")
    {
        const Json vars = Json::array({Var("count", "int"), Var("streak", "int", "tank")});
        ExpectError(MakeGraph(Json::array({MakeNode("g", "var.get", {}, Setting("missing"))}), Json::array(), vars),
                    "g", "no variable named");
        ExpectError(MakeGraph(Json::array({MakeNode("g", "var.get")}), Json::array(), vars), "g", "needs \"settings\"");
        ExpectError(MakeGraph(Json::array({MakeNode("s", "event.match_started"),
                                           MakeNode("w", "var.set", {{"value", 1}}, Setting("streak"))}),
                              Json::array({Wire("s.then", "w.exec")}), vars),
                    "w", "per-tank variable");
        ExpectError(MakeGraph(Json::array({MakeNode("s", "event.tank_spawned"),
                                           MakeNode("w", "var.set", {{"value", 1}}, Setting("count"))}),
                              Json::array({Wire("s.then", "w.exec"), Wire("s.tank", "w.tank")}), vars),
                    "w", "room variable");
        ExpectError(MakeGraph(Json::array({MakeNode("s", "event.match_started"),
                                           MakeNode("w", "var.set", {{"value", "x"}}, Setting("count"))}),
                              Json::array({Wire("s.then", "w.exec")}), vars),
                    "w", "whole number");
        CHECK_FALSE(
            CheckGraph(MakeGraph(Json::array(), Json::array(), Json::array({Var("a", "int"), Var("a", "int")}))).Ok());
        CHECK_FALSE(CheckGraph(MakeGraph(Json::array(), Json::array(), Json::array({Var("a", "exec")}))).Ok());
        CHECK_FALSE(CheckGraph(MakeGraph(Json::array(), Json::array(),
                                         Json::array({Json{{"name", "a"}, {"type", "int"}, {"default", "five"}}})))
                        .Ok());
    }
    SUBCASE("exec structure")
    {
        ExpectError(
            MakeGraph(Json::array({MakeNode("s", "event.match_started"), MakeNode("a", "debug.log", {{"text", "a"}}),
                                   MakeNode("b", "debug.log", {{"text", "b"}})}),
                      Json::array({Wire("s.then", "a.exec"), Wire("a.then", "b.exec"), Wire("b.then", "a.exec")})),
            "a", "exec loop without a delay");
        ExpectError(MakeGraph(Json::array({MakeNode("h1", "hook.allow_pickup"), MakeNode("h2", "hook.allow_pickup")}),
                              Json::array()),
                    "h2", "handles hook.allow_pickup once");
        ExpectError(MakeGraph(Json::array({MakeNode("s", "event.match_started"),
                                           MakeNode("r", "hook.return", {{"value", true}})}),
                              Json::array({Wire("s.then", "r.exec")})),
                    "r", "exactly one hook");
        ExpectWarning(MakeGraph(Json::array({MakeNode("a", "debug.log", {{"text", "a"}})}), Json::array()), "a",
                      "no event runs");
        ExpectWarning(MakeGraph(Json::array({MakeNode("s", "event.match_started")}), Json::array()), "s",
                      "nothing is connected");
        ExpectWarning(
            MakeGraph(Json::array({MakeNode("h", "hook.allow_pickup"), MakeNode("l", "debug.log", {{"text", "x"}})}),
                      Json::array({Wire("h.then", "l.exec")})),
            "h", "never reaches hook.return");
    }
    SUBCASE("values outside their event")
    {
        // A tank from one event used by a node another event runs.
        ExpectError(
            MakeGraph(Json::array({MakeNode("spawned", "event.tank_spawned"), MakeNode("start", "event.match_started"),
                                   MakeNode("add", "score.add_tank")}),
                      Json::array({Wire("start.then", "add.exec"), Wire("spawned.tank", "add.tank")})),
            "add", "only exists while 'spawned' runs");
        // A value that depends on itself.
        ExpectError(MakeGraph(Json::array({MakeNode("s", "event.tick"), MakeNode("a", "math.add"),
                                           MakeNode("b", "math.add"), MakeNode("heal", "tank.heal")}),
                              Json::array({Wire("a.result", "b.a"), Wire("b.result", "a.a"), Wire("s.dt", "a.b"),
                                           Wire("s.dt", "b.b")})),
                    "a", "depend on themselves");
    }
}

TEST_CASE("Entity ids can be checked against a map")
{
    const Guid door = Guid::Generate();
    const Json g = MakeGraph(Json::array({MakeNode("s", "event.match_started"),
                                          MakeNode("open", "mover.start", {{"mover", door.ToString()}})}),
                             Json::array({Wire("s.then", "open.exec")}));
    CHECK(CheckGraph(g).Ok());
    CheckOptions options;
    options.entityExists = [&](const Guid& id)
    {
        return id == door;
    };
    CHECK(CheckGraph(g, options).Ok());
    options.entityExists = [](const Guid&)
    {
        return false;
    };
    const CheckResult r = CheckGraph(g, options);
    CHECK_FALSE(r.Ok());
    CHECK(AllText(r).find("no entity") != std::string::npos);
}

TEST_CASE("Shipped scripts check cleanly; listing and diagram")
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    int checked = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(*dir / "scripts"))
    {
        if (entry.path().extension() != ".json")
        {
            continue;
        }
        const CheckResult r = LoadGraphFile(entry.path());
        INFO(entry.path().string());
        CHECK_MESSAGE(r.Ok(), AllText(r));
        CHECK_MESSAGE(r.Warnings() == 0, AllText(r));
        ++checked;
    }
    CHECK(checked > 0);

    const CheckResult r = LoadGraphFile(ScriptPath(*dir, "examples/kill_streak"));
    REQUIRE(r.Ok());
    const std::string text = DescribeGraph(r.graph);
    CHECK(text.find("on Tank destroyed [destroyed]") != std::string::npos);
    CHECK(text.find("Set variable [store] streak") != std::string::npos);
    CHECK(text.find("math.add(a: var streak[destroyed.killer], b: 1)") != std::string::npos);
    const std::string html = GraphDiagramHtml(r.graph, r.diagnostics);
    CHECK(html.find("<svg") != std::string::npos);
    for (const Node& n : r.graph.nodes)
    {
        CHECK(html.find("<title>" + n.id + " (" + n.type + ")") != std::string::npos);
    }

    CHECK(IsValidScriptName("modes/ctf"));
    CHECK(IsValidScriptName("examples/kill_streak"));
    for (const char* bad : {"", "/abs", "a//b", "a/", "../x", "a.json", "a b", "C:x"})
    {
        CHECK_FALSE_MESSAGE(IsValidScriptName(bad), bad);
    }
}

TEST_CASE("Damaged scripts are refused, never crash the checker")
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    const auto good = LoadJsonFile(ScriptPath(*dir, "examples/kill_streak"));
    REQUIRE(good);
    std::uint32_t rng = 12345;
    auto next = [&]
    {
        rng = rng * 1664525u + 1013904223u;
        return rng >> 8;
    };
    const Json replacements[] = {
        nullptr,      0,           -1, 1.5, "x", "a.b", Json::array(), Json::object(), true, Json::array({1, 2, 3}),
        "list<tank>", "event.tick"};
    int refused = 0;
    for (int round = 0; round < 3000; ++round)
    {
        Json g = *good;
        const int edits = 1 + static_cast<int>(next() % 3);
        for (int e = 0; e < edits; ++e)
        {
            // Pick a random value somewhere in the document and replace or remove it.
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
        const CheckResult r = CheckGraph(g);
        refused += r.Ok() ? 0 : 1;
        (void)DescribeGraph(r.graph);
        (void)GraphDiagramHtml(r.graph, r.diagnostics);
    }
    MESSAGE(refused, " of 3000 damaged scripts refused");
    CHECK(refused > 1000);
}
