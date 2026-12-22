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

namespace {

// Inputs as a map: a braced {{"pin", value}} passed as Json is an array under GCC.
using Inputs = std::map<std::string, Json>;

Json node(const std::string& id, const std::string& type, Inputs inputs = {}, Json settings = nullptr)
{
    Json n{{"id", id}, {"type", type}};
    if (!inputs.empty())
        n["inputs"] = Json(inputs);
    if (!settings.is_null())
        n["settings"] = std::move(settings);
    return n;
}

Json wire(const std::string& from, const std::string& to)
{
    return {{"from", from}, {"to", to}};
}

Json graph(Json nodes, Json links, Json variables = Json::array())
{
    return {{"format", 1}, {"name", "test"}, {"variables", variables}, {"nodes", nodes}, {"links", links}};
}

Json var(const std::string& name, const std::string& type, const std::string& scope = "room")
{
    return {{"name", name}, {"type", type}, {"scope", scope}};
}

Json setting(const std::string& variable)
{
    return Json::object({{"variable", variable}});
}

std::string allText(const CheckResult& r)
{
    std::string s;
    for (const auto& d : r.diagnostics)
        s += d.text() + "\n";
    return s;
}

// Checks that a graph fails with an error mentioning `node` and `text`.
void expectError(const Json& g, const std::string& nodeId, const std::string& text)
{
    const CheckResult r = checkGraph(g);
    bool found = false;
    for (const auto& d : r.diagnostics)
        found = found || (d.severity == Diagnostic::Severity::Error && d.node == nodeId &&
                          d.text().find(text) != std::string::npos);
    CHECK_MESSAGE(found, "expected an error on '", nodeId, "' about \"", text, "\", got:\n", allText(r));
}

void expectWarning(const Json& g, const std::string& nodeId, const std::string& text)
{
    const CheckResult r = checkGraph(g);
    bool found = false;
    for (const auto& d : r.diagnostics)
        found = found || (d.severity == Diagnostic::Severity::Warning && d.node == nodeId &&
                          d.text().find(text) != std::string::npos);
    CHECK_MESSAGE(found, "expected a warning on '", nodeId, "' about \"", text, "\", got:\n", allText(r));
}

// An event that adds a literal to a tank's score: a known-good base.
Json scoring()
{
    return graph(Json::array({node("spawned", "event.tank_spawned"), node("add", "score.add_tank", {{"amount", 2}})}),
                 Json::array({wire("spawned.then", "add.exec"), wire("spawned.tank", "add.tank")}));
}

} // namespace

TEST_CASE("Script value types")
{
    for (const char* name : {"exec", "bool", "int", "float", "vec3", "string", "tank", "team", "flag", "entity",
                             "list<tank>", "list<int>"}) {
        const auto t = parseType(name);
        REQUIRE_MESSAGE(t, name);
        CHECK(typeName(*t) == name);
    }
    for (const char* bad : {"", "list<exec>", "list<>", "Tank", "list<list<int>>", "number"})
        CHECK_FALSE_MESSAGE(parseType(bad), bad);

    CHECK(canConvert(types::Int, types::Float));
    CHECK(canConvert(types::Int, types::Team));
    CHECK(canConvert(types::Team, types::Int));
    CHECK_FALSE(canConvert(types::Float, types::Int));
    CHECK_FALSE(canConvert(types::Tank, types::Flag));
    CHECK_FALSE(canConvert(types::listOf(types::Int), types::listOf(types::Float)));

    CHECK_FALSE(checkLiteral(types::Int, 3));
    CHECK(checkLiteral(types::Int, 3.5));
    CHECK(checkLiteral(types::Int, 1e12));
    CHECK_FALSE(checkLiteral(types::Float, 3));
    CHECK(checkLiteral(types::Float, "3"));
    CHECK_FALSE(checkLiteral(types::Team, -1));
    CHECK(checkLiteral(types::Team, 4));
    CHECK_FALSE(checkLiteral(types::Vec3, Json::array({1, 2.5, 3})));
    CHECK(checkLiteral(types::Vec3, Json::array({1, 2})));
    CHECK_FALSE(checkLiteral(types::Entity, "9219079e-80de-41f8-9fe2-152f0bd984fe"));
    CHECK(checkLiteral(types::Entity, "north wall"));
    CHECK(checkLiteral(types::String, std::string(kMaxStringLength + 1, 'x')));
    CHECK(checkLiteral(types::Tank, nullptr)); // tanks only come from links
}

