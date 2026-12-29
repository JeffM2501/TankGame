// The editor's edits to script functions: editing inside one, changing a
// signature with every call following, and turning part of a graph into a
// function without changing what the script does.

#include "core/Paths.h"
#include "edit/FunctionEdits.h"
#include "script/Program.h"
#include "script/Runtime.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <functional>
#include <random>
#include <set>

using namespace tg;
using namespace tg::edit;

namespace
{

MapDocument Open(const std::string& name)
{
    const auto dir = FindDataDir();
    REQUIRE(dir.has_value());
    std::string error;
    auto doc = MapDocument::Load(*dir / "scripts" / (name + ".json"), &error);
    REQUIRE_MESSAGE(doc.has_value(), error);
    doc->SetImportLoader(script::ImportsFrom(*dir));
    return *doc;
}

// Team deathmatch with the shared function it imports as its own.
MapDocument OpenInlined()
{
    MapDocument doc = Open("modes/tdm");
    REQUIRE(GraphImports(doc.GetJson()) == std::vector<std::string>{"team_leader"});
    const DocJson functions = Open("functions/team_leader").GetJson()["functions"];
    REQUIRE(doc.ApplyAsLoaded(
        {DocEdit::Remove(DocPointer("/imports")), DocEdit::Set(DocPointer("/functions"), functions)}));
    return doc;
}

MapDocument Blank()
{
    return *MapDocument::FromText(BlankGraph("Test").dump(), nullptr);
}

void Do(MapDocument& doc, const GraphEdits& e)
{
    REQUIRE_MESSAGE(e.Ok(), e.error);
    REQUIRE(doc.Apply("edit", e.edits));
}

std::string Add(MapDocument& doc, const std::string& function, const std::string& type, const std::string& subject = {})
{
    std::string id;
    Do(doc, AddGraphNode(GraphRef(doc, function), type, {0, 0}, &id, subject));
    return id;
}

void AddLink(MapDocument& doc, const std::string& function, const std::string& a, const std::string& b)
{
    CAPTURE(a);
    CAPTURE(b);
    Do(doc, LinkGraphPins(GraphRef(doc, function), *ParseGraphPin(a), *ParseGraphPin(b)));
}

std::string Errors(const MapDocument& doc)
{
    std::string text;
    for (const script::Diagnostic& d : CheckGraphDocument(doc).diagnostics)
    {
        text += d.severity == script::Diagnostic::Severity::FAILURE ? d.Text() + "\n" : "";
    }
    return text;
}

bool HasLink(const GraphRef& graph, const std::string& from, const std::string& to)
{
    for (const DocJson& l : GraphLinks(graph))
    {
        if (l["from"] == from && l["to"] == to)
        {
            return true;
        }
    }
    return false;
}

std::string Hold(const ExtractedFunction& e) // why it was refused
{
    CHECK_FALSE(e.edits.Ok());
    return e.edits.error;
}

// A game whose answers depend on what is asked and on how many actions came
// before, so a value read at another moment shows up in the actions' inputs.
struct EchoHost : script::Host
{
    std::uint64_t salt = 0;
    std::uint64_t actions = 0;
    std::vector<std::string> log;

