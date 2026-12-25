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

namespace {

std::filesystem::path dataDir()
{
    const auto dir = findDataDir();
    REQUIRE(dir.has_value());
    return *dir;
}

MapDocument blank()
{
    auto doc = MapDocument::fromText(blankGraph("Test").dump(), nullptr);
    REQUIRE(doc.has_value());
    return *doc;
}

std::string add(MapDocument& doc, const std::string& type, const std::string& variable = {})
{
    std::string id;
    const GraphEdits e = addGraphNode(doc, type, {0, 0}, &id, variable);
    REQUIRE_MESSAGE(e.ok(), type << ": " << e.error);
    REQUIRE(doc.apply("add", e.edits));
    return id;
}

std::string refused(const MapDocument& doc, const std::string& a, const std::string& b)
{
    const GraphEdits e = linkGraphPins(doc, *parseGraphPin(a), *parseGraphPin(b));
    CHECK_MESSAGE(!e.ok(), a << " -> " << b << " was accepted");
    return e.error;
}

void link(MapDocument& doc, const std::string& a, const std::string& b)
{
    const GraphEdits e = linkGraphPins(doc, *parseGraphPin(a), *parseGraphPin(b));
    REQUIRE_MESSAGE(e.ok(), a << " -> " << b << ": " << e.error);
    REQUIRE(doc.apply("link", e.edits));
}

} // namespace

TEST_CASE("Scripts round-trip through the editor's document, unknown fields and all")
{
    int count = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dataDir() / "scripts")) {
        if (entry.path().extension() != ".json")
            continue;
        ++count;
        CAPTURE(entry.path().string());
        std::string error;
        auto doc = MapDocument::load(entry.path(), &error);
        REQUIRE_MESSAGE(doc.has_value(), error);
        const DocJson original = doc->json();
        // What the file says survives saving, in its own order.
        CHECK(DocJson::parse(doc->text()) == original);
        // The editor's positions and comments are kept, and the game still loads it.
        // Every node without a position gets one (scripts drawn in the editor have them all).
        const auto unplaced = std::count_if(graphNodes(*doc).begin(), graphNodes(*doc).end(),
                                            [](const DocJson& n) { return !n.contains("position"); });
        auto placed = layoutUnplacedNodes(*doc, [](const script::Node&) { return glm::vec2(200, 80); });
        CHECK(placed.size() == static_cast<std::size_t>(unplaced));
        REQUIRE(doc->applyAsLoaded(placed));
        CHECK_FALSE(doc->dirty());
        REQUIRE(doc->set("comment", DocPointer("/comments"),
                         DocJson::array({{{"text", "note"}, {"position", {0, 0}}, {"size", {300, 200}}}})));
        auto reloaded = MapDocument::fromText(doc->text(), &error);
        REQUIRE(reloaded.has_value());
        CHECK(reloaded->json() == doc->json());
        const script::CheckResult checked = checkGraphDocument(*reloaded);
        CHECK_MESSAGE(checked.ok(), (checked.diagnostics.empty() ? "" : checked.diagnostics[0].text()));
        CHECK(checked.graph.extra.contains("comments"));
        for (const script::Node& n : checked.graph.nodes)
            CHECK(n.position.has_value());
        // An edit and its undo leave the document as it was.
        const DocJson before = doc->json();
        std::string id;
        REQUIRE(doc->apply("add", addGraphNode(*doc, "flow.branch", {10, 20}, &id).edits));
        CHECK(doc->undo());
        CHECK(doc->json() == before);
    }
    CHECK(count >= 5);
}

TEST_CASE("Every registry node can be placed, and placed nodes load")
{
    MapDocument doc = blank();
    REQUIRE(doc.set("variables", DocPointer("/variables"),
                    DocJson::array({{{"name", "score"}, {"type", "int"}, {"scope", "room"}}})));
    std::set<std::string> ids;
    for (const script::NodeDecl& d : script::nodeRegistry()) {
        CAPTURE(d.type);
        const std::string id = add(doc, d.type, "score");
        CHECK(ids.insert(id).second); // a new id every time
        const auto i = findGraphNode(doc, id);
        REQUIRE(i.has_value());
        const DocJson& node = graphNodes(doc)[*i];
        CHECK(node["type"] == d.type);
        CHECK(positionOf(node["position"]).has_value());
    }
    const script::CheckResult checked = checkGraphDocument(doc);
    REQUIRE(checked.graph.nodes.size() == script::nodeRegistry().size());
    for (const script::Node& n : checked.graph.nodes) {
        CHECK(n.decl != nullptr);
        CHECK(n.position.has_value());
    }
    for (const script::Diagnostic& d : checked.diagnostics) {
        // Unlinked nodes have plenty to say, but none of it is about the file.
        CAPTURE(d.text());
        CHECK(d.message.find("unknown") == std::string::npos);
        CHECK(d.message.find("settings") == std::string::npos);
    }
    CHECK_FALSE(addGraphNode(doc, "no.such_node", {0, 0}).ok());
}

