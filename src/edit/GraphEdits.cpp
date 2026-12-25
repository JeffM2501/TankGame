#include "edit/GraphEdits.h"

#include "edit/EntityFields.h"
#include "script/Describe.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace tg::edit {

namespace {

const DocJson& emptyArray()
{
    static const DocJson empty = DocJson::array();
    return empty;
}

GraphEdits fail(std::string why)
{
    GraphEdits out;
    out.error = std::move(why);
    return out;
}

GraphEdits done(std::vector<DocEdit> edits, const char* nothing = "nothing to change")
{
    GraphEdits out;
    out.edits = std::move(edits);
    if (out.edits.empty())
        out.error = nothing;
    return out;
}

const script::NodeDecl* declOf(const DocJson& node)
{
    return node.is_object() && node.contains("type") && node["type"].is_string()
               ? script::findNode(node["type"].get<std::string>())
               : nullptr;
}

std::string idOf(const DocJson& node)
{
    return node.is_object() && node.contains("id") && node["id"].is_string() ? node["id"].get<std::string>()
                                                                               : std::string();
}

std::string endOf(const DocJson& link, const char* key)
{
    return link.is_object() && link.contains(key) && link[key].is_string() ? link[key].get<std::string>()
                                                                             : std::string();
}

bool touches(const DocJson& link, const std::string& node)
{
    for (const char* key : {"from", "to"}) {
        const auto pin = parseGraphPin(endOf(link, key));
        if (pin && pin->node == node)
            return true;
    }
    return false;
}

Json plain(const DocJson& j)
{
    return Json::parse(j.dump());
}

std::set<std::string> errorsOf(const script::CheckResult& r)
{
    std::set<std::string> out;
    for (const script::Diagnostic& d : r.diagnostics)
        if (d.severity == script::Diagnostic::Severity::Error)
            out.insert(d.text());
    return out;
}

// Removing array elements by index, highest first, so the others keep theirs.
void removeIndices(std::vector<DocEdit>& edits, const char* array, std::vector<std::size_t> indices)
{
    std::sort(indices.rbegin(), indices.rend());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    for (const std::size_t i : indices)
        edits.push_back(DocEdit::remove(DocPointer(std::string("/") + array + "/" + std::to_string(i))));
}

void appendTo(std::vector<DocEdit>& edits, const MapDocument& doc, const char* array, DocJson value)
{
    if (!doc.json().contains(array) || !doc.json()[array].is_array()) {
        edits.push_back(DocEdit::set(DocPointer(std::string("/") + array), DocJson::array({std::move(value)})));
        return;
    }
    edits.push_back(DocEdit::insert(DocPointer(std::string("/") + array + "/-"), std::move(value)));
}

} // namespace