    static std::string Show(script::ValueType t, const script::Value& v)
    {
        if (t.list)
        {
            std::string s = "[";
            for (std::size_t i = 0; i < v.Size(); ++i)
            {
                s += Show({t.base, false}, (*v.list)[i]) + " ";
            }
            return s + "]";
        }
        switch (t.base)
        {
        case script::BaseType::FLOAT:
            return std::to_string(v.f);
        case script::BaseType::VEC3:
            return std::to_string(v.v.x) + "/" + std::to_string(v.v.y) + "/" + std::to_string(v.v.z);
        case script::BaseType::STRING:
            return v.Str();
        default:
            return std::to_string(v.i);
        }
    }
    static script::Value Make(script::ValueType t, std::uint64_t h)
    {
        using script::Value;
        if (t.list)
        {
            std::vector<Value> items;
            for (std::uint64_t i = 0; i < h % 4; ++i)
            {
                items.push_back(Make({t.base, false}, h / 5 + i));
            }
            return Value::Items(std::move(items));
        }
        switch (t.base)
        {
        case script::BaseType::BOOL:
            return Value::Boolean(h % 2 == 0);
        case script::BaseType::FLOAT:
            return Value::Number(static_cast<float>(h % 7) - 2.0f);
        case script::BaseType::VEC3:
            return Value::Vector({static_cast<float>(h % 5), 0.0f, static_cast<float>(h % 3)});
        case script::BaseType::STRING:
            return Value::Text("s" + std::to_string(h % 4));
        case script::BaseType::TEAM:
            return Value::Team(static_cast<int>(h % 3) - 1);
        default:
            return Value::Integer(static_cast<int>(h % 5));
        }
    }
    void CallNode(const script::NodeDecl& node, const script::Value* in, script::Value* out, std::uint32_t) override
    {
        std::string text = node.type;
        std::size_t k = 0;
        for (const script::PinDecl& p : node.inputs)
        {
            if (!p.type.IsExec())
            {
                text += " " + Show(p.type, in[k++]);
            }
        }
        if (node.kind == script::NodeKind::ACTION)
        {
            log.push_back(text);
            ++actions;
        }
        std::uint64_t h = std::hash<std::string>{}(text) ^ (salt * 0x9e3779b97f4a7c15ull + actions * 0xbf58476dull);
        k = 0;
        for (const script::PinDecl& p : node.outputs)
        {
            if (!p.type.IsExec())
            {
                h = (h ^ (h >> 29)) * 0x94d049bb133111ebull;
                out[k++] = Make(p.type, h >> 13);
            }
        }
    }
    std::uint32_t Random() override
    {
        return 4;
    }
    script::Value HookDefault(std::string_view, const std::vector<script::Value>& args) override
    {
        return args.empty() ? script::Value{} : args.back();
    }
};

std::shared_ptr<const script::Program> Build(const MapDocument& doc)
{
    script::CompileOptions options;
    options.entityIndex = [](const Guid&)
    {
        return std::optional<int>(1);
    };
    script::CompileResult r = script::Compile(CheckGraphDocument(doc), options);
    REQUIRE_MESSAGE(r.program, (r.diagnostics.empty() ? "" : r.diagnostics[0].Text()));
    return std::make_shared<const script::Program>(std::move(*r.program));
}

// Everything a script does over some rounds of events and hooks.
std::vector<std::string> Play(const std::shared_ptr<const script::Program>& program, unsigned seed, int rounds)
{
    EchoHost host;
    script::Runtime rt(host);
    rt.onError = [&](const script::ScriptError& e)
    {
        host.log.push_back("error: " + e.message);
    };
    rt.Add(program);
    std::mt19937 rng(seed);
    for (int i = 0; i < rounds; ++i)
    {
        rt.BeginTick();
        host.salt = rng();
        const auto arguments = [&](const std::string& type)
        {
            std::vector<script::Value> args;
            for (const script::PinDecl& p : script::FindNode(type)->outputs)
            {
                if (!p.type.IsExec())
                {
                    args.push_back(EchoHost::Make(p.type, rng()));
                }
            }
            return args;
        };
        for (const auto& [event, entries] : program->events)
        {
            host.log.push_back("-- " + event);
            rt.Raise(event, arguments(event));
        }
        for (const auto& [hook, entry] : program->hooks)
        {
            const script::Value v = rt.Hook(hook, arguments(hook));
            host.log.push_back("-- " + hook + " = " + EchoHost::Show(*script::FindNode(hook)->hookResult, v));
        }
        rt.Update(0.5f);
    }
    return host.log;
}

} // namespace

