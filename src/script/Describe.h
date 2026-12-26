#pragma once

// Human-readable forms of a checked graph: a text listing that follows each
// event's chain (values written as expressions), and an HTML page drawing the
// graph as boxes and wires. Used by scriptc; the editor shares the layout.

#include "script/Graph.h"

#include <glm/vec2.hpp>

#include <functional>
#include <string>
#include <vector>

namespace tg::script
{

[[nodiscard]] std::string DescribeGraph(const Graph& graph);

// A standalone HTML page with the graph drawn as SVG. Nodes with a "position"
// are drawn there; otherwise nodes are laid out in columns by link depth.
// Diagnostics, if any, are listed above the drawing.
[[nodiscard]] std::string GraphDiagramHtml(const Graph& graph, const std::vector<Diagnostic>& diagnostics = {});

// Places nodes in columns by link depth (events on the left, each node right
// of what runs or feeds it; pure nodes just left of their first user), each
// column as wide as its widest node. `size` gives a node's width and height.
[[nodiscard]] std::vector<glm::vec2> LayoutGraph(const Graph& graph, const std::function<glm::vec2(const Node&)>& size,
                                                 float gapX, float gapY);

// A text listing of the node registry, grouped by category.
[[nodiscard]] std::string DescribeRegistry();

} // namespace tg::script