TEST_CASE("The node registry is consistent")
{
    const auto& nodes = nodeRegistry();
    CHECK(nodes.size() > 90);
    std::set<std::string> types;
    for (const NodeDecl& d : nodes) {
        INFO(d.type);
        CHECK(types.insert(d.type).second);
        CHECK(findNode(d.type) == &d);
        CHECK_FALSE(d.description.empty());
        CHECK_FALSE(d.title.empty());
        std::set<std::string> in, out;
        for (const auto& p : d.inputs) {
            CHECK(in.insert(p.name).second);
            if (!p.defaultValue.is_null() && !p.wildcard)
                CHECK_FALSE(checkLiteral(p.type, p.defaultValue));
        }
        for (const auto& p : d.outputs)
            CHECK(out.insert(p.name).second);
        const bool execIn = std::any_of(d.inputs.begin(), d.inputs.end(), [](auto& p) { return p.type.isExec(); });
        const bool execOut =
            std::any_of(d.outputs.begin(), d.outputs.end(), [](auto& p) { return p.type.isExec(); });
        switch (d.kind) {
        case NodeKind::Event:
        case NodeKind::Hook:
            CHECK_FALSE(execIn);
            REQUIRE_FALSE(d.outputs.empty());
            CHECK(d.outputs[0].name == "then");
            CHECK(d.hookResult.has_value() == (d.kind == NodeKind::Hook));
            break;
        case NodeKind::Pure:
            CHECK_FALSE(execIn);
            CHECK_FALSE(execOut);
            break;
        default: CHECK(execIn); break;
        }
        if (!d.wildcardAllowed.empty())
            CHECK(d.hasWildcard());
    }
    CHECK(findNode("no.such") == nullptr);
    const Json exported = registryJson();
    CHECK(exported["nodes"].size() == nodes.size());
    CHECK(describeRegistry().find("event.tank_destroyed") != std::string::npos);
}

TEST_CASE("A good script checks cleanly and types its wildcards")
{
    const CheckResult r = checkGraph(scoring());
    CHECK_MESSAGE(r.ok(), allText(r));
    CHECK(r.diagnostics.empty());
    CHECK(r.graph.nodes.size() == 2);
    CHECK(r.graph.links.size() == 2);
    CHECK(r.graph.nodes[1].owners == std::vector<std::size_t>{0});

    // math.add: an int and a float meet as float; the result feeds a float pin.
    const Json g = graph(
        Json::array({node("spawned", "event.tank_spawned"), node("hp", "tank.health"),
                     node("plus", "math.add", {{"b", 5}}), node("heal", "tank.heal"),
                     node("count", "list.length"), node("all", "tanks.all"), node("bigger", "compare.greater"),
                     node("pick", "flow.branch")}),
        Json::array({wire("spawned.then", "pick.exec"), wire("all.result", "count.list"),
                     wire("count.result", "bigger.a"), wire("hp.max", "bigger.b"),
                     wire("bigger.result", "pick.condition"), wire("pick.true", "heal.exec"),
                     wire("spawned.tank", "hp.tank"), wire("hp.result", "plus.a"), wire("plus.result", "heal.amount"),
                     wire("spawned.tank", "heal.tank")}));
    const CheckResult typed = checkGraph(g);
    REQUIRE_MESSAGE(typed.ok(), allText(typed));
    const Graph& G = typed.graph;
    CHECK(G.nodes[static_cast<std::size_t>(G.findNode("plus"))].wildcard == types::Float);
    CHECK(G.nodes[static_cast<std::size_t>(G.findNode("count"))].wildcard == types::Tank);
    CHECK(G.nodes[static_cast<std::size_t>(G.findNode("bigger"))].wildcard == types::Float);
    // The pure nodes belong to the event that uses them.
    CHECK(G.nodes[static_cast<std::size_t>(G.findNode("all"))].owners == std::vector<std::size_t>{0});

    // A wildcard typed by literals alone.
    const Json lit = graph(Json::array({node("t", "event.timer"), node("eq", "compare.equal", {{"b", "go"}}),
                                        node("br", "flow.branch")}),
                           Json::array({wire("t.then", "br.exec"), wire("t.name", "eq.a"),
                                        wire("eq.result", "br.condition")}));
    const CheckResult lr = checkGraph(lit);
    CHECK_MESSAGE(lr.ok(), allText(lr));
}