TEST_CASE("Graph edits work inside a function as they do in the script's own graph")
{
    MapDocument doc = Blank();
    Do(doc, AddFunction(doc, "award", false));
    CHECK_FALSE(AddFunction(doc, "award", false).Ok());
    CHECK_FALSE(AddFunction(doc, "no spaces", false).Ok());
    CHECK(Errors(doc).empty());
    Do(doc, AddFunctionPin(doc, "award", FunctionSide::INPUTS));
    Do(doc, RenameFunctionPin(doc, "award", FunctionSide::INPUTS, 0, "tank"));
    Do(doc, SetFunctionPinType(doc, "award", FunctionSide::INPUTS, 0, "tank"));

    const GraphRef in(doc, "award");
    const std::string add = Add(doc, "award", "score.add_tank");
    CHECK(GraphNodes(doc).empty()); // not in the script's own graph
    CHECK(GraphNodes(in).size() == 3);
    AddLink(doc, "award", "in.then", add + ".exec"); // replaces in.then -> out.exec
    AddLink(doc, "award", add + ".then", "out.exec");
    AddLink(doc, "award", "in.tank", add + ".tank");
    CHECK(GraphLinks(in).size() == 3);
    Do(doc, SetGraphLiteral(in, add, "amount", 2));
    Do(doc, RenameGraphNode(in, add, "points"));
    CHECK(HasLink(in, "in.tank", "points.tank"));
    std::vector<std::string> copies;
    Do(doc, DuplicateGraphNodes(in, {"in", "points"}, {10, 10}, &copies));
    CHECK(copies.size() == 1); // a function has one entry
    Do(doc, RemoveGraphNodes(in, copies));

    // What can't be in a function, or in the script, or call itself.
    CHECK_FALSE(AddGraphNode(in, "event.tick", {0, 0}).Ok());
    CHECK_FALSE(AddGraphNode(in, "flow.gate", {0, 0}).Ok());
    CHECK_FALSE(AddGraphNode(in, "function.entry", {0, 0}).Ok());
    CHECK_FALSE(AddGraphNode(in, "function.call", {0, 0}, nullptr, "award").Ok());
    CHECK_FALSE(AddGraphNode(doc, "function.return", {0, 0}).Ok());
    CHECK_FALSE(AddGraphNode(doc, "function.call", {0, 0}, nullptr, "nope").Ok());
    CHECK_FALSE(AddGraphNode(GraphRef(doc, "nope"), "debug.log", {0, 0}).Ok());
    Do(doc, AddFunction(doc, "outer", false));
    Add(doc, "outer", "function.call", "award");
    CHECK(AddGraphNode(in, "function.call", {0, 0}, nullptr, "outer").error.find("call itself") != std::string::npos);

    // Called from the script, with a link checked against the function's pins.
    const std::string event = Add(doc, {}, "event.tank_destroyed");
    const std::string call = Add(doc, {}, "function.call", "award");
    CHECK(call == "award");
    AddLink(doc, {}, event + ".then", "award.exec");
    CHECK_FALSE(LinkGraphPins(doc, {event, "then"}, {"award", "tank"}).Ok());
    AddLink(doc, {}, event + ".killer", "award.tank");
    CHECK(GraphChainOf(doc, event) == std::set<std::string>{event, "award"});
    CHECK(FunctionCalls(doc, "award").size() == 2);
}

