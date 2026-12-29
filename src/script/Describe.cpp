#include "script/Describe.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <map>
#include <set>

namespace tg::script
{

namespace
{

std::string PinTypeText(const PinDecl& p)
{
    if (p.wildcard)
    {
        return p.type.list ? "list<T>" : "T";
    }
    return TypeName(p.type);
}

std::string LiteralText(const Json& v)
{
    if (v.is_null())
    {
        return "none";
    }
    return v.dump();
}

const char* ScopeName(VariableScope scope)
{
    switch (scope)
    {
    case VariableScope::ROOM:
        return "room";
    case VariableScope::TANK:
        return "tank";
    case VariableScope::LOCAL:
        return "local";
    }
    return "";
}

// "award(tank: tank, points: int = 1) -> total: int"
std::string Signature(const Function& f)
{
    auto pins = [](const std::vector<PinDecl>& list)
    {
        std::string s;
        for (const PinDecl& p : list)
        {
            s += (s.empty() ? "" : ", ") + p.name + ": " + PinTypeText(p) +
                 (p.defaultValue.is_null() ? "" : " = " + LiteralText(p.defaultValue));
        }
        return s;
    };
    return f.name + "(" + pins(f.inputs) + ")" + (f.outputs.empty() ? "" : " -> " + pins(f.outputs));
}

std::string ImportedFrom(const Function& f)
{
    return f.import.empty() ? "" : "   (from " + FunctionFileName(f.import) + ")";
}

class Lister
{
public:
    explicit Lister(const Graph& g) : m_g(g)
    {
    }

    std::string Run()
    {
        Out((m_g.library ? "function file \"" : "script \"") + m_g.name + "\"");
        if (!m_g.library)
        {
            Out(": " + std::to_string(m_g.nodes.size()) + " nodes, " + std::to_string(m_g.links.size()) + " links");
        }
        if (!m_g.functions.empty())
        {
            Out(", " + std::to_string(m_g.functions.size()) + " functions");
        }
        for (const std::string& name : m_g.imports)
        {
            Out(", imports " + name);
        }
        Out("\n");
        if (!m_g.description.empty())
        {
            Out("  " + m_g.description + "\n");
        }
        if (!m_g.variables.empty())
        {
            Out("variables:\n");
            for (const Variable& v : m_g.variables)
            {
                Out("  " + std::string(ScopeName(v.scope)) + " " + VariableText(v));
            }
        }
        Chains();
        for (const auto& f : m_g.functions)
        {
            m_text += Lister(f->body).RunFunction(*f);
        }
        return m_text;
    }

    std::string RunFunction(const Function& f)
    {
        m_function = true;
        Out("\n" + std::string(f.pure ? "pure " : "") + "function " + Signature(f) + ImportedFrom(f) + "\n");
        if (!f.description.empty())
        {
            Out("  # " + f.description + "\n");
        }
        for (const Variable& v : m_g.variables)
        {
            if (v.scope == VariableScope::LOCAL)
            {
                Out("  local " + VariableText(v));
            }
        }
        Chains();
        return m_text;
    }

private:
    const Graph& m_g;
    std::string m_text;
    bool m_function = false; // the graph is a function's

    static std::string VariableText(const Variable& v)
    {
        return TypeName(v.type) + " " + v.name + " = " + LiteralText(v.initial) +
               (v.description.empty() ? "" : "   # " + v.description) + "\n";
    }

