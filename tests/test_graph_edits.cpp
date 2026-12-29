// The node-graph editor's edits: scripts round-trip through the editor's
// document, every registry node can be placed, links are checked as scriptc
// checks them.

#include "core/Paths.h"
#include "edit/GraphEdits.h"
#include "script/Describe.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <set>
#include <sstream>

using namespace tg;
using namespace tg::edit;

namespace
{

std::filesystem::path DataDir()
{
    const auto dir = FindDataDir();
    REQUIRE(dir.has_value());
    return *dir;
}

MapDocument Blank()
{
    auto doc = MapDocument::FromText(BlankGraph("Test").dump(), nullptr);
    REQUIRE(doc.has_value());
    return *doc;
}

std::string Add(MapDocument& doc, const std::string& type, const std::string& variable = {})
{
    std::string id;
    const GraphEdits e = AddGraphNode(doc, type, {0, 0}, &id, variable);
    REQUIRE_MESSAGE(e.Ok(), type << ": " << e.error);
    REQUIRE(doc.Apply("add", e.edits));
    return id;
}

std::string Refused(const MapDocument& doc, const std::string& a, const std::string& b)
{
    const GraphEdits e = LinkGraphPins(doc, *ParseGraphPin(a), *ParseGraphPin(b));
    CHECK_MESSAGE(!e.Ok(), a << " -> " << b << " was accepted");
    return e.error;
}

void AddLink(MapDocument& doc, const std::string& a, const std::string& b)
{
    const GraphEdits e = LinkGraphPins(doc, *ParseGraphPin(a), *ParseGraphPin(b));
    REQUIRE_MESSAGE(e.Ok(), a << " -> " << b << ": " << e.error);
    REQUIRE(doc.Apply("link", e.edits));
}

} // namespace

TEST_CASE("Scripts round-trip through the editor's document, unknown fields and all")
{
    int count = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(DataDir() / "scripts"))
    {
        if (entry.path().extension() != ".json")
        {
            continue;
        }
        ++count;
        CAPTURE(entry.path().string());
        std::string error;
        auto doc = MapDocument::Load(entry.path(), &error);
        REQUIRE_MESSAGE(doc.has_value(), error);
        doc->SetImportLoader(script::ImportsFrom(DataDir()));
        const bool shared = IsFunctionFile(doc->GetJson());
        const DocJson original = doc->GetJson();
        // What the file says survives saving, in its own order.
        CHECK(DocJson::parse(doc->Text()) == original);
        // The editor's positions and comments are kept, and the game still loads it.
        // Every node without a position gets one (scripts drawn in the editor have them all).
        const auto unplaced = std::count_if(GraphNodes(*doc).begin(), GraphNodes(*doc).end(),
                                            [](const DocJson& n)
                                            {
                                                return !n.contains("position");
                                            });
        auto placed = LayoutUnplacedNodes(*doc,
                                          [](const script::Node&)
                                          {
                                              return glm::vec2(200, 80);
                                          });
        CHECK(placed.size() == static_cast<std::size_t>(unplaced));
        REQUIRE(doc->ApplyAsLoaded(placed));
        CHECK_FALSE(doc->Dirty());
        REQUIRE(doc->Set("comment", DocPointer("/comments"),
                         DocJson::array({{{"text", "note"}, {"position", {0, 0}}, {"size", {300, 200}}}})));
        auto reloaded = MapDocument::FromText(doc->Text(), &error);
        REQUIRE(reloaded.has_value());
        CHECK(reloaded->GetJson() == doc->GetJson());
        reloaded->SetImportLoader(script::ImportsFrom(DataDir()));
        const script::CheckResult checked = CheckGraphDocument(*reloaded);
        CHECK_MESSAGE(checked.Ok(), (checked.diagnostics.empty() ? "" : checked.diagnostics[0].Text()));
        CHECK(checked.graph.extra.contains("comments"));
        for (const script::Node& n : checked.graph.nodes)
        {
            CHECK(n.position.has_value());
        }
        // An edit and its undo leave the document as it was.
        const DocJson before = doc->GetJson();
        std::string id;
        const std::string in = shared ? doc->GetJson()["functions"][0]["name"].get<std::string>() : std::string();
        CHECK(AddGraphNode(*doc, "flow.branch", {10, 20}).Ok() == !shared); // a function file has no graph of its own
        REQUIRE(doc->Apply("add", AddGraphNode(GraphRef(*doc, in), "flow.branch", {10, 20}, &id).edits));
        CHECK(doc->Undo());
        CHECK(doc->GetJson() == before);
    }
    CHECK(count >= 5);
}