TEST_CASE("Changing a function's signature carries through to every call")
{
    MapDocument doc = Blank();
    Do(doc, AddFunction(doc, "award", false));
    Do(doc, AddFunctionPin(doc, "award", FunctionSide::INPUTS));
    Do(doc, AddFunctionPin(doc, "award", FunctionSide::INPUTS));
    Do(doc, AddFunctionPin(doc, "award", FunctionSide::OUTPUTS));
    const GraphRef in(doc, "award");
    AddLink(doc, "award", "in.value", "out.result");
    Do(doc, AddFunction(doc, "outer", false));
    const std::string inner = Add(doc, "outer", "function.call", "award");
    AddLink(doc, "outer", "in.then", inner + ".exec");
    const std::string event = Add(doc, {}, "event.tank_destroyed");
    const std::string call = Add(doc, {}, "function.call", "award");
    const std::string add = Add(doc, {}, "score.add_tank");
    AddLink(doc, {}, event + ".then", call + ".exec");
    AddLink(doc, {}, call + ".then", add + ".exec");
    AddLink(doc, {}, event + ".killer", add + ".tank");
    AddLink(doc, {}, call + ".result", add + ".amount");
    Do(doc, SetGraphLiteral(doc, call, "value", 3));
    Do(doc, SetGraphLiteral(doc, call, "value_2", 4));
    Do(doc, SetGraphLiteral(GraphRef(doc, "outer"), inner, "value", 5));
    Do(doc, SetGraphLiteral(GraphRef(doc, "outer"), inner, "value_2", 6));
    REQUIRE_MESSAGE(Errors(doc).empty(), Errors(doc));
    const DocJson before = doc.GetJson();

    // Pins renamed: links and values follow, inside and at both calls.
    CHECK_FALSE(RenameFunctionPin(doc, "award", FunctionSide::INPUTS, 0, "value_2").Ok());
    CHECK_FALSE(RenameFunctionPin(doc, "award", FunctionSide::INPUTS, 0, "exec").Ok());
    Do(doc, RenameFunctionPin(doc, "award", FunctionSide::INPUTS, 0, "points"));
    Do(doc, RenameFunctionPin(doc, "award", FunctionSide::OUTPUTS, 0, "given"));
    CHECK(HasLink(in, "in.points", "out.given"));
    CHECK(HasLink(doc, call + ".given", add + ".amount"));
    CHECK(GraphNodes(doc)[*FindGraphNode(doc, call)]["inputs"]["points"] == 3);
    CHECK(GraphNodes(GraphRef(doc, "outer"))[*FindGraphNode(GraphRef(doc, "outer"), inner)]["inputs"]["points"] == 5);
    CHECK_MESSAGE(Errors(doc).empty(), Errors(doc));

    // The function renamed.
    CHECK_FALSE(RenameFunction(doc, "award", "outer").Ok());
    Do(doc, RenameFunction(doc, "award", "bonus"));
    CHECK(FunctionCalls(doc, "bonus").size() == 2);
    CHECK_MESSAGE(Errors(doc).empty(), Errors(doc));

    // Moved, retyped and removed.
    Do(doc, MoveFunctionPin(doc, "bonus", FunctionSide::INPUTS, 0, 1));
    CHECK_FALSE(MoveFunctionPin(doc, "bonus", FunctionSide::INPUTS, 1, 1).Ok());
    CHECK_MESSAGE(Errors(doc).empty(), Errors(doc));
    Do(doc, SetFunctionPinType(doc, "bonus", FunctionSide::INPUTS, 0, "string")); // value_2: 4 and 6 don't fit
    CHECK_FALSE(GraphNodes(doc)[*FindGraphNode(doc, call)]["inputs"].contains("value_2"));
    Do(doc, RemoveFunctionPin(doc, "bonus", FunctionSide::INPUTS, 0));
    CHECK(HasLink(in, "in.points", "out.given") == false); // "in" names the old function: nothing there now
    CHECK(HasLink(GraphRef(doc, "bonus"), "in.points", "out.given"));
    CHECK_MESSAGE(Errors(doc).empty(), Errors(doc));
    Do(doc, RemoveFunctionPin(doc, "bonus", FunctionSide::OUTPUTS, 0));
    CHECK_FALSE(HasLink(doc, call + ".given", add + ".amount"));
    CHECK_MESSAGE(Errors(doc).empty(), Errors(doc));

    // Pure and back: the exec links go with the exec pins.
    CHECK_FALSE(SetFunctionPure(doc, "outer", true).Ok()); // it runs an action
    CHECK_FALSE(SetFunctionPure(doc, "bonus", true).Ok()); // it has no output
    Do(doc, AddFunctionPin(doc, "bonus", FunctionSide::OUTPUTS));
    CHECK(Errors(doc).find("needs a value") != std::string::npos); // the new output, until it is given one
    Do(doc, SetGraphLiteral(GraphRef(doc, "bonus"), "out", "result", 1));
    Do(doc, SetFunctionPure(doc, "bonus", true));
    CHECK(GraphLinks(GraphRef(doc, "bonus")).empty());
    CHECK(GraphLinks(GraphRef(doc, "outer")).empty());
    CHECK_MESSAGE(Errors(doc).empty(), Errors(doc));
    Do(doc, SetFunctionPure(doc, "bonus", false));
    CHECK(HasLink(GraphRef(doc, "bonus"), "in.then", "out.exec"));
    Do(doc, AddFunction(doc, "sum", true)); // a new one is whole
    CHECK_MESSAGE(Errors(doc).empty(), Errors(doc));

    // Not removed while it is called; every step undoes.
    CHECK(RemoveFunction(doc, "bonus").error.find("2 times") != std::string::npos);
    Do(doc, RemoveGraphNodes(doc, {call}));
    Do(doc, RemoveFunction(doc, "outer"));
    Do(doc, RemoveFunction(doc, "bonus"));
    Do(doc, RemoveFunction(doc, "sum"));
    CHECK_FALSE(doc.GetJson().contains("functions"));
    while (doc.GetJson() != before && doc.Undo())
    {
    }
    CHECK(doc.GetJson() == before);
}