TEST_CASE("Variables, hooks and delays")
{
    // Per-tank and room variables, a hook answered through call_previous.
    const Json g = graph(
        Json::array({node("dmg", "hook.damage"), node("prev", "hook.call_previous"), node("half", "math.multiply",
                     {{"b", 0.5}}), node("ret", "hook.return"), node("hits", "var.get", {}, setting("hits")),
                     node("more", "math.add", {{"b", 1}}), node("store", "var.set", {}, setting("hits")),
                     node("seq", "flow.sequence")}),
        Json::array({wire("dmg.then", "seq.exec"), wire("seq.then1", "store.exec"), wire("seq.then2", "prev.exec"),
                     wire("dmg.victim", "hits.tank"), wire("hits.value", "more.a"), wire("more.result", "store.value"),
                     wire("dmg.victim", "store.tank"), wire("prev.then", "ret.exec"), wire("prev.result", "half.a"),
                     wire("half.result", "ret.value")}),
        Json::array({var("hits", "int", "tank")}));
    const CheckResult r = checkGraph(g);
    REQUIRE_MESSAGE(r.ok(), allText(r));
    const Graph& G = r.graph;
    CHECK(G.nodes[static_cast<std::size_t>(G.findNode("prev"))].wildcard == types::Float);
    CHECK(G.nodes[static_cast<std::size_t>(G.findNode("ret"))].wildcard == types::Float);
    CHECK(G.nodes[static_cast<std::size_t>(G.findNode("store"))].wildcard == types::Int);
    CHECK(G.variables[0].scope == VariableScope::Tank);
    CHECK(G.variables[0].initial == 0);

    // A loop through a delay is fine (a repeating chain).
    const Json loop = graph(Json::array({node("start", "event.match_started"), node("wait", "flow.delay"),
                                         node("say", "message.all", {{"text", "tick"}})}),
                            Json::array({wire("start.then", "wait.exec"), wire("wait.then", "say.exec"),
                                         wire("say.then", "wait.exec")}));
    const CheckResult lr = checkGraph(loop);
    CHECK_MESSAGE(lr.ok(), allText(lr));
}

