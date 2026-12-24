#include "script/Describe.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <map>
#include <set>

namespace tg::script {

namespace {

std::string pinTypeText(const PinDecl& p)
{
    if (p.wildcard)
        return p.type.list ? "list<T>" : "T";
    return typeName(p.type);
}

std::string literalText(const Json& v)
{
    if (v.is_null())
        return "none";
    return v.dump();
}

class Lister {
public:
    explicit Lister(const Graph& g) : m_g(g) {}

    std::string run()
    {
        out("script \"" + m_g.name + "\": " + std::to_string(m_g.nodes.size()) + " nodes, " +
            std::to_string(m_g.links.size()) + " links\n");
        if (!m_g.description.empty())
            out("  " + m_g.description + "\n");
        if (!m_g.variables.empty()) {
            out("variables:\n");
            for (const Variable& v : m_g.variables) {
                out("  " + std::string(v.scope == VariableScope::Room ? "room " : "tank ") + typeName(v.type) + " " +
                    v.name + " = " + literalText(v.initial));
                if (!v.description.empty())
                    out("   # " + v.description);
                out("\n");
            }
        }
        for (std::size_t i = 0; i < m_g.nodes.size(); ++i) {
            const Node& n = m_g.nodes[i];
            if (n.decl->kind != NodeKind::Event && n.decl->kind != NodeKind::Hook)
                continue;
            out("\non " + n.decl->title + " [" + n.id + "]");
            std::string values;
            for (std::size_t p = 1; p < n.decl->outputs.size(); ++p)
                values += (values.empty() ? "" : ", ") + n.decl->outputs[p].name + ": " +
                          typeName(n.outputType(p));
            if (!values.empty())
                out(" (" + values + ")");
            if (n.decl->hookResult)
                out(" -> answers " + typeName(*n.decl->hookResult));
            out("\n");
            std::set<std::size_t> seen{i};
            chain(i, 0, 1, seen);
        }
        std::vector<std::string> unreached;
        for (const Node& n : m_g.nodes)
            if (n.decl->kind != NodeKind::Pure && n.owners.empty())
                unreached.push_back(n.id);
        if (!unreached.empty()) {
            out("\nnot run by any event:");
            for (const auto& id : unreached)
                out(" " + id);
            out("\n");
        }
        return m_text;
    }

private:
    const Graph& m_g;
    std::string m_text;

    void out(const std::string& s) { m_text += s; }

    static std::string indent(int depth) { return std::string(static_cast<std::size_t>(depth) * 2, ' '); }

    std::string expression(std::size_t node, std::size_t pin, int depth)
    {
        const int link = m_g.linkInto(node, pin);
        const Node& n = m_g.nodes[node];
        const PinDecl& p = n.decl->inputs[pin];
        if (link < 0) {
            if (n.literals.contains(p.name))
                return literalText(n.literals[p.name]);
            if (!p.defaultValue.is_null())
                return literalText(p.defaultValue);
            return "none";
        }
        const Link& l = m_g.links[static_cast<std::size_t>(link)];
        return valueOf(l.from.node, l.from.pin, depth);
    }

    std::string valueOf(std::size_t node, std::size_t pin, int depth)
    {
        const Node& n = m_g.nodes[node];
        const PinDecl& out = n.decl->outputs[pin];
        if (n.decl->kind != NodeKind::Pure || depth > 6)
            return n.id + "." + out.name;
        std::string s;
        if (n.decl->special == NodeSpecial::VariableGet) {
            s = "var " + n.variable;
            const int tank = n.decl->inputIndex("tank");
            if (tank >= 0 && m_g.linkInto(node, static_cast<std::size_t>(tank)) >= 0)
                s += "[" + expression(node, static_cast<std::size_t>(tank), depth + 1) + "]";
            return s;
        }
        s = n.type + "(";
        bool first = true;
        for (std::size_t i = 0; i < n.decl->inputs.size(); ++i) {
            s += (first ? "" : ", ") + n.decl->inputs[i].name + ": " + expression(node, i, depth + 1);
            first = false;
        }
        s += ")";
        if (n.decl->outputs.size() > 1)
            s += "." + out.name;
        return s;
    }

    void chain(std::size_t node, int depth, int lineDepth, std::set<std::size_t>& seen)
    {
        (void)depth;
        const Node& n = m_g.nodes[node];
        // Outputs that carry on: exec outputs with a link.
        std::vector<std::pair<std::string, std::size_t>> next;
        for (std::size_t p = 0; p < n.decl->outputs.size(); ++p) {
            if (!n.decl->outputs[p].type.isExec())
                continue;
            for (std::size_t l : m_g.linksFrom(node, p))
                next.push_back({n.decl->outputs[p].name, m_g.links[l].to.node});
        }
        const bool single = next.size() == 1 && next[0].first == "then";
        for (const auto& [name, target] : next) {
            int d = lineDepth;
            if (!single) {
                out(indent(lineDepth) + name + ":\n");
                d = lineDepth + 1;
            }
            step(target, d, seen);
        }
    }