std::optional<GraphPin> parseGraphPin(std::string_view text)
{
    const auto dot = text.find('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 >= text.size())
        return std::nullopt;
    return GraphPin{std::string(text.substr(0, dot)), std::string(text.substr(dot + 1))};
}

DocJson blankGraph(const std::string& name)
{
    DocJson j = DocJson::object();
    j["format"] = script::kScriptFormat;
    j["name"] = name;
    j["variables"] = DocJson::array();
    j["nodes"] = DocJson::array();
    j["links"] = DocJson::array();
    return j;
}

const DocJson& graphNodes(const MapDocument& doc)
{
    const DocJson& j = doc.json();
    return j.contains("nodes") && j["nodes"].is_array() ? j["nodes"] : emptyArray();
}

const DocJson& graphLinks(const MapDocument& doc)
{
    const DocJson& j = doc.json();
    return j.contains("links") && j["links"].is_array() ? j["links"] : emptyArray();
}

std::optional<std::size_t> findGraphNode(const MapDocument& doc, std::string_view id)
{
    const DocJson& nodes = graphNodes(doc);
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (idOf(nodes[i]) == id)
            return i;
    return std::nullopt;
}

DocPointer graphNodePath(std::size_t index)
{
    return DocPointer("/nodes/" + std::to_string(index));
}

script::CheckResult checkGraphDocument(const MapDocument& doc, const script::CheckOptions& options)
{
    return script::checkGraph(plain(doc.json()), options);
}

bool isValidNodeId(std::string_view id)
{
    if (id.empty() || id.size() > script::Limits{}.idLength)
        return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

std::string newNodeId(const MapDocument& doc, std::string_view type)
{
    // From the node's title ("Message player" -> message_player), else the type's last part.
    std::string base;
    if (const script::NodeDecl* decl = script::findNode(type)) {
        for (const char c : decl->title) {
            if (std::isalnum(static_cast<unsigned char>(c)))
                base += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            else if (!base.empty() && base.back() != '_')
                base += '_';
        }
        while (!base.empty() && base.back() == '_')
            base.pop_back();
    }
    if (base.empty())
        base = std::string(type.substr(type.rfind('.') == std::string_view::npos ? 0 : type.rfind('.') + 1));
    if (!isValidNodeId(base))
        base = "node";
    std::unordered_set<std::string> used;
    for (const DocJson& n : graphNodes(doc))
        used.insert(idOf(n));
    if (!used.count(base))
        return base;
    for (int i = 2;; ++i) {
        std::string id = base + "_" + std::to_string(i);
        if (!used.count(id))
            return id;
    }
}

std::set<std::string> graphChainOf(const MapDocument& doc, const std::string& root)
{
    std::unordered_map<std::string, const script::NodeDecl*> decls;
    for (const DocJson& n : graphNodes(doc))
        decls[idOf(n)] = declOf(n);
    std::set<std::string> chain;
    const auto rootDecl = decls.find(root);
    if (rootDecl == decls.end() || !rootDecl->second ||
        (rootDecl->second->kind != script::NodeKind::Event && rootDecl->second->kind != script::NodeKind::Hook))
        return chain;
    const auto isPure = [&](const std::string& id) {
        const auto it = decls.find(id);
        return it != decls.end() && it->second && it->second->kind == script::NodeKind::Pure;
    };
    struct End {
        GraphPin from, to;
        bool exec = false;
    };
    std::vector<End> ends;
    for (const DocJson& l : graphLinks(doc)) {
        const auto from = parseGraphPin(endOf(l, "from")), to = parseGraphPin(endOf(l, "to"));
        if (!from || !to || !decls.count(from->node) || !decls.count(to->node))
            continue;
        const script::NodeDecl* d = decls[from->node];
        const int pin = d ? d->outputIndex(from->pin) : -1;
        ends.push_back({*from, *to, pin >= 0 && d->outputs[static_cast<std::size_t>(pin)].type.isExec()});
    }
    // What the exec links reach.
    std::vector<std::string> todo{root};
    chain.insert(root);
    while (!todo.empty()) {
        const std::string at = todo.back();
        todo.pop_back();
        for (const End& e : ends)
            if (e.exec && e.from.node == at && chain.insert(e.to.node).second)
                todo.push_back(e.to.node);
    }
    // The pure nodes they feed (a value worked out and not used yet, say).
    todo.assign(chain.begin(), chain.end());
    while (!todo.empty()) {
        const std::string at = todo.back();
        todo.pop_back();
        for (const End& e : ends)
            if (!e.exec && e.from.node == at && isPure(e.to.node) && chain.insert(e.to.node).second)
                todo.push_back(e.to.node);
    }
    // What feeds them, through pure nodes: a pure node another chain shares is
    // shown, but not what it goes on to feed there.
    todo.assign(chain.begin(), chain.end());
    while (!todo.empty()) {
        const std::string at = todo.back();
        todo.pop_back();
        for (const End& e : ends)
            if (!e.exec && e.to.node == at && chain.insert(e.from.node).second && isPure(e.from.node))
                todo.push_back(e.from.node);
    }
    return chain;
}

std::set<std::string> graphHiddenBesides(const MapDocument& doc, const std::string& root)
{
    const std::set<std::string> shown = graphChainOf(doc, root);
    std::set<std::string> hidden;
    if (shown.empty())
        return hidden;
    for (const DocJson& n : graphNodes(doc)) {
        const script::NodeDecl* d = declOf(n);
        const std::string id = idOf(n);
        if (id == root || !d || (d->kind != script::NodeKind::Event && d->kind != script::NodeKind::Hook))
            continue;
        for (const std::string& other : graphChainOf(doc, id))
            if (!shown.count(other))
                hidden.insert(other);
    }
    return hidden;
}

DocJson positionJson(glm::vec2 p)
{
    return DocJson::array({numberJson(std::round(p.x)), numberJson(std::round(p.y))});
}

std::optional<glm::vec2> positionOf(const DocJson& j)
{
    if (!j.is_array() || j.size() != 2 || !j[0].is_number() || !j[1].is_number())
        return std::nullopt;
    return glm::vec2(j[0].get<float>(), j[1].get<float>());
}

GraphEdits addGraphNode(const MapDocument& doc, std::string_view type, glm::vec2 position, std::string* id,
                        const std::string& variable)
{
    const script::NodeDecl* decl = script::findNode(type);
    if (!decl)
        return fail("no node type '" + std::string(type) + "'");
    if (graphNodes(doc).size() >= script::Limits{}.nodes)
        return fail("the script has as many nodes as it may");
    DocJson node = DocJson::object();
    const std::string newId = newNodeId(doc, type);
    node["id"] = newId;
    node["type"] = decl->type;
    if (decl->special == script::NodeSpecial::VariableGet || decl->special == script::NodeSpecial::VariableSet)
        node["settings"] = DocJson{{"variable", variable}};
    node["position"] = positionJson(position);
    std::vector<DocEdit> edits;
    appendTo(edits, doc, "nodes", std::move(node));
    if (id)
        *id = newId;
    return done(std::move(edits));
}

GraphEdits removeGraphNodes(const MapDocument& doc, const std::vector<std::string>& ids)
{
    std::vector<std::size_t> nodes, links;
    for (const std::string& id : ids)
        if (const auto i = findGraphNode(doc, id))
            nodes.push_back(*i);
    const DocJson& all = graphLinks(doc);
    for (std::size_t i = 0; i < all.size(); ++i)
        for (const std::string& id : ids)
            if (touches(all[i], id)) {
                links.push_back(i);
                break;
            }
    std::vector<DocEdit> edits;
    removeIndices(edits, "links", links);
    removeIndices(edits, "nodes", nodes);
    return done(std::move(edits), "no such nodes");
}

GraphEdits duplicateGraphNodes(const MapDocument& doc, const std::vector<std::string>& ids, glm::vec2 by,
                               std::vector<std::string>* copies)
{
    // New ids, taken one after another so the copies don't share one.
    MapDocument scratch = doc;
    std::unordered_map<std::string, std::string> renamed;
    std::vector<DocEdit> edits;
    for (const std::string& id : ids) {
        const auto i = findGraphNode(scratch, id);
        if (!i || renamed.count(id))
            continue;
        DocJson node = graphNodes(scratch)[*i];
        const std::string copy = newNodeId(scratch, node.value("type", std::string("node")));
        renamed[id] = copy;
        node["id"] = copy;
        node["position"] = positionJson(positionOf(node.value("position", DocJson())).value_or(glm::vec2(0.0f)) + by);
        std::vector<DocEdit> add;
        appendTo(add, scratch, "nodes", node);
        scratch.apply("", add);
        edits.insert(edits.end(), add.begin(), add.end());
        if (copies)
            copies->push_back(copy);
    }
    for (const DocJson& link : graphLinks(doc)) {
        const auto from = parseGraphPin(endOf(link, "from"));
        const auto to = parseGraphPin(endOf(link, "to"));
        if (!from || !to || !renamed.count(from->node) || !renamed.count(to->node))
            continue;
        DocJson copy = link;
        copy["from"] = renamed[from->node] + "." + from->pin;
        copy["to"] = renamed[to->node] + "." + to->pin;
        std::vector<DocEdit> add;
        appendTo(add, scratch, "links", copy);
        scratch.apply("", add);
        edits.insert(edits.end(), add.begin(), add.end());
    }
    return done(std::move(edits), "no such nodes");
}

GraphEdits moveGraphNodes(const MapDocument& doc, const std::vector<std::pair<std::string, glm::vec2>>& positions)
{
    std::vector<DocEdit> edits;
    for (const auto& [id, p] : positions)
        if (const auto i = findGraphNode(doc, id))
            edits.push_back(DocEdit::set(DocPointer("/nodes/" + std::to_string(*i) + "/position"), positionJson(p)));
    return done(std::move(edits), "no such nodes");
}

GraphEdits renameGraphNode(const MapDocument& doc, const std::string& id, const std::string& newId)
{
    const auto i = findGraphNode(doc, id);
    if (!i)
        return fail("no node '" + id + "'");
    if (newId == id)
        return fail("nothing to change");
    if (!isValidNodeId(newId))
        return fail("a node id is letters, digits, _ and -");
    if (findGraphNode(doc, newId))
        return fail("there is already a node '" + newId + "'");
    std::vector<DocEdit> edits{DocEdit::set(DocPointer("/nodes/" + std::to_string(*i) + "/id"), newId)};
    const DocJson& links = graphLinks(doc);
    for (std::size_t l = 0; l < links.size(); ++l)
        for (const char* key : {"from", "to"})
            if (const auto pin = parseGraphPin(endOf(links[l], key)); pin && pin->node == id)
                edits.push_back(DocEdit::set(DocPointer("/links/" + std::to_string(l) + "/" + key), newId + "." + pin->pin));
    return done(std::move(edits));
}

GraphEdits setGraphLiteral(const MapDocument& doc, const std::string& node, const std::string& pin, const DocJson& value)
{
    const auto i = findGraphNode(doc, node);
    if (!i)
        return fail("no node '" + node + "'");
    const DocJson& n = graphNodes(doc)[*i];
    const script::NodeDecl* decl = declOf(n);
    if (!decl)
        return fail("node '" + node + "' has an unknown type");
    const int p = decl->inputIndex(pin);
    if (p < 0)
        return fail(decl->type + " has no input '" + pin + "'");
    const script::PinDecl& pd = decl->inputs[static_cast<std::size_t>(p)];
    const std::string base = "/nodes/" + std::to_string(*i) + "/inputs";
    const bool has = n.contains("inputs") && n["inputs"].is_object() && n["inputs"].contains(pin);
    if (value.is_null())
        return has ? done({DocEdit::remove(DocPointer(base + "/" + pin))}) : fail("nothing to change");
    if (pd.type.isExec())
        return fail("exec pins take links, not values");
    if (!pd.wildcard) {
        if (!script::hasLiteral(pd.type))
            return fail("a " + script::typeName(pd.type) + " pin takes a link, not a value");
        if (const auto why = script::checkLiteral(pd.type, plain(value)))
            return fail(*why);
    }
    if (!n.contains("inputs") || !n["inputs"].is_object())
        return done({DocEdit::set(DocPointer(base), DocJson{{pin, value}})});
    return done({DocEdit::set(DocPointer(base + "/" + pin), value)});
}

GraphEdits setGraphNodeVariable(const MapDocument& doc, const std::string& node, const std::string& variable)
{
    const auto i = findGraphNode(doc, node);
    if (!i)
        return fail("no node '" + node + "'");
    const std::string path = "/nodes/" + std::to_string(*i) + "/settings";
    const DocJson& n = graphNodes(doc)[*i];
    if (!n.contains("settings") || !n["settings"].is_object())
        return done({DocEdit::set(DocPointer(path), DocJson{{"variable", variable}})});
    return done({DocEdit::set(DocPointer(path + "/variable"), variable)});
}

GraphEdits linkGraphPins(const MapDocument& doc, const GraphPin& a, const GraphPin& b,
                         const script::CheckOptions& options)
{
    const auto na = findGraphNode(doc, a.node);
    const auto nb = findGraphNode(doc, b.node);
    if (!na || !nb)
        return fail("no such node");
    const script::NodeDecl* da = declOf(graphNodes(doc)[*na]);
    const script::NodeDecl* db = declOf(graphNodes(doc)[*nb]);
    if (!da || !db)
        return fail("a node of an unknown type can't be linked");
    if (a.node == b.node)
        return fail("a node can't link to itself");
    // Which end is the output.
    GraphPin from, to;
    const script::NodeDecl* fromDecl = nullptr;
    const script::NodeDecl* toDecl = nullptr;
    if (da->outputIndex(a.pin) >= 0 && db->inputIndex(b.pin) >= 0) {
        from = a, to = b, fromDecl = da, toDecl = db;
    } else if (db->outputIndex(b.pin) >= 0 && da->inputIndex(a.pin) >= 0) {
        from = b, to = a, fromDecl = db, toDecl = da;
    } else {
        const bool bothOut = da->outputIndex(a.pin) >= 0 && db->outputIndex(b.pin) >= 0;
        const bool bothIn = da->inputIndex(a.pin) >= 0 && db->inputIndex(b.pin) >= 0;
        return fail(bothOut  ? "both are outputs: links go from an output to an input"
                    : bothIn ? "both are inputs: links go from an output to an input"
                             : "no such pin");
    }
    const script::PinDecl& op = fromDecl->outputs[static_cast<std::size_t>(fromDecl->outputIndex(from.pin))];
    const script::PinDecl& ip = toDecl->inputs[static_cast<std::size_t>(toDecl->inputIndex(to.pin))];
    if (op.type.isExec() != ip.type.isExec())
        return fail(op.type.isExec() ? "an exec output links to an exec input" : "a data output links to a data input");

    // What it replaces: the link into a data input, the link out of an exec output.
    std::vector<std::size_t> replaced;
    const DocJson& links = graphLinks(doc);
    for (std::size_t i = 0; i < links.size(); ++i) {
        const std::string lf = endOf(links[i], "from"), lt = endOf(links[i], "to");
        if (lf == from.text() && lt == to.text())
            return fail("they are linked already");
        if ((!ip.type.isExec() && lt == to.text()) || (op.type.isExec() && lf == from.text()))
            replaced.push_back(i);
    }
    if (links.size() - replaced.size() >= script::Limits{}.links)
        return fail("the script has as many links as it may");

    std::vector<DocEdit> edits;
    removeIndices(edits, "links", replaced);
    appendTo(edits, doc, "links", DocJson{{"from", from.text()}, {"to", to.text()}});

    // The checker's verdict: no error the graph didn't already have.
    MapDocument trial = doc;
    if (!trial.apply("", edits))
        return fail("the link doesn't fit the script");
    const auto before = errorsOf(checkGraphDocument(doc, options));
    const script::CheckResult after = checkGraphDocument(trial, options);
    for (const script::Diagnostic& d : after.diagnostics) {
        if (d.severity != script::Diagnostic::Severity::Error || before.count(d.text()))
            continue;
        // An input left to fill is unfinished, not wrong: linking a tank into one side of an
        // Equal makes its other side "need a link (tank)" until that is linked too.
        if (!d.pin.empty() && (d.message.starts_with("needs a value") || d.message.starts_with("needs a link")))
            continue;
        // A new error elsewhere still comes from this link; name it as the checker does.
        return fail(d.node.empty() ? d.message : d.node + (d.pin.empty() ? "" : "." + d.pin) + ": " + d.message);
    }
    return done(std::move(edits));
}

GraphEdits unlinkGraph(const MapDocument& doc, const std::vector<std::size_t>& linkIndices)
{
    std::vector<std::size_t> valid;
    for (const std::size_t i : linkIndices)
        if (i < graphLinks(doc).size())
            valid.push_back(i);
    std::vector<DocEdit> edits;
    removeIndices(edits, "links", valid);
    return done(std::move(edits), "no such links");
}

GraphEdits unlinkGraphPin(const MapDocument& doc, const GraphPin& pin)
{
    std::vector<std::size_t> found;
    const DocJson& links = graphLinks(doc);
    for (std::size_t i = 0; i < links.size(); ++i)
        if (endOf(links[i], "from") == pin.text() || endOf(links[i], "to") == pin.text())
            found.push_back(i);
    std::vector<DocEdit> edits;
    removeIndices(edits, "links", found);
    return done(std::move(edits), "the pin has no links");
}

std::vector<DocEdit> layoutUnplacedNodes(const MapDocument& doc,
                                         const std::function<glm::vec2(const script::Node&)>& size)
{
    const script::CheckResult checked = checkGraphDocument(doc);
    const script::Graph& g = checked.graph;
    std::vector<std::size_t> unplaced;
    glm::vec2 lo{0.0f}, hi{0.0f};
    bool any = false;
    for (std::size_t i = 0; i < g.nodes.size(); ++i) {
        if (!g.nodes[i].position) {
            unplaced.push_back(i);
            continue;
        }
        const glm::vec2 p = *g.nodes[i].position;
        lo = any ? glm::min(lo, p) : p;
        hi = any ? glm::max(hi, p + size(g.nodes[i])) : p + size(g.nodes[i]);
        any = true;
    }
    if (unplaced.empty())
        return {};
    std::vector<glm::vec2> pos(g.nodes.size());
    if (!any) {
        pos = script::layoutGraph(g, size, 80.0f, 30.0f);
    } else { // a row under what is placed
        float x = lo.x;
        for (const std::size_t i : unplaced) {
            pos[i] = {x, hi.y + 60.0f};
            x += size(g.nodes[i]).x + 40.0f;
        }
    }
    std::vector<DocEdit> edits;
    for (const std::size_t i : unplaced)
        if (const auto at = findGraphNode(doc, g.nodes[i].id))
            edits.push_back(DocEdit::set(DocPointer("/nodes/" + std::to_string(*at) + "/position"), positionJson(pos[i])));
    return edits;
}

} // namespace tg::edit