TEST_CASE("Links are checked as scriptc checks them, and invalid ones are refused")
{
    MapDocument doc = blank();
    const std::string destroyed = add(doc, "event.tank_destroyed");
    const std::string name = add(doc, "tank.name");
    const std::string score = add(doc, "score.add_tank");
    const std::string score2 = add(doc, "score.add_tank");
    const std::string sum = add(doc, "math.add");
    CHECK(destroyed == "tank_destroyed");
    CHECK(score2 == "add_tank_score_2");

    // Good links, dragged from either end.
    link(doc, destroyed + ".then", score + ".exec");
    link(doc, score + ".tank", destroyed + ".killer");
    CHECK(graphLinks(doc).size() == 2);

    // Wrong ends, wrong kinds, wrong types.
    CHECK(refused(doc, destroyed + ".then", score + ".then").find("outputs") != std::string::npos);
    CHECK(refused(doc, score + ".exec", score2 + ".tank").find("inputs") != std::string::npos);
    CHECK(refused(doc, destroyed + ".then", score2 + ".tank").find("exec") != std::string::npos);
    CHECK(refused(doc, destroyed + ".killer", score2 + ".exec").find("data") != std::string::npos);
    CHECK_FALSE(refused(doc, name + ".result", score2 + ".amount").empty());   // a string into an int
    CHECK_FALSE(refused(doc, destroyed + ".killer", sum + ".a").empty());      // a tank into maths
    CHECK_FALSE(refused(doc, score + ".then", score + ".exec").empty());       // itself
    CHECK_FALSE(refused(doc, destroyed + ".then", score + ".exec").empty());   // twice
    CHECK_FALSE(refused(doc, destroyed + ".nope", score + ".exec").empty());   // no such pin
    CHECK(graphLinks(doc).size() == 2);

    // A link that leaves another input to fill is fine: the first tank into an Equal makes
    // its other side need a tank, which is the next link to draw, not a fault.
    const std::string equal = add(doc, "compare.equal");
    link(doc, destroyed + ".victim", equal + ".a");
    link(doc, destroyed + ".killer", equal + ".b");
    REQUIRE(doc.apply("remove", removeGraphNodes(doc, {equal}).edits));
    CHECK(graphLinks(doc).size() == 2);

    // A data input takes one link, an exec output one: a new one replaces it.
    link(doc, destroyed + ".victim", score + ".tank");
    link(doc, destroyed + ".then", score2 + ".exec");
    CHECK(graphLinks(doc).size() == 2);
    const DocJson links = graphLinks(doc);
    CHECK(links[0]["from"] == destroyed + ".victim");
    CHECK(links[1]["to"] == score2 + ".exec");

    // Removing a node takes its links; renaming carries them.
    REQUIRE(doc.apply("rename", renameGraphNode(doc, score2, "bonus").edits));
    CHECK(graphLinks(doc)[1]["to"] == "bonus.exec");
    CHECK_FALSE(renameGraphNode(doc, "bonus", destroyed).ok());
    CHECK_FALSE(renameGraphNode(doc, "bonus", "no spaces").ok());
    REQUIRE(doc.apply("remove", removeGraphNodes(doc, {destroyed}).edits));
    CHECK(graphLinks(doc).empty());
    CHECK_FALSE(findGraphNode(doc, destroyed).has_value());

    // Literals are checked against their pin's type.
    CHECK(setGraphLiteral(doc, "bonus", "amount", 3).ok());
    CHECK_FALSE(setGraphLiteral(doc, "bonus", "amount", "three").ok());
    CHECK_FALSE(setGraphLiteral(doc, "bonus", "exec", 1).ok());
    CHECK_FALSE(setGraphLiteral(doc, "bonus", "tank", 1).ok());
    REQUIRE(doc.apply("literal", setGraphLiteral(doc, "bonus", "amount", 3).edits));
    CHECK(graphNodes(doc)[*findGraphNode(doc, "bonus")]["inputs"]["amount"] == 3);
    REQUIRE(doc.apply("literal", setGraphLiteral(doc, "bonus", "amount", nullptr).edits));
    CHECK_FALSE(graphNodes(doc)[*findGraphNode(doc, "bonus")]["inputs"].contains("amount"));

    // Duplicates keep the links between the copies, not to the rest.
    const std::string event = add(doc, "event.tank_destroyed");
    link(doc, event + ".then", "bonus.exec");
    link(doc, event + ".killer", "bonus.tank");
    link(doc, event + ".killer", name + ".tank");
    std::vector<std::string> copies;
    const GraphEdits dup = duplicateGraphNodes(doc, {event, "bonus"}, {40, 40}, &copies);
    REQUIRE(dup.ok());
    REQUIRE(doc.apply("duplicate", dup.edits));
    REQUIRE(copies.size() == 2);
    CHECK(copies[0] != copies[1]);
    CHECK(graphLinks(doc).size() == 5);
    CHECK(checkGraphDocument(doc).graph.findNode(copies[1]) >= 0);
}