    // Each event's chain (or the function's), and what nothing runs.
    void Chains()
    {
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i)
        {
            const Node& n = m_g.nodes[i];
            if (n.decl->special == NodeSpecial::FUNCTION_ENTRY && n.decl->kind == NodeKind::EVENT)
            {
                std::set<std::size_t> seen{i};
                Chain(i, 0, 1, seen);
                continue;
            }
            if (n.decl->special == NodeSpecial::FUNCTION_RETURN && n.decl->kind == NodeKind::PURE_VALUE)
            {
                std::set<std::size_t> seen; // a pure function's answer
                Step(i, 1, seen);
                continue;
            }
            if (n.decl->kind != NodeKind::EVENT && n.decl->kind != NodeKind::HOOK)
            {
                continue;
            }
            Out("\non " + n.decl->title + " [" + n.id + "]");
            std::string values;
            for (std::size_t p = 1; p < n.decl->outputs.size(); ++p)
            {
                values += (values.empty() ? "" : ", ") + n.decl->outputs[p].name + ": " + TypeName(n.OutputType(p));
            }
            if (!values.empty())
            {
                Out(" (" + values + ")");
            }
            if (n.decl->hookResult)
            {
                Out(" -> answers " + TypeName(*n.decl->hookResult));
            }
            Out("\n");
            std::set<std::size_t> seen{i};
            Chain(i, 0, 1, seen);
        }
        std::vector<std::string> unreached;
        for (const Node& n : m_g.nodes)
        {
            if (n.decl->kind != NodeKind::PURE_VALUE && n.owners.empty())
            {
                unreached.push_back(n.id);
            }
        }
        if (!unreached.empty())
        {
            Out(m_function ? "  never run:" : "\nnot run by any event:");
            for (const auto& id : unreached)
            {
                Out(" " + id);
            }
            Out("\n");
        }
    }

    void Out(const std::string& s)
    {
        m_text += s;
    }

    static std::string Indent(int depth)
    {
        return std::string(static_cast<std::size_t>(depth) * 2, ' ');
    }

    std::string Expression(std::size_t node, std::size_t pin, int depth)
    {
        const int link = m_g.LinkInto(node, pin);
        const Node& n = m_g.nodes[node];
        const PinDecl& p = n.decl->inputs[pin];
        if (link < 0)
        {
            if (n.literals.contains(p.name))
            {
                return LiteralText(n.literals[p.name]);
            }
            if (!p.defaultValue.is_null())
            {
                return LiteralText(p.defaultValue);
            }
            return "none";
        }
        const Link& l = m_g.links[static_cast<std::size_t>(link)];
        return ValueOf(l.from.node, l.from.pin, depth);
    }

    std::string ValueOf(std::size_t node, std::size_t pin, int depth)
    {
        const Node& n = m_g.nodes[node];
        const PinDecl& out = n.decl->outputs[pin];
        if (n.decl->kind != NodeKind::PURE_VALUE || depth > 6)
        {
            return n.id + "." + out.name;
        }
        std::string s;
        if (n.decl->special == NodeSpecial::VARIABLE_GET)
        {
            s = "var " + n.variable;
            const int tank = n.decl->InputIndex("tank");
            if (tank >= 0 && m_g.LinkInto(node, static_cast<std::size_t>(tank)) >= 0)
            {
                s += "[" + Expression(node, static_cast<std::size_t>(tank), depth + 1) + "]";
            }
            return s;
        }
        if (n.decl->special == NodeSpecial::FUNCTION_ENTRY)
        {
            return n.id + "." + out.name;
        }
        s = (n.function.empty() ? n.type : n.function) + "(";
        bool first = true;
        for (std::size_t i = 0; i < n.decl->inputs.size(); ++i)
        {
            s += (first ? "" : ", ") + n.decl->inputs[i].name + ": " + Expression(node, i, depth + 1);
            first = false;
        }
        s += ")";
        if (n.decl->outputs.size() > 1)
        {
            s += "." + out.name;
        }
        return s;
    }

    void Chain(std::size_t node, int depth, int lineDepth, std::set<std::size_t>& seen)
    {
        (void)depth;
        const Node& n = m_g.nodes[node];
        // Outputs that carry on: exec outputs with a link.
        std::vector<std::pair<std::string, std::size_t>> next;
        for (std::size_t p = 0; p < n.decl->outputs.size(); ++p)
        {
            if (!n.decl->outputs[p].type.IsExec())
            {
                continue;
            }
            for (std::size_t l : m_g.LinksFrom(node, p))
            {
                next.push_back({n.decl->outputs[p].name, m_g.links[l].to.node});
            }
        }
        const bool single = next.size() == 1 && next[0].first == "then";
        for (const auto& [name, target] : next)
        {
            int d = lineDepth;
            if (!single)
            {
                Out(Indent(lineDepth) + name + ":\n");
                d = lineDepth + 1;
            }
            Step(target, d, seen);
        }
    }