    void step(std::size_t node, int lineDepth, std::set<std::size_t>& seen)
    {
        const Node& n = m_g.nodes[node];
        if (seen.contains(node)) {
            out(indent(lineDepth) + "-> back to [" + n.id + "]\n");
            return;
        }
        seen.insert(node);
        std::string line = indent(lineDepth) + n.decl->title + " [" + n.id + "]";
        if (!n.variable.empty())
            line += " " + n.variable;
        std::string args;
        for (std::size_t p = 0; p < n.decl->inputs.size(); ++p) {
            const PinDecl& pin = n.decl->inputs[p];
            if (pin.type.isExec())
                continue;
            if (pin.optional && m_g.linkInto(node, p) < 0 && !n.literals.contains(pin.name))
                continue;
            args += (args.empty() ? "" : ", ") + pin.name + ": " + expression(node, p, 0);
        }
        if (!args.empty())
            line += "  " + args;
        out(line + "\n");
        chain(node, 0, lineDepth, seen);
    }
};

// --- Diagram ---------------------------------------------------------------

std::string escape(const std::string& s)
{
    std::string r;
    r.reserve(s.size());
    for (char c : s) {
        switch (c) {
        case '&': r += "&amp;"; break;
        case '<': r += "&lt;"; break;
        case '>': r += "&gt;"; break;
        case '"': r += "&quot;"; break;
        default: r += c;
        }
    }
    return r;
}

const char* typeColour(ValueType t)
{
    switch (t.base) {
    case BaseType::Exec: return "#e8e8e8";
    case BaseType::Bool: return "#d0504a";
    case BaseType::Int: return "#2fb39a";
    case BaseType::Float: return "#86c24a";
    case BaseType::Vec3: return "#e0b43a";
    case BaseType::String: return "#d45fd4";
    case BaseType::Tank: return "#4f8ff0";
    case BaseType::Team: return "#f08a4f";
    case BaseType::Flag: return "#f0d04f";
    case BaseType::Entity: return "#a0a0a0";
    }
    return "#ffffff";
}

const char* kindColour(NodeKind k)
{
    switch (k) {
    case NodeKind::Event: return "#9b2f2f";
    case NodeKind::Hook: return "#a0602a";
    case NodeKind::Action: return "#2f5a8a";
    case NodeKind::Flow: return "#555a60";
    case NodeKind::Pure: return "#2f7050";
    }
    return "#444";
}

std::string num(float v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f", static_cast<double>(v));
    return buf;
}

} // namespace

std::string describeGraph(const Graph& graph)
{
    return Lister(graph).run();
}

std::vector<glm::vec2> layoutGraph(const Graph& g, const std::function<glm::vec2(const Node&)>& size, float gapX,
                                   float gapY)
{
    const std::size_t count = g.nodes.size();
    std::vector<glm::vec2> pos(count);
    // Columns by depth (longest path, back edges ignored).
    std::vector<std::vector<std::size_t>> next(count);
    for (const Link& l : g.links)
        next[l.from.node].push_back(l.to.node);
    std::vector<int> depth(count, 0), colour(count, 0);
    std::vector<std::size_t> order;
    std::function<void(std::size_t)> visit = [&](std::size_t n) {
        colour[n] = 1;
        for (std::size_t m : next[n])
            if (colour[m] == 0)
                visit(m);
        colour[n] = 2;
        order.push_back(n);
    };
    for (std::size_t i = 0; i < count; ++i)
        if (colour[i] == 0)
            visit(i);
    std::reverse(order.begin(), order.end()); // topological where acyclic
    std::vector<std::size_t> rank(count);
    for (std::size_t i = 0; i < order.size(); ++i)
        rank[order[i]] = i;
    for (std::size_t n : order)
        for (std::size_t m : next[n])
            if (rank[m] > rank[n])
                depth[m] = std::max(depth[m], depth[n] + 1);
    // Pure nodes sit just left of the first node that uses them.
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        const std::size_t n = *it;
        if (!g.nodes[n].decl || g.nodes[n].decl->kind != NodeKind::Pure || next[n].empty())
            continue;
        int use = 1 << 30;
        for (std::size_t m : next[n])
            use = std::min(use, depth[m]);
        depth[n] = std::max(0, use - 1);
    }
    std::map<int, float> columnWidth;
    for (std::size_t i = 0; i < count; ++i)
        columnWidth[depth[i]] = std::max(columnWidth[depth[i]], size(g.nodes[i]).x);
    std::map<int, float> columnX;
    float x = 0.0f;
    for (const auto& [column, width] : columnWidth) {
        columnX[column] = x;
        x += width + gapX;
    }
    std::map<int, float> columnY;
    for (std::size_t i = 0; i < count; ++i) {
        float& y = columnY[depth[i]];
        pos[i] = {columnX[depth[i]], y};
        y += size(g.nodes[i]).y + gapY;
    }
    return pos;
}