TEST_CASE("The diagram and the editor lay graphs out alike")
{
    std::string error;
    auto doc = MapDocument::load(dataDir() / "scripts" / "examples" / "kill_streak.json", &error);
    REQUIRE(doc.has_value());
    const script::CheckResult r = checkGraphDocument(*doc);
    const auto pos = script::layoutGraph(r.graph, [](const script::Node&) { return glm::vec2(100, 50); }, 20, 10);
    REQUIRE(pos.size() == r.graph.nodes.size());
    const int event = r.graph.findNode("destroyed");
    const int announce = r.graph.findNode("announce");
    CHECK(pos[static_cast<std::size_t>(event)].x < pos[static_cast<std::size_t>(announce)].x);
}

TEST_CASE("Showing one event hides the other events' chains, and only those")
{
    MapDocument doc = blank();
    // Tank destroyed: announce the victim, score the killer, and a name worked out but not used yet.
    const std::string destroyed = add(doc, "event.tank_destroyed");
    const std::string announce = add(doc, "message.all");
    const std::string name = add(doc, "tank.name");
    const std::string score = add(doc, "score.add_tank");
    const std::string unused = add(doc, "tank.name");
    link(doc, destroyed + ".then", announce + ".exec");
    link(doc, announce + ".then", score + ".exec");
    link(doc, destroyed + ".victim", name + ".tank");
    link(doc, name + ".result", announce + ".text");
    link(doc, destroyed + ".killer", score + ".tank");
    link(doc, destroyed + ".killer", unused + ".tank");
    // Tank spawned: greet it.
    const std::string spawned = add(doc, "event.tank_spawned");
    const std::string hello = add(doc, "message.all");
    const std::string name2 = add(doc, "tank.name");
    link(doc, spawned + ".then", hello + ".exec");
    link(doc, spawned + ".tank", name2 + ".tank");
    link(doc, name2 + ".result", hello + ".text");
    // In no chain: just added.
    const std::string loose = add(doc, "debug.log");

    const std::set<std::string> a{destroyed, announce, name, score, unused}, b{spawned, hello, name2};
    CHECK(graphChainOf(doc, destroyed) == a);
    CHECK(graphChainOf(doc, spawned) == b);
    CHECK(graphHiddenBesides(doc, destroyed) == b);
    CHECK(graphHiddenBesides(doc, spawned) == a);
    CHECK_FALSE(graphHiddenBesides(doc, destroyed).count(loose));
    // Not an event: nothing is hidden.
    CHECK(graphChainOf(doc, name).empty());
    CHECK(graphHiddenBesides(doc, name).empty());
    CHECK(graphHiddenBesides(doc, "").empty());

    // A hook's chain runs through its return.
    const std::string damage = add(doc, "hook.damage");
    const std::string back = add(doc, "hook.return");
    link(doc, damage + ".then", back + ".exec");
    CHECK(graphChainOf(doc, damage) == std::set<std::string>{damage, back});
    CHECK(graphHiddenBesides(doc, damage).count(announce));
}