    void Step(std::size_t node, int lineDepth, std::set<std::size_t>& seen)
    {
        const Node& n = m_g.nodes[node];
        if (seen.contains(node))
        {
            Out(Indent(lineDepth) + "-> back to [" + n.id + "]\n");
            return;
        }
        seen.insert(node);
        std::string line =
            Indent(lineDepth) + (n.function.empty() ? "" : "Call ") + n.decl->title + " [" + n.id + "]";
        if (!n.variable.empty())
        {
            line += " " + n.variable;
        }
        std::string args;
        for (std::size_t p = 0; p < n.decl->inputs.size(); ++p)
        {
            const PinDecl& pin = n.decl->inputs[p];
            if (pin.type.IsExec())
            {
                continue;
            }
            if (pin.optional && m_g.LinkInto(node, p) < 0 && !n.literals.contains(pin.name))
            {
                continue;
            }
            args += (args.empty() ? "" : ", ") + pin.name + ": " + Expression(node, p, 0);
        }
        if (!args.empty())
        {
            line += "  " + args;
        }
        Out(line + "\n");
        Chain(node, 0, lineDepth, seen);
    }
};

// --- Diagram ---------------------------------------------------------------

std::string Escape(const std::string& s)
{
    std::string r;
    r.reserve(s.size());
    for (char c : s)
    {
        switch (c)
        {
        case '&':
            r += "&amp;";
            break;
        case '<':
            r += "&lt;";
            break;
        case '>':
            r += "&gt;";
            break;
        case '"':
            r += "&quot;";
            break;
        default:
            r += c;
        }
    }
    return r;
}

const char* TypeColour(ValueType t)
{
    switch (t.base)
    {
    case BaseType::EXEC:
        return "#e8e8e8";
    case BaseType::BOOL:
        return "#d0504a";
    case BaseType::INT:
        return "#2fb39a";
    case BaseType::FLOAT:
        return "#86c24a";
    case BaseType::VEC3:
        return "#e0b43a";
    case BaseType::STRING:
        return "#d45fd4";
    case BaseType::TANK:
        return "#4f8ff0";
    case BaseType::TEAM:
        return "#f08a4f";
    case BaseType::FLAG:
        return "#f0d04f";
    case BaseType::ENTITY:
        return "#a0a0a0";
    }
    return "#ffffff";
}

const char* KindColour(NodeKind k)
{
    switch (k)
    {
    case NodeKind::EVENT:
        return "#9b2f2f";
    case NodeKind::HOOK:
        return "#a0602a";
    case NodeKind::ACTION:
        return "#2f5a8a";
    case NodeKind::FLOW:
        return "#555a60";
    case NodeKind::PURE_VALUE:
        return "#2f7050";
    }
    return "#444";
}

std::string Num(float v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f", static_cast<double>(v));
    return buf;
}

} // namespace

std::string DescribeGraph(const Graph& graph)
{
    return Lister(graph).Run();
}

