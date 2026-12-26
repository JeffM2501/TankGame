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

// A new, empty script.
DocJson BlankGraph(const std::string& name);

// The script's nodes and links (empty arrays if it has none).
const DocJson& GraphNodes(const MapDocument& doc);
const DocJson& GraphLinks(const MapDocument& doc);
std::optional<std::size_t> FindGraphNode(const MapDocument& doc, std::string_view id);
DocPointer GraphNodePath(std::size_t index);

// The graph as the game would load it (checked, with every diagnostic).
script::CheckResult CheckGraphDocument(const MapDocument& doc, const script::CheckOptions& options = {});

// An id for a new node of this type that the graph doesn't use ("branch", "branch_2").
std::string NewNodeId(const MapDocument& doc, std::string_view type);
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

// Adds a node of a registry type at a position. `variable` sets var.get/var.set's variable.
GraphEdits AddGraphNode(const MapDocument& doc, std::string_view type, glm::vec2 position, std::string* id = nullptr,
                        const std::string& variable = {});
// Removes nodes and every link to or from them.
GraphEdits RemoveGraphNodes(const MapDocument& doc, const std::vector<std::string>& ids);
// Copies nodes (and the links between them) offset by `by`; `ids` gets the copies' ids.
GraphEdits DuplicateGraphNodes(const MapDocument& doc, const std::vector<std::string>& ids, glm::vec2 by,
                               std::vector<std::string>* copies = nullptr);
GraphEdits MoveGraphNodes(const MapDocument& doc, const std::vector<std::pair<std::string, glm::vec2>>& positions);
// Gives a node a new id, and its links with it.
GraphEdits RenameGraphNode(const MapDocument& doc, const std::string& id, const std::string& newId);
// Sets an input pin's literal; a null value removes it (the pin's default).
GraphEdits SetGraphLiteral(const MapDocument& doc, const std::string& node, const std::string& pin,
                           const DocJson& value);
GraphEdits SetGraphNodeVariable(const MapDocument& doc, const std::string& node, const std::string& variable);

// Links an output to an input (either order is accepted: `a` and `b` are
// the pins as dragged). A data input or exec output that already has a link
// has it replaced. Refused, with the checker's reason, if the link is wrong.
GraphEdits LinkGraphPins(const MapDocument& doc, const GraphPin& a, const GraphPin& b,
                         const script::CheckOptions& options = {});
GraphEdits UnlinkGraph(const MapDocument& doc, const std::vector<std::size_t>& linkIndices);
// Every link to or from a pin.
GraphEdits UnlinkGraphPin(const MapDocument& doc, const GraphPin& pin);

// Positions for the nodes that have none (all of them laid out by link
// depth when none have one), as edits. `size` gives a node's size.
std::vector<DocEdit> LayoutUnplacedNodes(const MapDocument& doc,
                                         const std::function<glm::vec2(const script::Node&)>& size);

// The nodes an event or hook brings into play: the nodes its exec links reach,
// the nodes that feed their inputs (through pure nodes), and pure nodes they
// feed. Empty if `root` is no event or hook in the graph.
std::set<std::string> GraphChainOf(const MapDocument& doc, const std::string& root);
// The nodes to hide to show `root` alone: those in another event's or hook's
// chain and not in root's. Nodes in no chain (just added, not yet linked) stay.
std::set<std::string> GraphHiddenBesides(const MapDocument& doc, const std::string& root);

DocJson PositionJson(glm::vec2 p);
std::optional<glm::vec2> PositionOf(const DocJson& j);

} // namespace tg::edit