TEST_CASE("Every registry node can be placed, and placed nodes load")
{
    MapDocument doc = Blank();
    REQUIRE(doc.Set("variables", DocPointer("/variables"),
                    DocJson::array({{{"name", "score"}, {"type", "int"}, {"scope", "room"}}})));
    std::set<std::string> ids;
    for (const script::NodeDecl& d : script::NodeRegistry())
    {
        CAPTURE(d.type);
        const std::string id = Add(doc, d.type, "score");
        CHECK(ids.insert(id).second); // a new id every time
        const auto i = FindGraphNode(doc, id);
        REQUIRE(i.has_value());
        const DocJson& node = GraphNodes(doc)[*i];
        CHECK(node["type"] == d.type);
        CHECK(PositionOf(node["position"]).has_value());
    }
    const script::CheckResult checked = CheckGraphDocument(doc);
    REQUIRE(checked.graph.nodes.size() == script::NodeRegistry().size());
    for (const script::Node& n : checked.graph.nodes)
    {
        CHECK(n.decl != nullptr);
        CHECK(n.position.has_value());
    }
    for (const script::Diagnostic& d : checked.diagnostics)
    {
        // Unlinked nodes have plenty to say, but none of it is about the file.
        CAPTURE(d.Text());
        CHECK(d.message.find("unknown") == std::string::npos);
        CHECK(d.message.find("settings") == std::string::npos);
    }
    CHECK_FALSE(AddGraphNode(doc, "no.such_node", {0, 0}).Ok());
}

TEST_CASE("Links are checked as scriptc checks them, and invalid ones are refused")
{
    MapDocument doc = Blank();
    const std::string destroyed = Add(doc, "event.tank_destroyed");
    const std::string name = Add(doc, "tank.name");
    const std::string score = Add(doc, "score.add_tank");
    const std::string score2 = Add(doc, "score.add_tank");
    const std::string sum = Add(doc, "math.add");
    CHECK(destroyed == "tank_destroyed");
    CHECK(score2 == "add_tank_score_2");

    // Good links, dragged from either end.
    AddLink(doc, destroyed + ".then", score + ".exec");
    AddLink(doc, score + ".tank", destroyed + ".killer");
    CHECK(GraphLinks(doc).size() == 2);

    // Wrong ends, wrong kinds, wrong types.
    CHECK(Refused(doc, destroyed + ".then", score + ".then").find("outputs") != std::string::npos);
    CHECK(Refused(doc, score + ".exec", score2 + ".tank").find("inputs") != std::string::npos);
    CHECK(Refused(doc, destroyed + ".then", score2 + ".tank").find("exec") != std::string::npos);
    CHECK(Refused(doc, destroyed + ".killer", score2 + ".exec").find("data") != std::string::npos);
    CHECK_FALSE(Refused(doc, name + ".result", score2 + ".amount").empty()); // a string into an int
    CHECK_FALSE(Refused(doc, destroyed + ".killer", sum + ".a").empty());    // a tank into maths
    CHECK_FALSE(Refused(doc, score + ".then", score + ".exec").empty());     // itself
    CHECK_FALSE(Refused(doc, destroyed + ".then", score + ".exec").empty()); // twice
    CHECK_FALSE(Refused(doc, destroyed + ".nope", score + ".exec").empty()); // no such pin
    CHECK(GraphLinks(doc).size() == 2);

    // A link that leaves another input to fill is fine: the first tank into an Equal makes
    // its other side need a tank, which is the next link to draw, not a fault.
    const std::string equal = Add(doc, "compare.equal");
    AddLink(doc, destroyed + ".victim", equal + ".a");
    AddLink(doc, destroyed + ".killer", equal + ".b");
    REQUIRE(doc.Apply("remove", RemoveGraphNodes(doc, {equal}).edits));
    CHECK(GraphLinks(doc).size() == 2);

    // A data input takes one link, an exec output one: a new one replaces it.
    AddLink(doc, destroyed + ".victim", score + ".tank");
    AddLink(doc, destroyed + ".then", score2 + ".exec");
    CHECK(GraphLinks(doc).size() == 2);
    const DocJson links = GraphLinks(doc);
    CHECK(links[0]["from"] == destroyed + ".victim");
    CHECK(links[1]["to"] == score2 + ".exec");

    // Removing a node takes its links; renaming carries them.
    REQUIRE(doc.Apply("rename", RenameGraphNode(doc, score2, "bonus").edits));
    CHECK(GraphLinks(doc)[1]["to"] == "bonus.exec");
    CHECK_FALSE(RenameGraphNode(doc, "bonus", destroyed).Ok());
    CHECK_FALSE(RenameGraphNode(doc, "bonus", "no spaces").Ok());
    REQUIRE(doc.Apply("remove", RemoveGraphNodes(doc, {destroyed}).edits));
    CHECK(GraphLinks(doc).empty());
    CHECK_FALSE(FindGraphNode(doc, destroyed).has_value());

    // Literals are checked against their pin's type.
    CHECK(SetGraphLiteral(doc, "bonus", "amount", 3).Ok());
    CHECK_FALSE(SetGraphLiteral(doc, "bonus", "amount", "three").Ok());
    CHECK_FALSE(SetGraphLiteral(doc, "bonus", "exec", 1).Ok());
    CHECK_FALSE(SetGraphLiteral(doc, "bonus", "tank", 1).Ok());
    REQUIRE(doc.Apply("literal", SetGraphLiteral(doc, "bonus", "amount", 3).edits));
    CHECK(GraphNodes(doc)[*FindGraphNode(doc, "bonus")]["inputs"]["amount"] == 3);
    REQUIRE(doc.Apply("literal", SetGraphLiteral(doc, "bonus", "amount", nullptr).edits));
    CHECK_FALSE(GraphNodes(doc)[*FindGraphNode(doc, "bonus")]["inputs"].contains("amount"));

    // Duplicates keep the links between the copies, not to the rest.
    const std::string event = Add(doc, "event.tank_destroyed");
    AddLink(doc, event + ".then", "bonus.exec");
    AddLink(doc, event + ".killer", "bonus.tank");
    AddLink(doc, event + ".killer", name + ".tank");
    std::vector<std::string> copies;
    const GraphEdits dup = DuplicateGraphNodes(doc, {event, "bonus"}, {40, 40}, &copies);
    REQUIRE(dup.Ok());
    REQUIRE(doc.Apply("duplicate", dup.edits));
    REQUIRE(copies.size() == 2);
    CHECK(copies[0] != copies[1]);
    CHECK(GraphLinks(doc).size() == 5);
    CHECK(CheckGraphDocument(doc).graph.FindNode(copies[1]) >= 0);
}