std::string graphDiagramHtml(const Graph& g, const std::vector<Diagnostic>& diagnostics)
{
    constexpr float kWidth = 230.0f, kHeader = 24.0f, kRow = 18.0f, kGapX = 70.0f, kGapY = 24.0f;
    const std::size_t count = g.nodes.size();
    auto height = [&](const Node& n) {
        return kHeader + kRow * static_cast<float>(std::max(n.decl->inputs.size(), n.decl->outputs.size())) + 8.0f;
    };

    // Positions: the file's, or columns by depth.
    std::vector<glm::vec2> pos(count);
    const bool placed = count > 0 && std::all_of(g.nodes.begin(), g.nodes.end(), [](const Node& n) {
        return n.position.has_value();
    });
    if (placed) {
        for (std::size_t i = 0; i < count; ++i)
            pos[i] = *g.nodes[i].position;
    } else {
        pos = layoutGraph(g, [&](const Node& n) { return glm::vec2(kWidth, height(n)); }, kGapX, kGapY);
    }
    glm::vec2 lo{0.0f}, hi{0.0f};
    for (std::size_t i = 0; i < count; ++i) {
        lo = glm::min(lo, pos[i]);
        hi = glm::max(hi, pos[i] + glm::vec2(kWidth, height(g.nodes[i])));
    }
    const float margin = 40.0f;
    const glm::vec2 offset = glm::vec2(margin) - lo;
    const glm::vec2 size = hi - lo + glm::vec2(2.0f * margin);
    auto inputAt = [&](std::size_t n, std::size_t p) {
        return pos[n] + offset + glm::vec2(0.0f, kHeader + kRow * (static_cast<float>(p) + 0.5f));
    };
    auto outputAt = [&](std::size_t n, std::size_t p) {
        return pos[n] + offset + glm::vec2(kWidth, kHeader + kRow * (static_cast<float>(p) + 0.5f));
    };

    std::string h;
    h += "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"><title>" + escape(g.name) + "</title>\n";
    h += "<style>body{background:#1d1f22;color:#ddd;font:13px sans-serif;margin:16px}"
         "h1{font-size:18px;margin:0 0 4px}p{margin:2px 0 8px;color:#aaa}"
         ".err{color:#ff7b72}.warn{color:#e3b341}svg text{font:12px sans-serif;fill:#ddd}"
         "svg .title{font-weight:bold;fill:#fff}svg .lit{fill:#9ab}</style></head><body>\n";
    h += "<h1>" + escape(g.name) + "</h1>\n";
    if (!g.description.empty())
        h += "<p>" + escape(g.description) + "</p>\n";
    h += "<p>" + std::to_string(count) + " nodes, " + std::to_string(g.links.size()) + " links";
    for (const Variable& v : g.variables)
        h += " &middot; " + std::string(v.scope == VariableScope::Room ? "room " : "tank ") + escape(typeName(v.type)) +
             " <b>" + escape(v.name) + "</b> = " + escape(literalText(v.initial));
    h += "</p>\n";
    for (const Diagnostic& d : diagnostics)
        h += std::string("<div class=\"") + (d.severity == Diagnostic::Severity::Error ? "err" : "warn") + "\">" +
             escape(d.text()) + "</div>\n";
    h += "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" + num(size.x) + "\" height=\"" + num(size.y) + "\">\n";

    for (const Link& l : g.links) {
        const Node& a = g.nodes[l.from.node];
        const glm::vec2 p0 = outputAt(l.from.node, l.from.pin);
        const glm::vec2 p1 = inputAt(l.to.node, l.to.pin);
        const float bend = std::max(40.0f, std::abs(p1.x - p0.x) * 0.5f);
        const ValueType t = a.outputType(l.from.pin);
        h += "<path d=\"M" + num(p0.x) + "," + num(p0.y) + " C" + num(p0.x + bend) + "," + num(p0.y) + " " +
             num(p1.x - bend) + "," + num(p1.y) + " " + num(p1.x) + "," + num(p1.y) + "\" fill=\"none\" stroke=\"" +
             typeColour(t) + "\" stroke-width=\"" + (t.isExec() ? "3" : "2") + "\" opacity=\"0.85\"/>\n";
    }
    for (std::size_t i = 0; i < count; ++i) {
        const Node& n = g.nodes[i];
        const glm::vec2 p = pos[i] + offset;
        const float hgt = height(n);
        h += "<g><title>" + escape(n.id + " (" + n.type + "): " + n.decl->description) + "</title>\n";
        h += "<rect x=\"" + num(p.x) + "\" y=\"" + num(p.y) + "\" width=\"" + num(kWidth) + "\" height=\"" + num(hgt) +
             "\" rx=\"6\" fill=\"#2a2d31\" stroke=\"#4a4f55\"/>\n";
        h += "<rect x=\"" + num(p.x) + "\" y=\"" + num(p.y) + "\" width=\"" + num(kWidth) + "\" height=\"" +
             num(kHeader) + "\" rx=\"6\" fill=\"" + kindColour(n.decl->kind) + "\"/>\n";
        std::string title = n.decl->title;
        if (!n.variable.empty())
            title += ": " + n.variable;
        h += "<text class=\"title\" x=\"" + num(p.x + 8) + "\" y=\"" + num(p.y + 16) + "\">" + escape(title) +
             "</text>\n";
        // The id on the right, if it fits beside the title (about 7 px a character).
        if (static_cast<float>(title.size() + n.id.size()) * 7.0f + 24.0f < kWidth)
            h += "<text x=\"" + num(p.x + kWidth - 6) + "\" y=\"" + num(p.y + 16) +
                 "\" text-anchor=\"end\" fill=\"#ccc\">" + escape(n.id) + "</text>\n";
        const bool roomVariable = n.variableIndex >= 0 &&
                                  g.variables[static_cast<std::size_t>(n.variableIndex)].scope == VariableScope::Room;
        for (std::size_t k = 0; k < n.decl->inputs.size(); ++k) {
            const PinDecl& pin = n.decl->inputs[k];
            if (roomVariable && pin.name == "tank")
                continue; // room variables have no tank
            const glm::vec2 at = inputAt(i, k);
            const ValueType t = (pin.wildcard && !n.wildcard) ? pin.type : n.inputType(k);
            h += "<circle cx=\"" + num(at.x) + "\" cy=\"" + num(at.y) + "\" r=\"5\" fill=\"" + typeColour(t) +
                 "\"/>\n";
            std::string label = pin.name;
            if (n.literals.contains(pin.name) && g.linkInto(i, k) < 0)
                label += " = " + literalText(n.literals[pin.name]);
            h += "<text x=\"" + num(at.x + 10) + "\" y=\"" + num(at.y + 4) + "\">" + escape(label) + "</text>\n";
        }
        for (std::size_t k = 0; k < n.decl->outputs.size(); ++k) {
            const PinDecl& pin = n.decl->outputs[k];
            const glm::vec2 at = outputAt(i, k);
            const ValueType t = (pin.wildcard && !n.wildcard) ? pin.type : n.outputType(k);
            h += "<circle cx=\"" + num(at.x) + "\" cy=\"" + num(at.y) + "\" r=\"5\" fill=\"" + typeColour(t) +
                 "\"/>\n";
            h += "<text x=\"" + num(at.x - 10) + "\" y=\"" + num(at.y + 4) + "\" text-anchor=\"end\">" +
                 escape(pin.name) + "</text>\n";
        }
        h += "</g>\n";
    }
    h += "</svg>\n</body></html>\n";
    return h;
}

