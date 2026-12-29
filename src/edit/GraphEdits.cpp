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

std::string IdOf(const DocJson& node)
{
    return node.is_object() && node.contains("id") && node["id"].is_string() ? node["id"].get<std::string>()
                                                                             : std::string();
}

std::string TextAt(const DocJson& j, const char* key)
{
    return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

bool Touches(const DocJson& link, const std::string& node)
{
    for (const char* key : {"from", "to"})
    {
        const auto pin = ParseGraphPin(TextAt(link, key));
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
void RemoveIndices(std::vector<DocEdit>& edits, const GraphRef& graph, const char* array,
                   std::vector<std::size_t> indices)
{
    std::sort(indices.rbegin(), indices.rend());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    for (const std::size_t i : indices)
    {
        edits.push_back(DocEdit::Remove(DocPointer(graph.Path() + "/" + array + "/" + std::to_string(i))));
    }
}

void AppendTo(std::vector<DocEdit>& edits, const GraphRef& graph, const char* array, DocJson value)
{
    const std::string path = graph.Path() + "/" + array;
    if (!graph.Json().contains(array) || !graph.Json()[array].is_array())
    {
        edits.push_back(DocEdit::Set(DocPointer(path), DocJson::array({std::move(value)})));
        return;
    }
    edits.push_back(DocEdit::Insert(DocPointer(path + "/-"), std::move(value)));
}

// How many nodes or links the whole file has: its limits count functions too.
std::size_t CountAll(const MapDocument& doc, const char* array)
{
    std::size_t total = 0;
    const auto count = [&](const DocJson& j)
    {
        total += j.is_object() && j.contains(array) && j[array].is_array() ? j[array].size() : 0;
    };
    count(doc.GetJson());
    if (doc.GetJson().contains("functions"))
    {
        for (const DocJson& f : doc.GetJson()["functions"])
        {
            count(f);
        }
    }
    return total;
}

// Whether a function calls another, directly or through others (or is it).
bool Reaches(const MapDocument& doc, const std::string& from, const std::string& to)
{
    std::set<std::string> seen{from};
    std::vector<std::string> todo{from};
    while (!todo.empty())
    {
        const std::string at = todo.back();
        todo.pop_back();
        if (at == to)
        {
            return true;
        }
        for (const DocJson& n : GraphNodes(GraphRef(doc, at)))
        {
            if (const std::string callee = CalledFunction(n); !callee.empty() && seen.insert(callee).second)
            {
                todo.push_back(callee);
            }
        }
    }
    return false;
}

} // namespace

const DocJson& GraphRef::Json() const
{
    static const DocJson none;
    if (function.empty())
    {
        return doc.GetJson();
    }
    const auto i = FindGraphFunction(doc, function);
    return i ? doc.GetJson()["functions"][*i] : none;
}

std::string GraphRef::Path() const
{
    const auto i = function.empty() ? std::nullopt : FindGraphFunction(doc, function);
    return i ? "/functions/" + std::to_string(*i) : std::string();
}

std::optional<std::size_t> FindGraphFunction(const MapDocument& doc, std::string_view name)
{
    const DocJson& j = doc.GetJson();
    if (name.empty() || !j.is_object() || !j.contains("functions") || !j["functions"].is_array())
    {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < j["functions"].size(); ++i)
    {
        const DocJson& f = j["functions"][i];
        if (TextAt(f, "name") == name)
        {
            return i;
        }
    }
    return std::nullopt;
}

std::string CalledFunction(const DocJson& node)
{
    return TextAt(node, "type") == "function.call" && node.contains("settings") &&
                   node["settings"].is_object() && node["settings"].contains("function") &&
                   node["settings"]["function"].is_string()
               ? node["settings"]["function"].get<std::string>()
               : std::string();
}

GraphDecls::GraphDecls(const MapDocument& doc)
{
    // The checker makes the declarations; it needs only the signatures.
    const DocJson& j = doc.GetJson();
    const bool own = j.is_object() && j.contains("functions") && j["functions"].is_array();
    if (!own && GraphImports(j).empty())
    {
        return;
    }
    DocJson script = BlankGraph("signatures");
    script["imports"] = GraphImports(j);
    script["functions"] = DocJson::array();
    for (const DocJson& f : own ? j["functions"] : EmptyArray())
    {
        if (!f.is_object())
        {
            continue;
        }
        DocJson s = DocJson::object();
        for (const char* key : {"name", "description", "pure", "inputs", "outputs"})
        {
            if (f.contains(key))
            {
                s[key] = f[key];
            }
        }
        s["nodes"] = s["links"] = DocJson::array();
        script["functions"].push_back(std::move(s));
    }
    script::CheckOptions options;
    options.imports = doc.GetImportLoader();
    m_functions = script::CheckGraph(Plain(script), options).graph.functions;
}

const script::Function* GraphDecls::Find(std::string_view name) const
{
    for (const auto& f : m_functions)
    {
        if (f->name == name)
        {
            return f.get();
        }
    }
    return nullptr;
}

const script::NodeDecl* GraphDecls::Of(const DocJson& node, const std::string& function) const
{
    if (!node.is_object() || !node.contains("type") || !node["type"].is_string())
    {
        return nullptr;
    }
    const std::string type = node["type"].get<std::string>();
    if (type == "function.call")
    {
        const script::Function* f = Find(CalledFunction(node));
        return f ? &f->call : nullptr;
    }
    if (type == "function.entry" || type == "function.return")
    {
        const script::Function* f = Find(function);
        return !f ? nullptr : type == "function.entry" ? &f->entry : &f->result;
    }
    return script::FindNode(type);
}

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

DocJson BlankFunctionFile(const std::string& name)
{
    DocJson j = DocJson::object();
    j["format"] = script::SCRIPT_FORMAT;
    j["library"] = true;
    j["name"] = name;
    j["functions"] = DocJson::array();
    return j;
}

bool IsFunctionFile(const DocJson& json)
{
    return json.is_object() && json.contains("library") && json["library"] == true;
}

std::vector<std::string> GraphImports(const DocJson& json)
{
    std::vector<std::string> out;
    if (json.is_object() && json.contains("imports") && json["imports"].is_array())
    {
        for (const DocJson& i : json["imports"])
        {
            if (i.is_string())
            {
                out.push_back(i.get<std::string>());
            }
        }
    }
    return out;
}

namespace
{

const DocJson& ArrayOf(const GraphRef& graph, const char* key)
{
    const DocJson& j = graph.Json();
    return j.is_object() && j.contains(key) && j[key].is_array() ? j[key] : EmptyArray();
}

} // namespace

const DocJson& GraphNodes(const GraphRef& graph)
{
    return ArrayOf(graph, "nodes");
}

const DocJson& GraphLinks(const GraphRef& graph)
{
    return ArrayOf(graph, "links");
}

std::optional<std::size_t> FindGraphNode(const GraphRef& graph, std::string_view id)
{
    const DocJson& nodes = GraphNodes(graph);
    for (std::size_t i = 0; i < nodes.size(); ++i)
    {
        if (IdOf(nodes[i]) == id)
        {
            return i;
        }
    }
    return std::nullopt;
}

script::CheckResult CheckGraphDocument(const MapDocument& doc, const script::CheckOptions& options)
{
    script::CheckOptions with = options;
    if (!with.imports)
    {
        with.imports = doc.GetImportLoader();
    }
    return script::CheckGraph(Plain(doc.GetJson()), with);
}

const script::Graph* CheckedGraph(const script::CheckResult& checked, const std::string& function)
{
    if (function.empty())
    {
        return &checked.graph;
    }
    const int f = checked.graph.FindFunction(function);
    return f < 0 ? nullptr : &checked.graph.functions[static_cast<std::size_t>(f)]->body;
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

std::string NewNodeId(const GraphRef& graph, std::string_view type, const std::string& subject)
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
    if (type == "function.call")
    {
        base = subject; // the function's name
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
    for (const DocJson& n : GraphNodes(graph))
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

std::set<std::string> GraphChainOf(const GraphRef& graph, const std::string& root)
{
    const GraphDecls types(graph.doc);
    std::unordered_map<std::string, const script::NodeDecl*> decls;
    for (const DocJson& n : GraphNodes(graph))
    {
        decls[IdOf(n)] = types.Of(n, graph.function);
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
    for (const DocJson& l : GraphLinks(graph))
    {
        const auto from = ParseGraphPin(TextAt(l, "from")), to = ParseGraphPin(TextAt(l, "to"));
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

std::set<std::string> GraphHiddenBesides(const GraphRef& graph, const std::string& root)
{
    const std::set<std::string> shown = GraphChainOf(graph, root);
    std::set<std::string> hidden;
    if (shown.empty())
    {
        return hidden;
    }
    const GraphDecls types(graph.doc);
    for (const DocJson& n : GraphNodes(graph))
    {
        const script::NodeDecl* d = types.Of(n, graph.function);
        const std::string id = IdOf(n);
        if (id == root || !d || (d->kind != script::NodeKind::EVENT && d->kind != script::NodeKind::HOOK))
        {
            continue;
        }
        for (const std::string& other : GraphChainOf(graph, id))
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

GraphEdits AddGraphNode(const GraphRef& graph, std::string_view type, glm::vec2 position, std::string* id,
                        const std::string& subject)
{
    if (!graph.function.empty() && !FindGraphFunction(graph.doc, graph.function))
    {
        return Fail("no function '" + graph.function + "'");
    }
    if (graph.function.empty() && IsFunctionFile(graph.doc.GetJson()))
    {
        return Fail("a function file holds functions only: open or make one first");
    }
    const std::string newId = NewNodeId(graph, type, subject);
    DocJson node = DocJson::object();
    node["id"] = newId;
    node["type"] = type;
    if (type == "function.call")
    {
        node["settings"] = DocJson{{"function", subject}};
    }
    const GraphDecls types(graph.doc);
    const script::NodeDecl* decl = types.Of(node, graph.function);
    if (!decl)
    {
        return Fail(type == "function.call"      ? "no function '" + subject + "'"
                    : type.starts_with("function.") ? std::string(type) + " belongs in a function"
                                                    : "no node type '" + std::string(type) + "'");
    }
    if (!graph.function.empty())
    {
        const script::Function* f = types.Find(graph.function);
        if (const auto why = script::WhyNotInFunction(*decl, subject, f->pure))
        {
            return Fail(*why);
        }
        if (type == "function.call" && Reaches(graph.doc, subject, graph.function))
        {
            return Fail("'" + graph.function + "' would call itself");
        }
        if (type == "function.entry" || (type == "function.return" && f->pure))
        {
            for (const DocJson& n : GraphNodes(graph))
            {
                if (TextAt(n, "type") == type)
                {
                    return Fail("the function has its " + std::string(type) + " already");
                }
            }
        }
    }
    if (CountAll(graph.doc, "nodes") >= script::Limits{}.nodes)
    {
        return Fail("the script has as many nodes as it may");
    }
    if (decl->special == script::NodeSpecial::VARIABLE_GET || decl->special == script::NodeSpecial::VARIABLE_SET)
    {
        node["settings"] = DocJson{{"variable", subject}};
    }
    node["position"] = PositionJson(position);
    std::vector<DocEdit> edits;
    AppendTo(edits, graph, "nodes", std::move(node));
    if (id)
    {
        *id = newId;
    }
    return Done(std::move(edits));
}

GraphEdits RemoveGraphNodes(const GraphRef& graph, const std::vector<std::string>& ids)
{
    std::vector<std::size_t> nodes, links;
    for (const std::string& id : ids)
    {
        if (const auto i = FindGraphNode(graph, id))
        {
            nodes.push_back(*i);
        }
    }
    const DocJson& all = GraphLinks(graph);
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
    RemoveIndices(edits, graph, "links", links);
    RemoveIndices(edits, graph, "nodes", nodes);
    return Done(std::move(edits), "no such nodes");
}

GraphEdits DuplicateGraphNodes(const GraphRef& graph, const std::vector<std::string>& ids, glm::vec2 by,
                               std::vector<std::string>* copies)
{
    // New ids, taken one after another so the copies don't share one.
    MapDocument scratchDoc = graph.doc;
    const GraphRef scratch(scratchDoc, graph.function);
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
        const std::string type = node.value("type", std::string("node"));
        if (type == "function.entry")
        {
            continue; // a function has one
        }
        const std::string copy = NewNodeId(scratch, type, CalledFunction(node));
        renamed[id] = copy;
        node["id"] = copy;
        node["position"] = PositionJson(PositionOf(node.value("position", DocJson())).value_or(glm::vec2(0.0f)) + by);
        std::vector<DocEdit> add;
        AppendTo(add, scratch, "nodes", node);
        scratchDoc.Apply("", add);
        edits.insert(edits.end(), add.begin(), add.end());
        if (copies)
        {
            copies->push_back(copy);
        }
    }
    for (const DocJson& link : GraphLinks(graph))
    {
        const auto from = ParseGraphPin(TextAt(link, "from"));
        const auto to = ParseGraphPin(TextAt(link, "to"));
        if (!from || !to || !renamed.count(from->node) || !renamed.count(to->node))
        {
            continue;
        }
        DocJson copy = link;
        copy["from"] = renamed[from->node] + "." + from->pin;
        copy["to"] = renamed[to->node] + "." + to->pin;
        std::vector<DocEdit> add;
        AppendTo(add, scratch, "links", copy);
        scratchDoc.Apply("", add);
        edits.insert(edits.end(), add.begin(), add.end());
    }
    return Done(std::move(edits), "no such nodes");
}

GraphEdits MoveGraphNodes(const GraphRef& graph, const std::vector<std::pair<std::string, glm::vec2>>& positions)
{
    std::vector<DocEdit> edits;
    for (const auto& [id, p] : positions)
    {
        if (const auto i = FindGraphNode(graph, id))
        {
            edits.push_back(DocEdit::Set(DocPointer(graph.Path() + "/nodes/" + std::to_string(*i) + "/position"), PositionJson(p)));
        }
    }
    return Done(std::move(edits), "no such nodes");
}

GraphEdits RenameGraphNode(const GraphRef& graph, const std::string& id, const std::string& newId)
{
    const auto i = FindGraphNode(graph, id);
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
    if (FindGraphNode(graph, newId))
    {
        return Fail("there is already a node '" + newId + "'");
    }
    std::vector<DocEdit> edits{DocEdit::Set(DocPointer(graph.Path() + "/nodes/" + std::to_string(*i) + "/id"), newId)};
    const DocJson& links = GraphLinks(graph);
    for (std::size_t l = 0; l < links.size(); ++l)
    {
        for (const char* key : {"from", "to"})
        {
            if (const auto pin = ParseGraphPin(TextAt(links[l], key)); pin && pin->node == id)
            {
                edits.push_back(
                    DocEdit::Set(DocPointer(graph.Path() + "/links/" + std::to_string(l) + "/" + key), newId + "." + pin->pin));
            }
        }
    }
    return Done(std::move(edits));
}

GraphEdits SetGraphLiteral(const GraphRef& graph, const std::string& node, const std::string& pin,
                           const DocJson& value)
{
    const auto i = FindGraphNode(graph, node);
    if (!i)
    {
        return Fail("no node '" + node + "'");
    }
    const DocJson& n = GraphNodes(graph)[*i];
    const GraphDecls types(graph.doc);
    const script::NodeDecl* decl = types.Of(n, graph.function);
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
    const std::string base = graph.Path() + "/nodes/" + std::to_string(*i) + "/inputs";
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

GraphEdits SetGraphNodeVariable(const GraphRef& graph, const std::string& node, const std::string& variable)
{
    const auto i = FindGraphNode(graph, node);
    if (!i)
    {
        return Fail("no node '" + node + "'");
    }
    const std::string path = graph.Path() + "/nodes/" + std::to_string(*i) + "/settings";
    const DocJson& n = GraphNodes(graph)[*i];
    if (!n.contains("settings") || !n["settings"].is_object())
    {
        return Done({DocEdit::Set(DocPointer(path), DocJson{{"variable", variable}})});
    }
    return Done({DocEdit::Set(DocPointer(path + "/variable"), variable)});
}

GraphEdits LinkGraphPins(const GraphRef& graph, const GraphPin& a, const GraphPin& b,
                         const script::CheckOptions& options)
{
    const auto na = FindGraphNode(graph, a.node);
    const auto nb = FindGraphNode(graph, b.node);
    if (!na || !nb)
    {
        return Fail("no such node");
    }
    const GraphDecls types(graph.doc);
    const script::NodeDecl* da = types.Of(GraphNodes(graph)[*na], graph.function);
    const script::NodeDecl* db = types.Of(GraphNodes(graph)[*nb], graph.function);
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
    const DocJson& links = GraphLinks(graph);
    for (std::size_t i = 0; i < links.size(); ++i)
    {
        const std::string lf = TextAt(links[i], "from"), lt = TextAt(links[i], "to");
        if (lf == from.Text() && lt == to.Text())
        {
            return Fail("they are linked already");
        }
        if ((!ip.type.IsExec() && lt == to.Text()) || (op.type.IsExec() && lf == from.Text()))
        {
            replaced.push_back(i);
        }
    }
    if (CountAll(graph.doc, "links") - replaced.size() >= script::Limits{}.links)
    {
        return Fail("the script has as many links as it may");
    }

    std::vector<DocEdit> edits;
    RemoveIndices(edits, graph, "links", replaced);
    AppendTo(edits, graph, "links", DocJson{{"from", from.Text()}, {"to", to.Text()}});

    // The checker's verdict: no error the graph didn't already have.
    MapDocument trial = graph.doc;
    if (!trial.Apply("", edits))
    {
        return Fail("the link doesn't fit the script");
    }
    const auto before = ErrorsOf(CheckGraphDocument(graph.doc, options));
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
        const std::string where =
            d.function == graph.function ? std::string() : d.function.empty() ? "the script: " : d.function + ": ";
        return Fail(where +
                    (d.node.empty() ? d.message : d.node + (d.pin.empty() ? "" : "." + d.pin) + ": " + d.message));
    }
    return Done(std::move(edits));
}

GraphEdits UnlinkGraph(const GraphRef& graph, const std::vector<std::size_t>& linkIndices)
{
    std::vector<std::size_t> valid;
    for (const std::size_t i : linkIndices)
    {
        if (i < GraphLinks(graph).size())
        {
            valid.push_back(i);
        }
    }
    std::vector<DocEdit> edits;
    RemoveIndices(edits, graph, "links", valid);
    return Done(std::move(edits), "no such links");
}

GraphEdits UnlinkGraphPin(const GraphRef& graph, const GraphPin& pin)
{
    std::vector<std::size_t> found;
    const DocJson& links = GraphLinks(graph);
    for (std::size_t i = 0; i < links.size(); ++i)
    {
        if (TextAt(links[i], "from") == pin.Text() || TextAt(links[i], "to") == pin.Text())
        {
            found.push_back(i);
        }
    }
    std::vector<DocEdit> edits;
    RemoveIndices(edits, graph, "links", found);
    return Done(std::move(edits), "the pin has no links");
}

std::vector<DocEdit> LayoutUnplacedNodes(const GraphRef& graph,
                                         const std::function<glm::vec2(const script::Node&)>& size)
{
    const script::CheckResult checked = CheckGraphDocument(graph.doc);
    const script::Graph* found = CheckedGraph(checked, graph.function);
    if (!found)
    {
        return {};
    }
    const script::Graph& g = *found;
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
        if (const auto at = FindGraphNode(graph, g.nodes[i].id))
        {
            edits.push_back(
                DocEdit::Set(DocPointer(graph.Path() + "/nodes/" + std::to_string(*at) + "/position"), PositionJson(pos[i])));
        }
    }
    return edits;
}

} // namespace tg::edit