TEST_CASE("The diagram and the editor lay graphs out alike")
{
    std::string error;
    auto doc = MapDocument::Load(DataDir() / "scripts" / "examples" / "kill_streak.json", &error);
    REQUIRE(doc.has_value());
    const script::CheckResult r = CheckGraphDocument(*doc);
    const auto pos = script::LayoutGraph(
        r.graph,
        [](const script::Node&)
        {
            return glm::vec2(100, 50);
        },
        20, 10);
    REQUIRE(pos.size() == r.graph.nodes.size());
    const int event = r.graph.FindNode("destroyed");
    const int announce = r.graph.FindNode("announce");
    CHECK(pos[static_cast<std::size_t>(event)].x < pos[static_cast<std::size_t>(announce)].x);
}

TEST_CASE("Showing one event hides the other events' chains, and only those")
{
    MapDocument doc = Blank();
    // Tank destroyed: announce the victim, score the killer, and a name worked out but not used yet.
    const std::string destroyed = Add(doc, "event.tank_destroyed");
    const std::string announce = Add(doc, "message.all");
    const std::string name = Add(doc, "tank.name");
    const std::string score = Add(doc, "score.add_tank");
    const std::string unused = Add(doc, "tank.name");
    AddLink(doc, destroyed + ".then", announce + ".exec");
    AddLink(doc, announce + ".then", score + ".exec");
    AddLink(doc, destroyed + ".victim", name + ".tank");
    AddLink(doc, name + ".result", announce + ".text");
    AddLink(doc, destroyed + ".killer", score + ".tank");
    AddLink(doc, destroyed + ".killer", unused + ".tank");
    // Tank spawned: greet it.
    const std::string spawned = Add(doc, "event.tank_spawned");
    const std::string hello = Add(doc, "message.all");
    const std::string name2 = Add(doc, "tank.name");
    AddLink(doc, spawned + ".then", hello + ".exec");
    AddLink(doc, spawned + ".tank", name2 + ".tank");
    AddLink(doc, name2 + ".result", hello + ".text");
    // In no chain: just added.
    const std::string loose = Add(doc, "debug.log");

    const std::set<std::string> a{destroyed, announce, name, score, unused}, b{spawned, hello, name2};
    CHECK(GraphChainOf(doc, destroyed) == a);
    CHECK(GraphChainOf(doc, spawned) == b);
    CHECK(GraphHiddenBesides(doc, destroyed) == b);
    CHECK(GraphHiddenBesides(doc, spawned) == a);
    CHECK_FALSE(GraphHiddenBesides(doc, destroyed).count(loose));
    // Not an event: nothing is hidden.
    CHECK(GraphChainOf(doc, name).empty());
    CHECK(GraphHiddenBesides(doc, name).empty());
    CHECK(GraphHiddenBesides(doc, "").empty());

    // A hook's chain runs through its return.
    const std::string damage = Add(doc, "hook.damage");
    const std::string back = Add(doc, "hook.return");
    AddLink(doc, damage + ".then", back + ".exec");
    CHECK(GraphChainOf(doc, damage) == std::set<std::string>{damage, back});
    CHECK(GraphHiddenBesides(doc, damage).count(announce));
}