std::vector<glm::vec2> LayoutGraph(const Graph& g, const std::function<glm::vec2(const Node&)>& size, float gapX,
                                   float gapY)
{
    const std::size_t count = g.nodes.size();
    std::vector<glm::vec2> pos(count);
    // Columns by depth (longest path, back edges ignored).
    std::vector<std::vector<std::size_t>> next(count);
    for (const Link& l : g.links)
    {
        next[l.from.node].push_back(l.to.node);
    }
    std::vector<int> depth(count, 0), colour(count, 0);
    std::vector<std::size_t> order;
    std::function<void(std::size_t)> visit = [&](std::size_t n)
    {
        colour[n] = 1;
        for (std::size_t m : next[n])
        {
            if (colour[m] == 0)
            {
                visit(m);
            }
        }
        colour[n] = 2;
        order.push_back(n);
    };
    for (std::size_t i = 0; i < count; ++i)
    {
        if (colour[i] == 0)
        {
            visit(i);
        }
    }
    std::reverse(order.begin(), order.end()); // topological where acyclic
    std::vector<std::size_t> rank(count);
    for (std::size_t i = 0; i < order.size(); ++i)
    {
        rank[order[i]] = i;
    }
    for (std::size_t n : order)
    {
        for (std::size_t m : next[n])
        {
            if (rank[m] > rank[n])
            {
                depth[m] = std::max(depth[m], depth[n] + 1);
            }
        }
    }
    // Pure nodes sit just left of the first node that uses them.
    for (auto it = order.rbegin(); it != order.rend(); ++it)
    {
        const std::size_t n = *it;
        if (!g.nodes[n].decl || g.nodes[n].decl->kind != NodeKind::PURE_VALUE || next[n].empty())
        {
            continue;
        }
        int use = 1 << 30;
        for (std::size_t m : next[n])
        {
            use = std::min(use, depth[m]);
        }
        depth[n] = std::max(0, use - 1);
    }
    std::map<int, float> columnWidth;
    for (std::size_t i = 0; i < count; ++i)
    {
        columnWidth[depth[i]] = std::max(columnWidth[depth[i]], size(g.nodes[i]).x);
    }
    std::map<int, float> columnX;
    float x = 0.0f;
    for (const auto& [column, width] : columnWidth)
    {
        columnX[column] = x;
        x += width + gapX;
    }
    std::map<int, float> columnY;
    for (std::size_t i = 0; i < count; ++i)
    {
        float& y = columnY[depth[i]];
        pos[i] = {columnX[depth[i]], y};
        y += size(g.nodes[i]).y + gapY;
    }
    return pos;
}