std::string describeRegistry()
{
    std::string s;
    std::string category;
    for (const NodeDecl& d : nodeRegistry()) {
        if (d.category != category) {
            category = d.category;
            s += "\n" + category + "\n";
        }
        s += "  " + d.type + " (" + kindName(d.kind) + "): " + d.description + "\n";
        auto pins = [&](const std::vector<PinDecl>& list, const char* dir) {
            for (const PinDecl& p : list) {
                if (p.type.isExec() && (p.name == "exec" || p.name == "then"))
                    continue;
                s += std::string("      ") + dir + " " + p.name + ": " + pinTypeText(p);
                if (!p.defaultValue.is_null())
                    s += " = " + p.defaultValue.dump();
                if (p.optional)
                    s += " (optional)";
                if (!p.options.empty()) {
                    s += " (";
                    for (std::size_t i = 0; i < p.options.size(); ++i)
                        s += (i ? "|" : "") + p.options[i];
                    s += ")";
                }
                if (!p.description.empty())
                    s += "  " + p.description;
                s += "\n";
            }
        };
        pins(d.inputs, "in ");
        pins(d.outputs, "out");
        if (d.hookResult)
            s += "      answers " + typeName(*d.hookResult) + "\n";
        if (!d.wildcardAllowed.empty()) {
            s += "      T is one of";
            for (ValueType t : d.wildcardAllowed)
                s += " " + typeName(t);
            s += "\n";
        }
    }
    return s;
}

} // namespace tg::script
