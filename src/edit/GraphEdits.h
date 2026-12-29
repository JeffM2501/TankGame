#pragma once

// Edits to a node-graph script open in the editor (script/Graph.h has the
// file format). Each returns the document edits to make, as one undoable
// step, or none (with a reason) when the edit can't be made. Links are
// checked the way scriptc checks them: a link is refused if the graph with
// it has an error the graph without it hadn't.
//
// The editor also keeps, in fields the game ignores:
//   "position": [x, y] on each node (canvas units, y down)
//   "comments": [{ "text", "position": [x, y], "size": [w, h], "color": [r, g, b] }]
// A comment is a frame: moving it moves the nodes inside it.

#include "edit/MapDocument.h"
#include "script/Graph.h"

#include <glm/vec2.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace tg::edit
{

// One end of a link: "node.pin".
struct GraphPin
{
    std::string node;
    std::string pin;
    bool operator==(const GraphPin&) const = default;
    [[nodiscard]] std::string Text() const
    {
        return node + "." + pin;
    }
};

std::optional<GraphPin> ParseGraphPin(std::string_view text);

// A new, empty script, and a new, empty function file (shared functions: see script/Graph.h).
DocJson BlankGraph(const std::string& name);
DocJson BlankFunctionFile(const std::string& name);
bool IsFunctionFile(const DocJson& json);
// The function files a script imports, by name.
std::vector<std::string> GraphImports(const DocJson& json);

// Which graph of a script to look at or edit: its own, or a function's. A
// document stands for the script's own graph. It only refers to the document.
struct GraphRef
{
    const MapDocument& doc;
    std::string function; // empty: the script's own
    GraphRef(const MapDocument& d, std::string f = {}) : doc(d), function(std::move(f))
    {
    }
    // The JSON object with the graph's "nodes" and "links" (null if there is no such function).
    [[nodiscard]] const DocJson& Json() const;
    // Where that is in the document: "" or "/functions/2".
    [[nodiscard]] std::string Path() const;
};

// The index of a function in the file's "functions".
std::optional<std::size_t> FindGraphFunction(const MapDocument& doc, std::string_view name);

// A script's node types: the registry's, and those its functions' signatures
// (its own and the imported ones) make. Declarations live as long as this (or a copy of it) does.
class GraphDecls
{
public:
    GraphDecls() = default;
    explicit GraphDecls(const MapDocument& doc);
    // The type of a node of a graph; `function` is whose graph it is in. Null if unknown.
    [[nodiscard]] const script::NodeDecl* Of(const DocJson& node, const std::string& function) const;
    [[nodiscard]] const script::Function* Find(std::string_view name) const;
    // The script's own functions, then the imported ones.
    [[nodiscard]] const std::vector<std::shared_ptr<const script::Function>>& Functions() const
    {
        return m_functions;
    }

private:
    std::vector<std::shared_ptr<const script::Function>> m_functions;
};

// The function a function.call node calls (empty for other nodes).
std::string CalledFunction(const DocJson& node);

// A graph's nodes and links (empty arrays if it has none).
const DocJson& GraphNodes(const GraphRef& graph);
const DocJson& GraphLinks(const GraphRef& graph);
std::optional<std::size_t> FindGraphNode(const GraphRef& graph, std::string_view id);

// The graph as the game would load it (checked, with every diagnostic).
script::CheckResult CheckGraphDocument(const MapDocument& doc, const script::CheckOptions& options = {});

// The graph as checked: the script's, or a function's body. Null if there is no such function.
const script::Graph* CheckedGraph(const script::CheckResult& checked, const std::string& function);

// An id for a new node of this type that the graph doesn't use ("branch", "branch_2").
std::string NewNodeId(const GraphRef& graph, std::string_view type, const std::string& subject = {});
bool IsValidNodeId(std::string_view id);

struct GraphEdits
{
    std::vector<DocEdit> edits;
    std::string error; // why there are none
    [[nodiscard]] bool Ok() const
    {
        return !edits.empty();
    }
};

// Adds a node at a position. `subject` is var.get and var.set's variable, or the function
// a function.call calls. Refused where the node can't be (an event in a function, say).
GraphEdits AddGraphNode(const GraphRef& graph, std::string_view type, glm::vec2 position, std::string* id = nullptr,
                        const std::string& subject = {});
// Removes nodes and every link to or from them.
GraphEdits RemoveGraphNodes(const GraphRef& graph, const std::vector<std::string>& ids);
// Copies nodes (but no function's entry, and the links between them) offset by `by`; `ids` gets the copies' ids.
GraphEdits DuplicateGraphNodes(const GraphRef& graph, const std::vector<std::string>& ids, glm::vec2 by,
                               std::vector<std::string>* copies = nullptr);
GraphEdits MoveGraphNodes(const GraphRef& graph, const std::vector<std::pair<std::string, glm::vec2>>& positions);
// Gives a node a new id, and its links with it.
GraphEdits RenameGraphNode(const GraphRef& graph, const std::string& id, const std::string& newId);
// Sets an input pin's literal; a null value removes it (the pin's default).
GraphEdits SetGraphLiteral(const GraphRef& graph, const std::string& node, const std::string& pin,
                           const DocJson& value);
GraphEdits SetGraphNodeVariable(const GraphRef& graph, const std::string& node, const std::string& variable);

// Links an output to an input (either order is accepted: `a` and `b` are
// the pins as dragged). A data input or exec output that already has a link
// has it replaced. Refused, with the checker's reason, if the link is wrong.
GraphEdits LinkGraphPins(const GraphRef& graph, const GraphPin& a, const GraphPin& b,
                         const script::CheckOptions& options = {});
GraphEdits UnlinkGraph(const GraphRef& graph, const std::vector<std::size_t>& linkIndices);
// Every link to or from a pin.
GraphEdits UnlinkGraphPin(const GraphRef& graph, const GraphPin& pin);

// Positions for the nodes that have none (all of them laid out by link
// depth when none have one), as edits. `size` gives a node's size.
std::vector<DocEdit> LayoutUnplacedNodes(const GraphRef& graph,
                                         const std::function<glm::vec2(const script::Node&)>& size);

// The nodes an event or hook brings into play: the nodes its exec links reach,
// the nodes that feed their inputs (through pure nodes), and pure nodes they
// feed. Empty if `root` is no event or hook in the graph.
std::set<std::string> GraphChainOf(const GraphRef& graph, const std::string& root);
// The nodes to hide to show `root` alone: those in another event's or hook's
// chain and not in root's. Nodes in no chain (just added, not yet linked) stay.
std::set<std::string> GraphHiddenBesides(const GraphRef& graph, const std::string& root);

DocJson PositionJson(glm::vec2 p);
std::optional<glm::vec2> PositionOf(const DocJson& j);

} // namespace tg::edit