TEST_CASE("Renaming a variable renames it in functions, and only where it means it")
{
    MapDocument doc = OpenInlined();
    REQUIRE(doc.Set("v", DocPointer("/variables"),
                    DocJson::array({{{"name", "total"}, {"type", "int"}, {"scope", "room"}}})));
    const std::string get = Add(doc, "team_leader", "var.get", "total");
    CHECK_FALSE(RenameGraphVariable(doc, {}, 0, "best").Ok());             // the function's local
    CHECK_FALSE(RenameGraphVariable(doc, "team_leader", 0, "total").Ok()); // the script's
    CHECK_FALSE(RenameGraphVariable(doc, "team_leader", 0, "who").Ok());
    CHECK_FALSE(RenameGraphVariable(doc, "team_leader", 0, "a b").Ok());
    Do(doc, RenameGraphVariable(doc, {}, 0, "sum"));
    const GraphRef in(doc, "team_leader");
    CHECK(GraphNodes(in)[*FindGraphNode(in, get)]["settings"]["variable"] == "sum");
    Do(doc, RenameGraphVariable(doc, "team_leader", 0, "highest"));
    CHECK(GraphNodes(in)[*FindGraphNode(in, "setBest")]["settings"]["variable"] == "highest");
    CHECK_MESSAGE(Errors(doc).empty(), Errors(doc));
}

TEST_CASE("Part of a graph becomes a function, or is refused with the reason")
{
    // The team kill branch of team deathmatch: who gets the point.
    MapDocument doc = OpenInlined();
    const auto before = Play(Build(doc), 5, 60);
    const ExtractedFunction e = ExtractFunction(
        doc,
        {"isEnemy", "enemies", "addKill", "killPoint", "teamPoint", "friendlyPenalty", "teamPenalty", "killerTeam"},
        "score_kill");
    REQUIRE_MESSAGE(e.edits.Ok(), e.edits.error);
    CHECK(e.call == "score_kill");
    CHECK(e.moved.size() == 8);
    Do(doc, e.edits);
    CHECK_MESSAGE(Errors(doc).empty(), Errors(doc));
    const DocJson& f = doc.GetJson()["functions"][1];
    REQUIRE(f["inputs"].size() == 2);
    CHECK(f["inputs"][0]["type"] == "tank");
    CHECK(f["outputs"].empty());
    CHECK(HasLink(doc, "isHere.true", "score_kill.exec"));
    CHECK(HasLink(doc, "destroyed.killer", "score_kill.killer"));
    CHECK(Play(Build(doc), 5, 60) == before);
    CHECK(doc.Undo());
    CHECK(doc.GetJson() == OpenInlined().GetJson());

    // Pure nodes alone make a pure function.
    const ExtractedFunction pure =
        ExtractFunction(doc, {"noKiller", "ownFault", "selfDestroyed", "nobody"}, "own_fault");
    REQUIRE_MESSAGE(pure.edits.Ok(), pure.edits.error);
    MapDocument made = doc;
    Do(made, pure.edits);
    CHECK(made.GetJson()["functions"][1]["pure"] == true);
    CHECK(HasLink(made, "own_fault.selfDestroyed", "isSelf.condition"));
    CHECK(Play(Build(made), 5, 60) == before);

    // From inside a function, into another.
    MapDocument nested = doc;
    Do(nested, ExtractFunction(GraphRef(nested, "team_leader"), {"score"}, "points_of").edits);
    CHECK(Play(Build(nested), 5, 60) == before);

    // Refused.
    CHECK(Hold(ExtractFunction(doc, {"tick"}, "f")).find("can't handle event.tick") != std::string::npos);
    CHECK(Hold(ExtractFunction(doc, {"isSelf", "selfPenalty"}, "f")).find("goes on another way") != std::string::npos);
    CHECK(Hold(ExtractFunction(doc, {"addDeath", "isHere"}, "f")).find("starts in one place") != std::string::npos);
    CHECK(Hold(ExtractFunction(doc, {"addDeath"}, "team_leader")).find("already") != std::string::npos);
    CHECK(Hold(ExtractFunction(doc, {}, "f")).find("select") != std::string::npos);
    const GraphRef in(doc, "team_leader");
    CHECK(Hold(ExtractFunction(in, {"setBest"}, "f")).find("local") != std::string::npos);
    CHECK(Hold(ExtractFunction(in, {"out"}, "f")).find("stay") != std::string::npos);
    CHECK(Hold(ExtractFunction(in, {"each"}, "f")).find("inside a loop") != std::string::npos);
}