namespace
{

// One graph's boxes and wires, as an SVG element.
std::string GraphSvg(const Graph& g)
{
    constexpr float WIDTH = 230.0f, HEADER = 24.0f, ROW = 18.0f, GAP_X = 70.0f, GAP_Y = 24.0f;
    const std::size_t count = g.nodes.size();
    auto height = [&](const Node& n)
    {
        return HEADER + ROW * static_cast<float>(std::max(n.decl->inputs.size(), n.decl->outputs.size())) + 8.0f;
    };

    // Positions: the file's, or columns by depth.
    std::vector<glm::vec2> pos(count);
    const bool placed = count > 0 && std::all_of(g.nodes.begin(), g.nodes.end(),
                                                 [](const Node& n)
                                                 {
                                                     return n.position.has_value();
                                                 });
    if (placed)
    {
        for (std::size_t i = 0; i < count; ++i)
        {
            pos[i] = *g.nodes[i].position;
        }
    }
    else
    {
        pos = LayoutGraph(
            g,
            [&](const Node& n)
            {
                return glm::vec2(WIDTH, height(n));
            },
            GAP_X, GAP_Y);
    }
    glm::vec2 lo{0.0f}, hi{0.0f};
    for (std::size_t i = 0; i < count; ++i)
    {
        lo = glm::min(lo, pos[i]);
        hi = glm::max(hi, pos[i] + glm::vec2(WIDTH, height(g.nodes[i])));
    }
    const float margin = 40.0f;
    const glm::vec2 offset = glm::vec2(margin) - lo;
    const glm::vec2 size = hi - lo + glm::vec2(2.0f * margin);
    auto inputAt = [&](std::size_t n, std::size_t p)
    {
        return pos[n] + offset + glm::vec2(0.0f, HEADER + ROW * (static_cast<float>(p) + 0.5f));
    };
    auto outputAt = [&](std::size_t n, std::size_t p)
    {
        return pos[n] + offset + glm::vec2(WIDTH, HEADER + ROW * (static_cast<float>(p) + 0.5f));
    };

    std::string h;
    h += "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" + Num(size.x) + "\" height=\"" + Num(size.y) + "\">\n";

    for (const Link& l : g.links)
    {
        const Node& a = g.nodes[l.from.node];
        const glm::vec2 p0 = outputAt(l.from.node, l.from.pin);
        const glm::vec2 p1 = inputAt(l.to.node, l.to.pin);
        const float bend = std::max(40.0f, std::abs(p1.x - p0.x) * 0.5f);
        const ValueType t = a.OutputType(l.from.pin);
        h += "<path d=\"M" + Num(p0.x) + "," + Num(p0.y) + " C" + Num(p0.x + bend) + "," + Num(p0.y) + " " +
             Num(p1.x - bend) + "," + Num(p1.y) + " " + Num(p1.x) + "," + Num(p1.y) + "\" fill=\"none\" stroke=\"" +
             TypeColour(t) + "\" stroke-width=\"" + (t.IsExec() ? "3" : "2") + "\" opacity=\"0.85\"/>\n";
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        const Node& n = g.nodes[i];
        const glm::vec2 p = pos[i] + offset;
        const float hgt = height(n);
        h += "<g><title>" + Escape(n.id + " (" + n.type + "): " + n.decl->description) + "</title>\n";
        h += "<rect x=\"" + Num(p.x) + "\" y=\"" + Num(p.y) + "\" width=\"" + Num(WIDTH) + "\" height=\"" + Num(hgt) +
             "\" rx=\"6\" fill=\"#2a2d31\" stroke=\"#4a4f55\"/>\n";
        h += "<rect x=\"" + Num(p.x) + "\" y=\"" + Num(p.y) + "\" width=\"" + Num(WIDTH) + "\" height=\"" +
             Num(HEADER) + "\" rx=\"6\" fill=\"" + KindColour(n.decl->kind) + "\"/>\n";
        std::string title = n.decl->title;
        if (!n.variable.empty())
        {
            title += ": " + n.variable;
        }
        h += "<text class=\"title\" x=\"" + Num(p.x + 8) + "\" y=\"" + Num(p.y + 16) + "\">" + Escape(title) +
             "</text>\n";
        // The id on the right, if it fits beside the title (about 7 px a character).
        if (static_cast<float>(title.size() + n.id.size()) * 7.0f + 24.0f < WIDTH)
        {
            h += "<text x=\"" + Num(p.x + WIDTH - 6) + "\" y=\"" + Num(p.y + 16) +
                 "\" text-anchor=\"end\" fill=\"#ccc\">" + Escape(n.id) + "</text>\n";
        }
        const bool tankless =
            n.variableIndex >= 0 && g.variables[static_cast<std::size_t>(n.variableIndex)].scope != VariableScope::TANK;
        for (std::size_t k = 0; k < n.decl->inputs.size(); ++k)
        {
            const PinDecl& pin = n.decl->inputs[k];
            if (tankless && pin.name == "tank")
            {
                continue; // only per-tank variables have one
            }
            const glm::vec2 at = inputAt(i, k);
            const ValueType t = (pin.wildcard && !n.wildcard) ? pin.type : n.InputType(k);
            h += "<circle cx=\"" + Num(at.x) + "\" cy=\"" + Num(at.y) + "\" r=\"5\" fill=\"" + TypeColour(t) + "\"/>\n";
            std::string label = pin.name;
            if (n.literals.contains(pin.name) && g.LinkInto(i, k) < 0)
            {
                label += " = " + LiteralText(n.literals[pin.name]);
            }
            h += "<text x=\"" + Num(at.x + 10) + "\" y=\"" + Num(at.y + 4) + "\">" + Escape(label) + "</text>\n";
        }
        for (std::size_t k = 0; k < n.decl->outputs.size(); ++k)
        {
            const PinDecl& pin = n.decl->outputs[k];
            const glm::vec2 at = outputAt(i, k);
            const ValueType t = (pin.wildcard && !n.wildcard) ? pin.type : n.OutputType(k);
            h += "<circle cx=\"" + Num(at.x) + "\" cy=\"" + Num(at.y) + "\" r=\"5\" fill=\"" + TypeColour(t) + "\"/>\n";
            h += "<text x=\"" + Num(at.x - 10) + "\" y=\"" + Num(at.y + 4) + "\" text-anchor=\"end\">" +
                 Escape(pin.name) + "</text>\n";
        }
        h += "</g>\n";
    }
    h += "</svg>\n";
    return h;
}

// "12 nodes, 14 links" and the variables (of a function: its locals).
std::string GraphSummary(const Graph& g, bool function)
{
    std::string h =
        "<p>" + std::to_string(g.nodes.size()) + " nodes, " + std::to_string(g.links.size()) + " links";
    for (const Variable& v : g.variables)
    {
        if (function && v.scope != VariableScope::LOCAL)
        {
            continue;
        }
        h += " &middot; " + std::string(ScopeName(v.scope)) + " " + Escape(TypeName(v.type)) + " <b>" +
             Escape(v.name) + "</b> = " + Escape(LiteralText(v.initial));
    }
    return h + "</p>\n";
}

} // namespace

