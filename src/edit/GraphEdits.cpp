#include "edit/GraphEdits.h"

#include "edit/EntityFields.h"
#include "script/Describe.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace tg::edit
{

namespace
{

const DocJson& EmptyArray()
{
    static const DocJson empty = DocJson::array();
    return empty;
}

GraphEdits Fail(std::string why)
{
    GraphEdits out;
    out.error = std::move(why);
    return out;
}

GraphEdits Done(std::vector<DocEdit> edits, const char* nothing = "nothing to change")
{
    GraphEdits out;
    out.edits = std::move(edits);
    if (out.edits.empty())
    {
        out.error = nothing;
    }
    return out;
}

const script::NodeDecl* DeclOf(const DocJson& node)
{
    return node.is_object() && node.contains("type") && node["type"].is_string()
               ? script::FindNode(node["type"].get<std::string>())
               : nullptr;
}

std::string IdOf(const DocJson& node)
{
    return node.is_object() && node.contains("id") && node["id"].is_string() ? node["id"].get<std::string>()
                                                                             : std::string();
}

std::string EndOf(const DocJson& link, const char* key)
{
    return link.is_object() && link.contains(key) && link[key].is_string() ? link[key].get<std::string>()
                                                                           : std::string();
}

bool Touches(const DocJson& link, const std::string& node)
{
    for (const char* key : {"from", "to"})
    {
        const auto pin = ParseGraphPin(EndOf(link, key));
        if (pin && pin->node == node)
        {
            return true;
        }
    }
    return false;
}

Json Plain(const DocJson& j)
{
    return Json::parse(j.dump());
}

std::set<std::string> ErrorsOf(const script::CheckResult& r)
{
    std::set<std::string> out;
    for (const script::Diagnostic& d : r.diagnostics)
    {
        if (d.severity == script::Diagnostic::Severity::FAILURE)
        {
            out.insert(d.Text());
        }
    }
    return out;
}

// Removing array elements by index, highest first, so the others keep theirs.
void RemoveIndices(std::vector<DocEdit>& edits, const char* array, std::vector<std::size_t> indices)
{
    std::sort(indices.rbegin(), indices.rend());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    for (const std::size_t i : indices)
    {
        edits.push_back(DocEdit::Remove(DocPointer(std::string("/") + array + "/" + std::to_string(i))));
    }
}

void AppendTo(std::vector<DocEdit>& edits, const MapDocument& doc, const char* array, DocJson value)
{
    if (!doc.GetJson().contains(array) || !doc.GetJson()[array].is_array())
    {
        edits.push_back(DocEdit::Set(DocPointer(std::string("/") + array), DocJson::array({std::move(value)})));
        return;
    }
    edits.push_back(DocEdit::Insert(DocPointer(std::string("/") + array + "/-"), std::move(value)));
}

} // namespace

std::optional<GraphPin> ParseGraphPin(std::string_view text)
{
    const auto dot = text.find('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 >= text.size())
    {
        return std::nullopt;
    }
    return GraphPin{std::string(text.substr(0, dot)), std::string(text.substr(dot + 1))};
}

DocJson BlankGraph(const std::string& name)
{
    DocJson j = DocJson::object();
    j["format"] = script::SCRIPT_FORMAT;
    j["name"] = name;
    j["variables"] = DocJson::array();
    j["nodes"] = DocJson::array();
    j["links"] = DocJson::array();
    return j;
}

const DocJson& GraphNodes(const MapDocument& doc)
{
    const DocJson& j = doc.GetJson();
    return j.contains("nodes") && j["nodes"].is_array() ? j["nodes"] : EmptyArray();
}

const DocJson& GraphLinks(const MapDocument& doc)
{
    const DocJson& j = doc.GetJson();
    return j.contains("links") && j["links"].is_array() ? j["links"] : EmptyArray();
}

std::optional<std::size_t> FindGraphNode(const MapDocument& doc, std::string_view id)
{
    const DocJson& nodes = GraphNodes(doc);
    for (std::size_t i = 0; i < nodes.size(); ++i)
    {
        if (IdOf(nodes[i]) == id)
        {
            return i;
        }
    }
    return std::nullopt;
}

DocPointer GraphNodePath(std::size_t index)
{
    return DocPointer("/nodes/" + std::to_string(index));
}

script::CheckResult CheckGraphDocument(const MapDocument& doc, const script::CheckOptions& options)
{
    return script::CheckGraph(Plain(doc.GetJson()), options);
}

bool IsValidNodeId(std::string_view id)
{
    if (id.empty() || id.size() > script::Limits{}.idLength)
    {
        return false;
    }
    return std::all_of(id.begin(), id.end(),
                       [](char c)
                       {
                           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                                  c == '_' || c == '-';
                       });
}

std::string NewNodeId(const MapDocument& doc, std::string_view type)
{
    // From the node's title ("Message player" -> message_player), else the type's last part.
    std::string base;
    if (const script::NodeDecl* decl = script::FindNode(type))
    {
        for (const char c : decl->title)
        {
            if (std::isalnum(static_cast<unsigned char>(c)))
            {
                base += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            else if (!base.empty() && base.back() != '_')
            {
                base += '_';
            }
        }
        while (!base.empty() && base.back() == '_')
        {
            base.pop_back();
        }
    }
    if (base.empty())
    {
        base = std::string(type.substr(type.rfind('.') == std::string_view::npos ? 0 : type.rfind('.') + 1));
    }
    if (!IsValidNodeId(base))
    {
        base = "node";
    }
    std::unordered_set<std::string> used;
    for (const DocJson& n : GraphNodes(doc))
    {
        used.insert(IdOf(n));
    }
    if (!used.count(base))
    {
        return base;
    }
    for (int i = 2;; ++i)
    {
        std::string id = base + "_" + std::to_string(i);
        if (!used.count(id))
        {
            return id;
        }
    }
}

std::set<std::string> GraphChainOf(const MapDocument& doc, const std::string& root)
{
    std::unordered_map<std::string, const script::NodeDecl*> decls;
    for (const DocJson& n : GraphNodes(doc))
    {
        decls[IdOf(n)] = DeclOf(n);
    }
    std::set<std::string> chain;
    const auto rootDecl = decls.find(root);
    if (rootDecl == decls.end() || !rootDecl->second ||
        (rootDecl->second->kind != script::NodeKind::EVENT && rootDecl->second->kind != script::NodeKind::HOOK))
    {
        return chain;
    }
    const auto isPure = [&](const std::string& id)
    {
        const auto it = decls.find(id);
        return it != decls.end() && it->second && it->second->kind == script::NodeKind::PURE_VALUE;
    };
    struct End
    {
        GraphPin from, to;
        bool exec = false;
    };
    std::vector<End> ends;
    for (const DocJson& l : GraphLinks(doc))
    {
        const auto from = ParseGraphPin(EndOf(l, "from")), to = ParseGraphPin(EndOf(l, "to"));
        if (!from || !to || !decls.count(from->node) || !decls.count(to->node))
        {
            continue;
        }
        const script::NodeDecl* d = decls[from->node];
        const int pin = d ? d->OutputIndex(from->pin) : -1;
        ends.push_back({*from, *to, pin >= 0 && d->outputs[static_cast<std::size_t>(pin)].type.IsExec()});
    }
    // What the exec links reach.
    std::vector<std::string> todo{root};
    chain.insert(root);
    while (!todo.empty())
    {
        const std::string at = todo.back();
        todo.pop_back();
        for (const End& e : ends)
        {
            if (e.exec && e.from.node == at && chain.insert(e.to.node).second)
            {
                todo.push_back(e.to.node);
            }
        }
    }
    // The pure nodes they feed (a value worked out and not used yet, say).
    todo.assign(chain.begin(), chain.end());
    while (!todo.empty())
    {
        const std::string at = todo.back();
        todo.pop_back();
        for (const End& e : ends)
        {
            if (!e.exec && e.from.node == at && isPure(e.to.node) && chain.insert(e.to.node).second)
            {
                todo.push_back(e.to.node);
            }
        }
    }
    // What feeds them, through pure nodes: a pure node another chain shares is
    // shown, but not what it goes on to feed there.
    todo.assign(chain.begin(), chain.end());
    while (!todo.empty())
    {
        const std::string at = todo.back();
        todo.pop_back();
        for (const End& e : ends)
        {
            if (!e.exec && e.to.node == at && chain.insert(e.from.node).second && isPure(e.from.node))
            {
                todo.push_back(e.from.node);
            }
        }
    }
    return chain;
}

std::set<std::string> GraphHiddenBesides(const MapDocument& doc, const std::string& root)
{
    const std::set<std::string> shown = GraphChainOf(doc, root);
    std::set<std::string> hidden;
    if (shown.empty())
    {
        return hidden;
    }
    for (const DocJson& n : GraphNodes(doc))
    {
        const script::NodeDecl* d = DeclOf(n);
        const std::string id = IdOf(n);
        if (id == root || !d || (d->kind != script::NodeKind::EVENT && d->kind != script::NodeKind::HOOK))
        {
            continue;
        }
        for (const std::string& other : GraphChainOf(doc, id))
        {
            if (!shown.count(other))
            {
                hidden.insert(other);
            }
        }
    }
    return hidden;
}

DocJson PositionJson(glm::vec2 p)
{
    return DocJson::array({NumberJson(std::round(p.x)), NumberJson(std::round(p.y))});
}

std::optional<glm::vec2> PositionOf(const DocJson& j)
{
    if (!j.is_array() || j.size() != 2 || !j[0].is_number() || !j[1].is_number())
    {
        return std::nullopt;
    }
    return glm::vec2(j[0].get<float>(), j[1].get<float>());
}

GraphEdits AddGraphNode(const MapDocument& doc, std::string_view type, glm::vec2 position, std::string* id,
                        const std::string& variable)
{
    const script::NodeDecl* decl = script::FindNode(type);
    if (!decl)
    {
        return Fail("no node type '" + std::string(type) + "'");
    }
    if (GraphNodes(doc).size() >= script::Limits{}.nodes)
    {
        return Fail("the script has as many nodes as it may");
    }
    DocJson node = DocJson::object();
    const std::string newId = NewNodeId(doc, type);
    node["id"] = newId;
    node["type"] = decl->type;
    if (decl->special == script::NodeSpecial::VARIABLE_GET || decl->special == script::NodeSpecial::VARIABLE_SET)
    {
        node["settings"] = DocJson{{"variable", variable}};
    }
    node["position"] = PositionJson(position);
    std::vector<DocEdit> edits;
    AppendTo(edits, doc, "nodes", std::move(node));
    if (id)
    {
        *id = newId;
    }
    return Done(std::move(edits));
}

GraphEdits RemoveGraphNodes(const MapDocument& doc, const std::vector<std::string>& ids)
{
    std::vector<std::size_t> nodes, links;
    for (const std::string& id : ids)
    {
        if (const auto i = FindGraphNode(doc, id))
        {
            nodes.push_back(*i);
        }
    }
    const DocJson& all = GraphLinks(doc);
    for (std::size_t i = 0; i < all.size(); ++i)
    {
        for (const std::string& id : ids)
        {
            if (Touches(all[i], id))
            {
                links.push_back(i);
                break;
            }
        }
    }
    std::vector<DocEdit> edits;
    RemoveIndices(edits, "links", links);
    RemoveIndices(edits, "nodes", nodes);
    return Done(std::move(edits), "no such nodes");
}

GraphEdits DuplicateGraphNodes(const MapDocument& doc, const std::vector<std::string>& ids, glm::vec2 by,
                               std::vector<std::string>* copies)
{
    // New ids, taken one after another so the copies don't share one.
    MapDocument scratch = doc;
    std::unordered_map<std::string, std::string> renamed;
    std::vector<DocEdit> edits;
    for (const std::string& id : ids)
    {
        const auto i = FindGraphNode(scratch, id);
        if (!i || renamed.count(id))
        {
            continue;
        }
        DocJson node = GraphNodes(scratch)[*i];
        const std::string copy = NewNodeId(scratch, node.value("type", std::string("node")));
        renamed[id] = copy;
        node["id"] = copy;
        node["position"] = PositionJson(PositionOf(node.value("position", DocJson())).value_or(glm::vec2(0.0f)) + by);
        std::vector<DocEdit> add;
        AppendTo(add, scratch, "nodes", node);
        scratch.Apply("", add);
        edits.insert(edits.end(), add.begin(), add.end());
        if (copies)
        {
            copies->push_back(copy);
        }
    }
    for (const DocJson& link : GraphLinks(doc))
    {
        const auto from = ParseGraphPin(EndOf(link, "from"));
        const auto to = ParseGraphPin(EndOf(link, "to"));
        if (!from || !to || !renamed.count(from->node) || !renamed.count(to->node))
        {
            continue;
        }
        DocJson copy = link;
        copy["from"] = renamed[from->node] + "." + from->pin;
        copy["to"] = renamed[to->node] + "." + to->pin;
        std::vector<DocEdit> add;
        AppendTo(add, scratch, "links", copy);
        scratch.Apply("", add);
        edits.insert(edits.end(), add.begin(), add.end());
    }
    return Done(std::move(edits), "no such nodes");
}

GraphEdits MoveGraphNodes(const MapDocument& doc, const std::vector<std::pair<std::string, glm::vec2>>& positions)
{
    std::vector<DocEdit> edits;
    for (const auto& [id, p] : positions)
    {
        if (const auto i = FindGraphNode(doc, id))
        {
            edits.push_back(DocEdit::Set(DocPointer("/nodes/" + std::to_string(*i) + "/position"), PositionJson(p)));
        }
    }
    return Done(std::move(edits), "no such nodes");
}

GraphEdits RenameGraphNode(const MapDocument& doc, const std::string& id, const std::string& newId)
{
    const auto i = FindGraphNode(doc, id);
    if (!i)
    {
        return Fail("no node '" + id + "'");
    }
    if (newId == id)
    {
        return Fail("nothing to change");
    }
    if (!IsValidNodeId(newId))
    {
        return Fail("a node id is letters, digits, _ and -");
    }
    if (FindGraphNode(doc, newId))
    {
        return Fail("there is already a node '" + newId + "'");
    }
    std::vector<DocEdit> edits{DocEdit::Set(DocPointer("/nodes/" + std::to_string(*i) + "/id"), newId)};
    const DocJson& links = GraphLinks(doc);
    for (std::size_t l = 0; l < links.size(); ++l)
    {
        for (const char* key : {"from", "to"})
        {
            if (const auto pin = ParseGraphPin(EndOf(links[l], key)); pin && pin->node == id)
            {
                edits.push_back(
                    DocEdit::Set(DocPointer("/links/" + std::to_string(l) + "/" + key), newId + "." + pin->pin));
            }
        }
    }
    return Done(std::move(edits));
}

GraphEdits SetGraphLiteral(const MapDocument& doc, const std::string& node, const std::string& pin,
                           const DocJson& value)
{
    const auto i = FindGraphNode(doc, node);
    if (!i)
    {
        return Fail("no node '" + node + "'");
    }
    const DocJson& n = GraphNodes(doc)[*i];
    const script::NodeDecl* decl = DeclOf(n);
    if (!decl)
    {
        return Fail("node '" + node + "' has an unknown type");
    }
    const int p = decl->InputIndex(pin);
    if (p < 0)
    {
        return Fail(decl->type + " has no input '" + pin + "'");
    }
    const script::PinDecl& pd = decl->inputs[static_cast<std::size_t>(p)];
    const std::string base = "/nodes/" + std::to_string(*i) + "/inputs";
    const bool has = n.contains("inputs") && n["inputs"].is_object() && n["inputs"].contains(pin);
    if (value.is_null())
    {
        return has ? Done({DocEdit::Remove(DocPointer(base + "/" + pin))}) : Fail("nothing to change");
    }
    if (pd.type.IsExec())
    {
        return Fail("exec pins take links, not values");
    }
    if (!pd.wildcard)
    {
        if (!script::HasLiteral(pd.type))
        {
            return Fail("a " + script::TypeName(pd.type) + " pin takes a link, not a value");
        }
        if (const auto why = script::CheckLiteral(pd.type, Plain(value)))
        {
            return Fail(*why);
        }
    }
    if (!n.contains("inputs") || !n["inputs"].is_object())
    {
        return Done({DocEdit::Set(DocPointer(base), DocJson{{pin, value}})});
    }
    return Done({DocEdit::Set(DocPointer(base + "/" + pin), value)});
}

GraphEdits SetGraphNodeVariable(const MapDocument& doc, const std::string& node, const std::string& variable)
{
    const auto i = FindGraphNode(doc, node);
    if (!i)
    {
        return Fail("no node '" + node + "'");
    }
    const std::string path = "/nodes/" + std::to_string(*i) + "/settings";
    const DocJson& n = GraphNodes(doc)[*i];
    if (!n.contains("settings") || !n["settings"].is_object())
    {
        return Done({DocEdit::Set(DocPointer(path), DocJson{{"variable", variable}})});
    }
    return Done({DocEdit::Set(DocPointer(path + "/variable"), variable)});
}

GraphEdits LinkGraphPins(const MapDocument& doc, const GraphPin& a, const GraphPin& b,
                         const script::CheckOptions& options)
{
    const auto na = FindGraphNode(doc, a.node);
    const auto nb = FindGraphNode(doc, b.node);
    if (!na || !nb)
    {
        return Fail("no such node");
    }
    const script::NodeDecl* da = DeclOf(GraphNodes(doc)[*na]);
    const script::NodeDecl* db = DeclOf(GraphNodes(doc)[*nb]);
    if (!da || !db)
    {
        return Fail("a node of an unknown type can't be linked");
    }
    if (a.node == b.node)
    {
        return Fail("a node can't link to itself");
    }
    // Which end is the output.
    GraphPin from, to;
    const script::NodeDecl* fromDecl = nullptr;
    const script::NodeDecl* toDecl = nullptr;
    if (da->OutputIndex(a.pin) >= 0 && db->InputIndex(b.pin) >= 0)
    {
        from = a, to = b, fromDecl = da, toDecl = db;
    }
    else if (db->OutputIndex(b.pin) >= 0 && da->InputIndex(a.pin) >= 0)
    {
        from = b, to = a, fromDecl = db, toDecl = da;
    }
    else
    {
        const bool bothOut = da->OutputIndex(a.pin) >= 0 && db->OutputIndex(b.pin) >= 0;
        const bool bothIn = da->InputIndex(a.pin) >= 0 && db->InputIndex(b.pin) >= 0;
        return Fail(bothOut  ? "both are outputs: links go from an output to an input"
                    : bothIn ? "both are inputs: links go from an output to an input"
                             : "no such pin");
    }
    const script::PinDecl& op = fromDecl->outputs[static_cast<std::size_t>(fromDecl->OutputIndex(from.pin))];
    const script::PinDecl& ip = toDecl->inputs[static_cast<std::size_t>(toDecl->InputIndex(to.pin))];
    if (op.type.IsExec() != ip.type.IsExec())
    {
        return Fail(op.type.IsExec() ? "an exec output links to an exec input" : "a data output links to a data input");
    }

    // What it replaces: the link into a data input, the link out of an exec output.
    std::vector<std::size_t> replaced;
    const DocJson& links = GraphLinks(doc);
    for (std::size_t i = 0; i < links.size(); ++i)
    {
        const std::string lf = EndOf(links[i], "from"), lt = EndOf(links[i], "to");
        if (lf == from.Text() && lt == to.Text())
        {
            return Fail("they are linked already");
        }
        if ((!ip.type.IsExec() && lt == to.Text()) || (op.type.IsExec() && lf == from.Text()))
        {
            replaced.push_back(i);
        }
    }
    if (links.size() - replaced.size() >= script::Limits{}.links)
    {
        return Fail("the script has as many links as it may");
    }

    std::vector<DocEdit> edits;
    RemoveIndices(edits, "links", replaced);
    AppendTo(edits, doc, "links", DocJson{{"from", from.Text()}, {"to", to.Text()}});

    // The checker's verdict: no error the graph didn't already have.
    MapDocument trial = doc;
    if (!trial.Apply("", edits))
    {
        return Fail("the link doesn't fit the script");
    }
    const auto before = ErrorsOf(CheckGraphDocument(doc, options));
    const script::CheckResult after = CheckGraphDocument(trial, options);
    for (const script::Diagnostic& d : after.diagnostics)
    {
        if (d.severity != script::Diagnostic::Severity::FAILURE || before.count(d.Text()))
        {
            continue;
        }
        // An input left to fill is unfinished, not wrong: linking a tank into one side of an
        // Equal makes its other side "need a link (tank)" until that is linked too.
        if (!d.pin.empty() && (d.message.starts_with("needs a value") || d.message.starts_with("needs a link")))
        {
            continue;
        }
        // A new error elsewhere still comes from this link; name it as the checker does.
        return Fail(d.node.empty() ? d.message : d.node + (d.pin.empty() ? "" : "." + d.pin) + ": " + d.message);
    }
    return Done(std::move(edits));
}

GraphEdits UnlinkGraph(const MapDocument& doc, const std::vector<std::size_t>& linkIndices)
{
    std::vector<std::size_t> valid;
    for (const std::size_t i : linkIndices)
    {
        if (i < GraphLinks(doc).size())
        {
            valid.push_back(i);
        }
    }
    std::vector<DocEdit> edits;
    RemoveIndices(edits, "links", valid);
    return Done(std::move(edits), "no such links");
}

GraphEdits UnlinkGraphPin(const MapDocument& doc, const GraphPin& pin)
{
    std::vector<std::size_t> found;
    const DocJson& links = GraphLinks(doc);
    for (std::size_t i = 0; i < links.size(); ++i)
    {
        if (EndOf(links[i], "from") == pin.Text() || EndOf(links[i], "to") == pin.Text())
        {
            found.push_back(i);
        }
    }
    std::vector<DocEdit> edits;
    RemoveIndices(edits, "links", found);
    return Done(std::move(edits), "the pin has no links");
}

std::vector<DocEdit> LayoutUnplacedNodes(const MapDocument& doc,
                                         const std::function<glm::vec2(const script::Node&)>& size)
{
    const script::CheckResult checked = CheckGraphDocument(doc);
    const script::Graph& g = checked.graph;
    std::vector<std::size_t> unplaced;
    glm::vec2 lo{0.0f}, hi{0.0f};
    bool any = false;
    for (std::size_t i = 0; i < g.nodes.size(); ++i)
    {
        if (!g.nodes[i].position)
        {
            unplaced.push_back(i);
            continue;
        }
        const glm::vec2 p = *g.nodes[i].position;
        lo = any ? glm::min(lo, p) : p;
        hi = any ? glm::max(hi, p + size(g.nodes[i])) : p + size(g.nodes[i]);
        any = true;
    }
    if (unplaced.empty())
    {
        return {};
    }
    std::vector<glm::vec2> pos(g.nodes.size());
    if (!any)
    {
        pos = script::LayoutGraph(g, size, 80.0f, 30.0f);
    }
    else
    { // a row under what is placed
        float x = lo.x;
        for (const std::size_t i : unplaced)
        {
            pos[i] = {x, hi.y + 60.0f};
            x += size(g.nodes[i]).x + 40.0f;
        }
    }
    std::vector<DocEdit> edits;
    for (const std::size_t i : unplaced)
    {
        if (const auto at = FindGraphNode(doc, g.nodes[i].id))
        {
            edits.push_back(
                DocEdit::Set(DocPointer("/nodes/" + std::to_string(*at) + "/position"), PositionJson(pos[i])));
        }
    }
    return edits;
}

} // namespace tg::edit