TEST_CASE("Mistakes are reported with their node and pin")
{
    const Json base = scoring();
    auto with = [&](auto&& change) {
        Json g = base;
        change(g);
        return g;
    };

    SUBCASE("file structure")
    {
        CHECK_FALSE(checkGraph(Json::array()).ok());
        CHECK_FALSE(checkGraph(with([](Json& g) { g["format"] = 2; })).ok());
        CHECK_FALSE(checkGraph(with([](Json& g) { g.erase("nodes"); })).ok());
        CHECK_FALSE(checkGraph(with([](Json& g) { g["name"] = ""; })).ok());
        const auto extra = checkGraph(with([](Json& g) { g["editor"] = Json::object({{"zoom", 2}}); }));
        CHECK(extra.ok());
        CHECK(extra.graph.extra["editor"]["zoom"] == 2);
    }
    SUBCASE("nodes")
    {
        expectError(with([](Json& g) { g["nodes"].push_back(node("add", "logic.not")); }), "add", "two nodes");
        expectError(with([](Json& g) { g["nodes"].push_back(node("x", "event.nope")); }), "x", "unknown node type");
        CHECK_FALSE(checkGraph(with([](Json& g) { g["nodes"].push_back(node("bad id", "logic.not")); })).ok());
        expectError(with([](Json& g) { g["nodes"][1]["inputs"]["amount"] = 1.5; }), "add", "whole number");
        expectError(with([](Json& g) { g["nodes"][1]["inputs"]["colour"] = 1; }), "add", "no such input");
        expectError(with([](Json& g) { g["nodes"][1]["inputs"]["exec"] = 1; }), "add", "exec pins take links");
        expectError(with([](Json& g) { g["nodes"].push_back(node("st", "tank.stat", {{"stat", "goals"}})); }), "st",
                    "must be one of");
    }
    SUBCASE("links")
    {
        expectError(with([](Json& g) { g["links"].push_back(wire("spawned.tank", "add.exec")); }), "add",
                    "can't link a data output");
        expectError(with([](Json& g) { g["links"].push_back(wire("spawned.then", "add.amount")); }), "add",
                    "can't link an exec output");
        expectError(with([](Json& g) { g["links"].push_back(wire("add.tank", "add.tank")); }), "add",
                    "is an input");
        expectError(with([](Json& g) { g["links"].push_back(wire("spawned.wheel", "add.tank")); }), "spawned",
                    "no such output");
        expectError(with([](Json& g) {
                        g["nodes"].push_back(node("other", "event.tank_spawned"));
                        g["links"].push_back(wire("other.tank", "add.tank"));
                    }),
                    "add", "takes one link");
        expectError(with([](Json& g) {
                        g["nodes"].push_back(node("log", "debug.log", {{"text", "x"}}));
                        g["links"].push_back(wire("spawned.then", "log.exec"));
                    }),
                    "spawned", "an exec output takes one link");
        CHECK_FALSE(checkGraph(with([](Json& g) { g["links"].push_back(wire("ghost.then", "add.exec")); })).ok());
        CHECK_FALSE(checkGraph(with([](Json& g) { g["links"].push_back(wire("spawned", "add.exec")); })).ok());
        expectWarning(with([](Json& g) { g["links"].push_back(wire("spawned.then", "add.exec")); }), "add",
                      "the same link twice");
    }
    SUBCASE("types")
    {
        expectError(with([](Json& g) {
                        g["nodes"].push_back(node("pos", "tank.position"));
                        g["links"][1] = wire("spawned.tank", "pos.tank");
                        g["links"].push_back(wire("pos.result", "add.tank"));
                    }),
                    "add", "can't take vec3");
        expectError(with([](Json& g) { g["links"].erase(1); }), "add", "needs a link (tank)");
        expectError(graph(Json::array({node("eq", "compare.equal")}), Json::array()), "eq", "can't tell what type");
        expectError(graph(Json::array({node("s", "event.tank_spawned"), node("n", "tank.name"),
                                       node("less", "compare.less"), node("b", "flow.branch")}),
                          Json::array({wire("s.then", "b.exec"), wire("s.tank", "n.tank"), wire("n.result", "less.a"),
                                       wire("less.result", "b.condition")})),
                    "less", "doesn't work on string");
        expectError(graph(Json::array({node("s", "event.tank_spawned"), node("add", "score.add_tank")}),
                          Json::array({wire("s.then", "add.exec"), wire("s.tank", "add.tank"),
                                       wire("s.tank", "add.amount")})),
                    "add", "can't take tank");
    }
    SUBCASE("variables")
    {
        const Json vars = Json::array({var("count", "int"), var("streak", "int", "tank")});
        expectError(graph(Json::array({node("g", "var.get", {}, setting("missing"))}), Json::array(), vars), "g",
                    "no variable named");
        expectError(graph(Json::array({node("g", "var.get")}), Json::array(), vars), "g", "needs \"settings\"");
        expectError(graph(Json::array({node("s", "event.match_started"), node("w", "var.set", {{"value", 1}},
                                                                             setting("streak"))}),
                          Json::array({wire("s.then", "w.exec")}), vars),
                    "w", "per-tank variable");
        expectError(graph(Json::array({node("s", "event.tank_spawned"), node("w", "var.set", {{"value", 1}},
                                                                            setting("count"))}),
                          Json::array({wire("s.then", "w.exec"), wire("s.tank", "w.tank")}), vars),
                    "w", "room variable");
        expectError(graph(Json::array({node("s", "event.match_started"), node("w", "var.set", {{"value", "x"}},
                                                                             setting("count"))}),
                          Json::array({wire("s.then", "w.exec")}), vars),
                    "w", "whole number");
        CHECK_FALSE(checkGraph(graph(Json::array(), Json::array(), Json::array({var("a", "int"), var("a", "int")})))
                        .ok());
        CHECK_FALSE(checkGraph(graph(Json::array(), Json::array(), Json::array({var("a", "exec")}))).ok());
        CHECK_FALSE(
            checkGraph(graph(Json::array(), Json::array(), Json::array({Json{{"name", "a"}, {"type", "int"},
                                                                             {"default", "five"}}})))
                .ok());
    }
    SUBCASE("exec structure")
    {
        expectError(graph(Json::array({node("s", "event.match_started"), node("a", "debug.log", {{"text", "a"}}),
                                       node("b", "debug.log", {{"text", "b"}})}),
                          Json::array({wire("s.then", "a.exec"), wire("a.then", "b.exec"), wire("b.then", "a.exec")})),
                    "a", "exec loop without a delay");
        expectError(graph(Json::array({node("h1", "hook.allow_pickup"), node("h2", "hook.allow_pickup")}),
                          Json::array()),
                    "h2", "handles hook.allow_pickup once");
        expectError(graph(Json::array({node("s", "event.match_started"), node("r", "hook.return", {{"value", true}})}),
                          Json::array({wire("s.then", "r.exec")})),
                    "r", "exactly one hook");
        expectWarning(graph(Json::array({node("a", "debug.log", {{"text", "a"}})}), Json::array()), "a",
                      "no event runs");
        expectWarning(graph(Json::array({node("s", "event.match_started")}), Json::array()), "s",
                      "nothing is connected");
        expectWarning(graph(Json::array({node("h", "hook.allow_pickup"), node("l", "debug.log", {{"text", "x"}})}),
                            Json::array({wire("h.then", "l.exec")})),
                      "h", "never reaches hook.return");
    }
    SUBCASE("values outside their event")
    {
        // A tank from one event used by a node another event runs.
        expectError(graph(Json::array({node("spawned", "event.tank_spawned"), node("start", "event.match_started"),
                                       node("add", "score.add_tank")}),
                          Json::array({wire("start.then", "add.exec"), wire("spawned.tank", "add.tank")})),
                    "add", "only exists while 'spawned' runs");
        // A value that depends on itself.
        expectError(graph(Json::array({node("s", "event.tick"), node("a", "math.add"), node("b", "math.add"),
                                       node("heal", "tank.heal")}),
                          Json::array({wire("a.result", "b.a"), wire("b.result", "a.a"), wire("s.dt", "a.b"),
                                       wire("s.dt", "b.b")})),
                    "a", "depend on themselves");
    }
}