TEST_CASE("A script does the same after any part of it becomes a function")
{
    std::mt19937 rng(11);
    std::size_t made = 0, compared = 0, refused = 0, warned = 0;
    const auto dir = FindDataDir();
    REQUIRE(dir.has_value());
    for (const auto& entry : std::filesystem::recursive_directory_iterator(*dir / "scripts"))
    {
        if (entry.path().extension() != ".json")
        {
            continue;
        }
        CAPTURE(entry.path().string());
        MapDocument doc = *MapDocument::Load(entry.path(), nullptr);
        doc.SetImportLoader(script::ImportsFrom(*dir));
        if (IsFunctionFile(doc.GetJson()))
        { // it can't run by itself: in a script that uses it, as the script's own
            REQUIRE_MESSAGE(entry.path().stem() == "team_leader", "inline this one too");
            doc = OpenInlined();
        }
        std::vector<std::string> graphs{{}};
        if (doc.GetJson().contains("functions"))
        {
            for (const DocJson& f : doc.GetJson()["functions"])
            {
                graphs.push_back(f["name"].get<std::string>());
            }
        }
        const auto before = Play(Build(doc), 3, 25);
        for (const std::string& function : graphs)
        {
            const GraphRef graph(doc, function);
            const DocJson& nodes = GraphNodes(graph);
            const DocJson& links = GraphLinks(graph);
            if (nodes.empty() || links.empty())
            {
                continue; // no rules, no parts (the lobby's)
            }
            for (int trial = 0; trial < 40; ++trial)
            {
                // A random connected part, grown along the links.
                std::set<std::string> part{nodes[rng() % nodes.size()]["id"].get<std::string>()};
                const std::size_t size = 1 + rng() % 9;
                for (int step = 0; step < 60 && part.size() < size; ++step)
                {
                    const DocJson& l = links[rng() % links.size()];
                    const std::string a = ParseGraphPin(l["from"].get<std::string>())->node;
                    const std::string b = ParseGraphPin(l["to"].get<std::string>())->node;
                    if (part.count(a) || part.count(b))
                    {
                        for (const std::string& id : {a, b})
                        {
                            const std::string type = nodes[*FindGraphNode(graph, id)]["type"];
                            if (!type.starts_with("event.") && !type.starts_with("hook."))
                            {
                                part.insert(id);
                            }
                        }
                    }
                }
                const ExtractedFunction e = ExtractFunction(graph, {part.begin(), part.end()}, "part");
                if (!e.edits.Ok())
                {
                    CHECK_FALSE(e.edits.error.empty());
                    ++refused;
                    continue;
                }
                ++made;
                MapDocument after = doc;
                REQUIRE(after.Apply("extract", e.edits.edits));
                std::string shown;
                for (const std::string& id : part)
                {
                    shown += id + " ";
                }
                CAPTURE(shown);
                CAPTURE(function);
                REQUIRE_MESSAGE(Errors(after).empty(), Errors(after));
                const bool same = Play(Build(after), 3, 25) == before;
                if (e.note.find("read once") != std::string::npos)
                { // it says a value is read at another moment, and that can show
                    warned += same ? 0 : 1;
                    continue;
                }
                ++compared;
                CHECK(same);
            }
        }
    }
    MESSAGE(made << " parts made functions, " << compared << " compared, " << refused << " refused, " << warned
                 << " different with a warning");
    CHECK(compared > 80);
    CHECK(warned > 0); // the comparison can tell
}