std::string GraphDiagramHtml(const Graph& g, const std::vector<Diagnostic>& diagnostics)
{
    std::string h;
    h += "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"><title>" + Escape(g.name) + "</title>\n";
    h += "<style>body{background:#1d1f22;color:#ddd;font:13px sans-serif;margin:16px}"
         "h1{font-size:18px;margin:0 0 4px}h2{font-size:15px;margin:24px 0 4px}p{margin:2px 0 8px;color:#aaa}"
         ".err{color:#ff7b72}.warn{color:#e3b341}svg text{font:12px sans-serif;fill:#ddd}"
         "svg .title{font-weight:bold;fill:#fff}svg .lit{fill:#9ab}</style></head><body>\n";
    h += "<h1>" + Escape(g.name) + "</h1>\n";
    if (!g.description.empty())
    {
        h += "<p>" + Escape(g.description) + "</p>\n";
    }
    h += GraphSummary(g, false);
    for (const Diagnostic& d : diagnostics)
    {
        h += std::string("<div class=\"") + (d.severity == Diagnostic::Severity::FAILURE ? "err" : "warn") + "\">" +
             Escape(d.Text()) + "</div>\n";
    }
    if (!g.library)
    {
        h += GraphSvg(g);
    }
    for (const auto& f : g.functions)
    {
        h += "<h2>" + std::string(f->pure ? "pure " : "") + "function " + Escape(Signature(*f) + ImportedFrom(*f)) + "</h2>\n";
        if (!f->description.empty())
        {
            h += "<p>" + Escape(f->description) + "</p>\n";
        }
        h += GraphSummary(f->body, true) + GraphSvg(f->body);
    }
    h += "</body></html>\n";
    return h;
}

std::string DescribeRegistry()
{
    std::string s;
    std::string category;
    for (const NodeDecl& d : NodeRegistry())
    {
        if (d.category != category)
        {
            category = d.category;
            s += "\n" + category + "\n";
        }
        s += "  " + d.type + " (" + KindName(d.kind) + "): " + d.description + "\n";
        auto pins = [&](const std::vector<PinDecl>& list, const char* dir)
        {
            for (const PinDecl& p : list)
            {
                if (p.type.IsExec() && (p.name == "exec" || p.name == "then"))
                {
                    continue;
                }
                s += std::string("      ") + dir + " " + p.name + ": " + PinTypeText(p);
                if (!p.defaultValue.is_null())
                {
                    s += " = " + p.defaultValue.dump();
                }
                if (p.optional)
                {
                    s += " (optional)";
                }
                if (!p.options.empty())
                {
                    s += " (";
                    for (std::size_t i = 0; i < p.options.size(); ++i)
                    {
                        s += (i ? "|" : "") + p.options[i];
                    }
                    s += ")";
                }
                if (!p.description.empty())
                {
                    s += "  " + p.description;
                }
                s += "\n";
            }
        };
        pins(d.inputs, "in ");
        pins(d.outputs, "out");
        if (d.hookResult)
        {
            s += "      answers " + TypeName(*d.hookResult) + "\n";
        }
        if (!d.wildcardAllowed.empty())
        {
            s += "      T is one of";
            for (ValueType t : d.wildcardAllowed)
            {
                s += " " + TypeName(t);
            }
            s += "\n";
        }
    }
    s += "\nFunctions (a script's own or imported ones; their pins are the function's inputs and outputs)\n"
         "  function.call: Runs a function (setting \"function\"), or works out its values if it is pure.\n"
         "  function.entry: In a function: where it starts, with its inputs.\n"
         "  function.return: In a function: ends it with its outputs.\n";
    return s;
}

} // namespace tg::script