TEST_CASE("Entity ids can be checked against a map")
{
    const Guid door = Guid::generate();
    const Json g = graph(Json::array({node("s", "event.match_started"),
                                      node("open", "mover.start", {{"mover", door.toString()}})}),
                         Json::array({wire("s.then", "open.exec")}));
    CHECK(checkGraph(g).ok());
    CheckOptions options;
    options.entityExists = [&](const Guid& id) { return id == door; };
    CHECK(checkGraph(g, options).ok());
    options.entityExists = [](const Guid&) { return false; };
    const CheckResult r = checkGraph(g, options);
    CHECK_FALSE(r.ok());
    CHECK(allText(r).find("no entity") != std::string::npos);
}

TEST_CASE("Shipped scripts check cleanly; listing and diagram")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    int checked = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(*dir / "scripts")) {
        if (entry.path().extension() != ".json")
            continue;
        const CheckResult r = loadGraphFile(entry.path());
        INFO(entry.path().string());
        CHECK_MESSAGE(r.ok(), allText(r));
        CHECK_MESSAGE(r.warnings() == 0, allText(r));
        ++checked;
    }
    CHECK(checked > 0);

    const CheckResult r = loadGraphFile(scriptPath(*dir, "examples/kill_streak"));
    REQUIRE(r.ok());
    const std::string text = describeGraph(r.graph);
    CHECK(text.find("on Tank destroyed [destroyed]") != std::string::npos);
    CHECK(text.find("Set variable [store] streak") != std::string::npos);
    CHECK(text.find("math.add(a: var streak[destroyed.killer], b: 1)") != std::string::npos);
    const std::string html = graphDiagramHtml(r.graph, r.diagnostics);
    CHECK(html.find("<svg") != std::string::npos);
    for (const Node& n : r.graph.nodes)
        CHECK(html.find("<title>" + n.id + " (" + n.type + ")") != std::string::npos);

    CHECK(isValidScriptName("modes/ctf"));
    CHECK(isValidScriptName("examples/kill_streak"));
    for (const char* bad : {"", "/abs", "a//b", "a/", "../x", "a.json", "a b", "C:x"})
        CHECK_FALSE_MESSAGE(isValidScriptName(bad), bad);
}

TEST_CASE("Damaged scripts are refused, never crash the checker")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    const auto good = loadJsonFile(scriptPath(*dir, "examples/kill_streak"));
    REQUIRE(good);
    std::uint32_t rng = 12345;
    auto next = [&] {
        rng = rng * 1664525u + 1013904223u;
        return rng >> 8;
    };
    const Json replacements[] = {nullptr, 0, -1, 1.5, "x", "a.b", Json::array(), Json::object(), true,
                                 Json::array({1, 2, 3}), "list<tank>", "event.tick"};
    int refused = 0;
    for (int round = 0; round < 3000; ++round) {
        Json g = *good;
        const int edits = 1 + static_cast<int>(next() % 3);
        for (int e = 0; e < edits; ++e) {
            // Pick a random value somewhere in the document and replace or remove it.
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
        const CheckResult r = checkGraph(g);
        refused += r.ok() ? 0 : 1;
        (void)describeGraph(r.graph);
        (void)graphDiagramHtml(r.graph, r.diagnostics);
    }
    MESSAGE(refused, " of 3000 damaged scripts refused");
    CHECK(refused > 1000);
}