TEST_CASE("A function moves to a shared file, and a script imports one")
{
    // Out of team deathmatch into a file: what the shipped script and file are.
    MapDocument doc = OpenInlined();
    const DocJson before = doc.GetJson();
    const auto played = Play(Build(doc), 7, 60);
    CHECK(ShareFunction(doc, "nothing", "x").edits.error.find("no function") != std::string::npos);
    CHECK_FALSE(ShareFunction(doc, "team_leader", "../x").edits.Ok());

    // Under a new name (the shipped file has the old one's), with a function it calls.
    Do(doc, RenameFunction(doc, "team_leader", "best_team"));
    Do(doc, ExtractFunction(GraphRef(doc, "best_team"), {"score"}, "points_of").edits);
    const SharedFunction shared = ShareFunction(doc, "best_team", "best_team");
    REQUIRE_MESSAGE(shared.edits.Ok(), shared.edits.error);
    CHECK(shared.moved == std::vector<std::string>{"best_team", "points_of"});
    CHECK(IsFunctionFile(shared.file));
    const MapDocument unshared = doc;
    Do(doc, shared.edits);
    CHECK_FALSE(doc.GetJson().contains("functions"));
    CHECK(GraphImports(doc.GetJson()) == std::vector<std::string>{"best_team"});
    CHECK(Errors(doc).find("can't import 'best_team'") != std::string::npos); // the file isn't written
    const auto shipped = doc.GetImportLoader();
    doc.SetImportLoader(
        [&](const std::string& name, std::string& error) -> std::shared_ptr<const Json>
        {
            return name == "best_team" ? std::make_shared<const Json>(Json::parse(shared.file.dump()))
                                       : shipped(name, error);
        });
    CHECK_MESSAGE(Errors(doc).empty(), Errors(doc));
    CHECK(Play(Build(doc), 7, 60) == played);

    // Imported functions are there to call, and their names are taken.
    const GraphDecls types(doc);
    REQUIRE(types.Find("best_team"));
    CHECK(types.Find("best_team")->import == "best_team");
    CHECK(NewFunctionName(doc, "best_team") == "best_team_2");
    CHECK_FALSE(AddFunction(doc, "best_team", false).Ok());
    CHECK_FALSE(RenameFunction(doc, "best_team", "x").Ok()); // it is not the script's
    const std::string call = Add(doc, {}, "function.call", "best_team");
    CHECK(call == "best_team");
    Do(doc, RemoveGraphNodes(doc, {call}));

    // Importing and un-importing.
    CHECK_FALSE(AddImport(doc, "best_team").Ok());
    CHECK(AddImport(doc, "gone").error.find("can't import 'gone'") != std::string::npos);
    CHECK_FALSE(AddImport(doc, "../modes/tdm").Ok());
    CHECK(RemoveImport(doc, "best_team").error.find("still called") != std::string::npos);
    Do(doc, AddImport(doc, "team_leader"));
    CHECK_MESSAGE(Errors(doc).empty(), Errors(doc));
    Do(doc, RemoveImport(doc, "team_leader"));
    CHECK(GraphImports(doc.GetJson()) == std::vector<std::string>{"best_team"});
    // A name the script has already.
    MapDocument clash = OpenInlined();
    CHECK(AddImport(clash, "team_leader").error.find("has a function with this name") != std::string::npos);

    // In the file: its functions are edited like a script's; it has no graph of its own and imports nothing.
    MapDocument file = Open("functions/team_leader");
    Do(file, AddFunction(file, "spare", false));
    Add(file, "spare", "flow.branch");
    CHECK_FALSE(AddGraphNode(file, "flow.branch", {0, 0}).Ok());
    CHECK_FALSE(AddImport(file, "best_team").Ok());
    CHECK_FALSE(ShareFunction(file, "team_leader", "x").edits.Ok());

    // Refused: the script's variables, and imported functions.
    MapDocument uses = unshared;
    REQUIRE(uses.Set("v", DocPointer("/variables"),
                     DocJson::array({{{"name", "total"}, {"type", "int"}, {"scope", "room"}}})));
    Add(uses, "points_of", "var.get", "total");
    CHECK(ShareFunction(uses, "best_team", "x").edits.error.find("variable 'total'") != std::string::npos);
    MapDocument calls = unshared;
    Do(calls, AddImport(calls, "team_leader"));
    Add(calls, "best_team", "function.call", "team_leader");
    CHECK(ShareFunction(calls, "best_team", "x").edits.error.find("not in this script") != std::string::npos);
}
