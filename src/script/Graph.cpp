#include "script/Graph.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_map>

namespace tg::script
{

std::string Diagnostic::Text() const
{
    std::string s = severity == Severity::FAILURE ? "error: " : "warning: ";
    if (!node.empty())
    {
        s += "node '" + node + "'";
        if (!pin.empty())
        {
            s += " pin '" + pin + "'";
        }
        s += ": ";
    }
    return s + message;
}

ValueType Node::InputType(std::size_t pin) const
{
    const PinDecl& p = decl->inputs[pin];
    if (!p.wildcard)
    {
        return p.type;
    }
    const ValueType t = wildcard.value_or(ValueType{});
    return p.type.list ? ValueType{t.base, true} : t;
}

ValueType Node::OutputType(std::size_t pin) const
{
    const PinDecl& p = decl->outputs[pin];
    if (!p.wildcard)
    {
        return p.type;
    }
    const ValueType t = wildcard.value_or(ValueType{});
    return p.type.list ? ValueType{t.base, true} : t;
}

int Graph::FindNode(std::string_view id) const
{
    for (std::size_t i = 0; i < nodes.size(); ++i)
    {
        if (nodes[i].id == id)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int Graph::FindVariable(std::string_view n) const
{
    for (std::size_t i = 0; i < variables.size(); ++i)
    {
        if (variables[i].name == n)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int Graph::LinkInto(std::size_t node, std::size_t pin) const
{
    for (std::size_t i = 0; i < links.size(); ++i)
    {
        if (links[i].to.node == node && links[i].to.pin == pin)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::vector<std::size_t> Graph::LinksFrom(std::size_t node, std::size_t pin) const
{
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < links.size(); ++i)
    {
        if (links[i].from.node == node && links[i].from.pin == pin)
        {
            out.push_back(i);
        }
    }
    return out;
}

std::size_t CheckResult::Errors() const
{
    return static_cast<std::size_t>(std::count_if(diagnostics.begin(), diagnostics.end(),
                                                  [](const Diagnostic& d)
                                                  {
                                                      return d.severity == Diagnostic::Severity::FAILURE;
                                                  }));
}

std::size_t CheckResult::Warnings() const
{
    return diagnostics.size() - Errors();
}

bool IsValidScriptName(std::string_view name)
{
    if (name.empty() || name.size() > 128 || name.front() == '/' || name.back() == '/')
    {
        return false;
    }
    char prev = '/';
    for (char c : name)
    {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '-' || c == '/';
        if (!ok || (c == '/' && prev == '/'))
        {
            return false;
        }
        prev = c;
    }
    return true;
}

std::filesystem::path ScriptPath(const std::filesystem::path& dataDir, std::string_view name)
{
    return dataDir / "scripts" / std::filesystem::path(std::string(name) + ".json");
}

namespace
{

using Severity = Diagnostic::Severity;

bool ValidId(std::string_view id, std::size_t maxLength)
{
    if (id.empty() || id.size() > maxLength)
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

// The type a literal suggests for a wildcard pin.
std::optional<ValueType> LiteralType(const Json& v)
{
    if (v.is_boolean())
    {
        return types::BOOL;
    }
    if (v.is_number_integer())
    {
        return types::INT;
    }
    if (v.is_number())
    {
        return types::FLOAT;
    }
    if (v.is_string())
    {
        return types::STRING;
    }
    if (v.is_array() && v.size() == 3)
    {
        return types::VEC3;
    }
    return std::nullopt;
}

class Checker
{
public:
    Checker(const Json& source, const CheckOptions& options) : m_src(source), m_opt(options)
    {
    }

    CheckResult Run()
    {
        if (ReadTop())
        {
            ReadVariables();
            ReadNodes();
            ReadLinks();
            if (m_structureOk)
            {
                ComputeOwners();
                BindWildcards();
                CheckLinkTypes();
                CheckInputs();
                CheckExec();
                CheckOwnership();
                CheckDataCycles();
            }
        }
        return {std::move(m_graph), std::move(m_diags)};
    }

private:
    const Json& m_src;
    const CheckOptions& m_opt;
    Graph m_graph;
    std::vector<Diagnostic> m_diags;
    bool m_structureOk = true;
    std::unordered_map<const Node*, ValueType> m_rejected; // a type offered to a wildcard that can't take it

    void Error(std::string node, std::string pin, std::string message)
    {
        m_diags.push_back({Severity::FAILURE, std::move(node), std::move(pin), std::move(message)});
    }
    void Warning(std::string node, std::string pin, std::string message)
    {
        m_diags.push_back({Severity::WARNING, std::move(node), std::move(pin), std::move(message)});
    }

    // --- Reading -----------------------------------------------------------

    bool ReadTop()
    {
        if (!m_src.is_object())
        {
            Error({}, {}, "a script is a JSON object");
            return false;
        }
        const auto format = m_src.find("format");
        if (format == m_src.end() || !format->is_number_integer() || format->get<int>() != SCRIPT_FORMAT)
        {
            Error({}, {}, "\"format\" must be " + std::to_string(SCRIPT_FORMAT));
            return false;
        }
        const auto name = m_src.find("name");
        if (name == m_src.end() || !name->is_string() || name->get_ref<const std::string&>().empty())
        {
            Error({}, {}, "\"name\" must be a non-empty string");
        }
        else if (name->get_ref<const std::string&>().size() > m_opt.limits.nameLength)
        {
            Error({}, {}, "\"name\" is too long");
        }
        else
        {
            m_graph.name = name->get<std::string>();
        }
        if (const auto d = m_src.find("description"); d != m_src.end())
        {
            if (!d->is_string() || d->get_ref<const std::string&>().size() > m_opt.limits.descriptionLength)
            {
                Error({}, {},
                      "\"description\" must be a string of at most " + std::to_string(m_opt.limits.descriptionLength) +
                          " bytes");
            }
            else
            {
                m_graph.description = d->get<std::string>();
            }
        }
        for (const char* key : {"nodes", "links"})
        {
            const auto it = m_src.find(key);
            if (it == m_src.end() || !it->is_array())
            {
                Error({}, {}, std::string("\"") + key + "\" must be an array");
                return false;
            }
        }
        if (const auto v = m_src.find("variables"); v != m_src.end() && !v->is_array())
        {
            Error({}, {}, "\"variables\" must be an array");
            return false;
        }
        for (auto it = m_src.begin(); it != m_src.end(); ++it)
        {
            static const std::set<std::string> known{"format", "name", "description", "variables", "nodes", "links"};
            if (!known.contains(it.key()))
            {
                m_graph.extra[it.key()] = it.value();
            }
        }
        if (m_src["nodes"].size() > m_opt.limits.nodes)
        {
            Error({}, {}, "more than " + std::to_string(m_opt.limits.nodes) + " nodes");
            return false;
        }
        if (m_src["links"].size() > m_opt.limits.links)
        {
            Error({}, {}, "more than " + std::to_string(m_opt.limits.links) + " links");
            return false;
        }
        return true;
    }

    void ReadVariables()
    {
        const auto it = m_src.find("variables");
        if (it == m_src.end())
        {
            return;
        }
        if (it->size() > m_opt.limits.variables)
        {
            Error({}, {}, "more than " + std::to_string(m_opt.limits.variables) + " variables");
            return;
        }
        for (const Json& v : *it)
        {
            if (!v.is_object())
            {
                Error({}, {}, "each variable is an object");
                continue;
            }
            Variable var;
            var.name = JsonGetOr<std::string>(v, "name", "");
            const std::string where = "variable '" + var.name + "': ";
            if (!ValidId(var.name, m_opt.limits.idLength))
            {
                Error({}, {}, "variable name '" + var.name + "' must be letters, digits, '_' or '-'");
                continue;
            }
            if (m_graph.FindVariable(var.name) >= 0)
            {
                Error({}, {}, where + "declared twice");
                continue;
            }
            const auto type = ParseType(JsonGetOr<std::string>(v, "type", ""));
            if (!type || type->IsExec())
            {
                Error({}, {}, where + "unknown type '" + JsonGetOr<std::string>(v, "type", "") + "'");
                continue;
            }
            var.type = *type;
            const std::string scope = JsonGetOr<std::string>(v, "scope", "room");
            if (scope == "room")
            {
                var.scope = VariableScope::ROOM;
            }
            else if (scope == "tank")
            {
                var.scope = VariableScope::TANK;
            }
            else
            {
                Error({}, {}, where + "scope must be \"room\" or \"tank\"");
                continue;
            }
            var.description = JsonGetOr<std::string>(v, "description", "");
            var.initial = ZeroLiteral(var.type);
            if (const auto d = v.find("default"); d != v.end())
            {
                if (const auto problem = CheckLiteral(var.type, *d))
                {
                    Error({}, {}, where + "default: " + *problem);
                }
                else
                {
                    var.initial = *d;
                }
            }
            m_graph.variables.push_back(std::move(var));
        }
    }

    void ReadNodes()
    {
        std::set<std::string> ids;
        for (const Json& n : m_src["nodes"])
        {
            if (!n.is_object())
            {
                Error({}, {}, "each node is an object");
                m_structureOk = false;
                continue;
            }
            Node node;
            node.id = JsonGetOr<std::string>(n, "id", "");
            if (!ValidId(node.id, m_opt.limits.idLength))
            {
                Error({}, {},
                      "node id '" + node.id + "' must be 1 to " + std::to_string(m_opt.limits.idLength) +
                          " letters, digits, '_' or '-'");
                m_structureOk = false;
                continue;
            }
            if (!ids.insert(node.id).second)
            {
                Error(node.id, {}, "two nodes have this id");
                m_structureOk = false;
                continue;
            }
            node.type = JsonGetOr<std::string>(n, "type", "");
            node.decl = FindNode(node.type);
            if (!node.decl)
            {
                Error(node.id, {}, "unknown node type '" + node.type + "'");
                m_structureOk = false;
                continue;
            }
            for (auto it = n.begin(); it != n.end(); ++it)
            {
                static const std::set<std::string> known{"id", "type", "inputs", "settings", "position"};
                if (!known.contains(it.key()))
                {
                    node.extra[it.key()] = it.value();
                }
            }
            if (const auto p = n.find("position"); p != n.end())
            {
                if (p->is_array() && p->size() == 2 && (*p)[0].is_number() && (*p)[1].is_number() &&
                    std::isfinite((*p)[0].get<double>()) && std::isfinite((*p)[1].get<double>()))
                {
                    node.position = glm::vec2((*p)[0].get<float>(), (*p)[1].get<float>());
                }
                else
                {
                    Warning(node.id, {}, "\"position\" must be [x, y]; ignored");
                }
            }
            ReadLiterals(node, n);
            ReadSettings(node, n);
            m_graph.nodes.push_back(std::move(node));
        }
    }

    void ReadLiterals(Node& node, const Json& n)
    {
        const auto it = n.find("inputs");
        if (it == n.end())
        {
            return;
        }
        if (!it->is_object())
        {
            Error(node.id, {}, "\"inputs\" must be an object of pin values");
            return;
        }
        for (auto lit = it->begin(); lit != it->end(); ++lit)
        {
            const int index = node.decl->InputIndex(lit.key());
            if (index < 0)
            {
                Error(node.id, lit.key(), "no such input on " + node.type);
                continue;
            }
            const PinDecl& pin = node.decl->inputs[static_cast<std::size_t>(index)];
            if (pin.type.IsExec())
            {
                Error(node.id, lit.key(), "exec pins take links, not values");
                continue;
            }
            if (!pin.wildcard)
            {
                if (const auto problem = CheckLiteral(pin.type, lit.value()))
                {
                    Error(node.id, lit.key(), *problem);
                    continue;
                }
                if (!pin.options.empty() && std::find(pin.options.begin(), pin.options.end(),
                                                      lit.value().get<std::string>()) == pin.options.end())
                {
                    std::string list;
                    for (const auto& o : pin.options)
                    {
                        list += (list.empty() ? "\"" : ", \"") + o + "\"";
                    }
                    Error(node.id, lit.key(), "must be one of " + list);
                    continue;
                }
                if (pin.type.base == BaseType::ENTITY && m_opt.entityExists &&
                    !m_opt.entityExists(*Guid::Parse(lit.value().get<std::string>())))
                {
                    Error(node.id, lit.key(), "no entity " + lit.value().get<std::string>() + " in the map");
                    continue;
                }
            }
            node.literals[lit.key()] = lit.value();
        }
    }

    void ReadSettings(Node& node, const Json& n)
    {
        const bool isVar =
            node.decl->special == NodeSpecial::VARIABLE_GET || node.decl->special == NodeSpecial::VARIABLE_SET;
        const auto it = n.find("settings");
        if (!isVar)
        {
            if (it != n.end() && !(it->is_object() && it->empty()))
            {
                Warning(node.id, {}, node.type + " has no settings; ignored");
            }
            return;
        }
        if (it == n.end() || !it->is_object() || !it->contains("variable") || !(*it)["variable"].is_string())
        {
            Error(node.id, {}, "needs \"settings\": { \"variable\": \"<name>\" }");
            return;
        }
        node.variable = (*it)["variable"].get<std::string>();
        node.variableIndex = m_graph.FindVariable(node.variable);
        if (node.variableIndex < 0)
        {
            Error(node.id, {}, "no variable named '" + node.variable + "'");
        }
    }

    // "node.pin" -> (node index, pin name)
    std::optional<std::pair<std::size_t, std::string>> Endpoint(const Json& v, const char* what, std::size_t linkIndex)
    {
        const std::string where = "link " + std::to_string(linkIndex + 1) + ": ";
        if (!v.is_string())
        {
            Error({}, {}, where + "\"" + what + "\" must be \"node.pin\"");
            return std::nullopt;
        }
        const std::string& s = v.get_ref<const std::string&>();
        const auto dot = s.find('.');
        if (dot == std::string::npos || dot == 0 || dot + 1 == s.size())
        {
            Error({}, {}, where + "\"" + what + "\" must be \"node.pin\", not \"" + s + "\"");
            return std::nullopt;
        }
        const int node = m_graph.FindNode(s.substr(0, dot));
        if (node < 0)
        {
            Error({}, {}, where + "no node '" + s.substr(0, dot) + "'");
            return std::nullopt;
        }
        return std::make_pair(static_cast<std::size_t>(node), s.substr(dot + 1));
    }

    void ReadLinks()
    {
        const Json& links = m_src["links"];
        for (std::size_t i = 0; i < links.size(); ++i)
        {
            const Json& l = links[i];
            if (!l.is_object())
            {
                Error({}, {}, "link " + std::to_string(i + 1) + " is not an object");
                continue;
            }
            const auto from = Endpoint(l.contains("from") ? l["from"] : Json(), "from", i);
            const auto to = Endpoint(l.contains("to") ? l["to"] : Json(), "to", i);
            if (!from || !to)
            {
                continue;
            }
            const Node& a = m_graph.nodes[from->first];
            const Node& b = m_graph.nodes[to->first];
            const int out = a.decl->OutputIndex(from->second);
            const int in = b.decl->InputIndex(to->second);
            if (out < 0)
            {
                Error(a.id, from->second,
                      a.decl->InputIndex(from->second) >= 0 ? "is an input; links go from an output"
                                                            : "no such output on " + a.type);
                continue;
            }
            if (in < 0)
            {
                Error(b.id, to->second,
                      b.decl->OutputIndex(to->second) >= 0 ? "is an output; links go to an input"
                                                           : "no such input on " + b.type);
                continue;
            }
            const PinDecl& op = a.decl->outputs[static_cast<std::size_t>(out)];
            const PinDecl& ip = b.decl->inputs[static_cast<std::size_t>(in)];
            if (op.type.IsExec() != ip.type.IsExec())
            {
                Error(b.id, ip.name,
                      "can't link " + std::string(op.type.IsExec() ? "an exec" : "a data") + " output (" + a.id + "." +
                          op.name + ") to " + (ip.type.IsExec() ? "an exec" : "a data") + " input");
                continue;
            }
            if (from->first == to->first)
            {
                Error(a.id, {}, "a node can't link to itself");
                continue;
            }
            const Link link{{from->first, static_cast<std::size_t>(out)}, {to->first, static_cast<std::size_t>(in)}};
            const bool duplicate = std::any_of(m_graph.links.begin(), m_graph.links.end(),
                                               [&](const Link& x)
                                               {
                                                   return x.from.node == link.from.node &&
                                                          x.from.pin == link.from.pin && x.to.node == link.to.node &&
                                                          x.to.pin == link.to.pin;
                                               });
            if (duplicate)
            {
                Warning(b.id, ip.name, "the same link twice; ignored");
                continue;
            }
            if (!ip.type.IsExec() && m_graph.LinkInto(link.to.node, link.to.pin) >= 0)
            {
                Error(b.id, ip.name, "a data input takes one link");
                continue;
            }
            if (op.type.IsExec() && !m_graph.LinksFrom(link.from.node, link.from.pin).empty())
            {
                Error(a.id, op.name, "an exec output takes one link (use flow.sequence to run several things)");
                continue;
            }
            if (b.literals.contains(ip.name))
            {
                Warning(b.id, ip.name, "has a link and a value; the value is ignored");
            }
            m_graph.links.push_back(link);
        }
    }

    // --- Exec ownership -----------------------------------------------------

    static bool IsRoot(const Node& n)
    {
        return n.decl->kind == NodeKind::EVENT || n.decl->kind == NodeKind::HOOK;
    }

    static bool HasExec(const Node& n)
    {
        return n.decl->kind != NodeKind::PURE_VALUE;
    }

    void ComputeOwners()
    {
        // Exec: everything an event's chain reaches.
        std::vector<std::vector<std::size_t>> next(m_graph.nodes.size());
        for (const Link& l : m_graph.links)
        {
            if (m_graph.nodes[l.from.node].decl->outputs[l.from.pin].type.IsExec())
            {
                next[l.from.node].push_back(l.to.node);
            }
        }
        for (std::size_t root = 0; root < m_graph.nodes.size(); ++root)
        {
            if (!IsRoot(m_graph.nodes[root]))
            {
                continue;
            }
            std::vector<bool> seen(m_graph.nodes.size(), false);
            std::vector<std::size_t> stack{root};
            seen[root] = true;
            while (!stack.empty())
            {
                const std::size_t n = stack.back();
                stack.pop_back();
                m_graph.nodes[n].owners.push_back(root);
                for (std::size_t m : next[n])
                {
                    if (!seen[m])
                    {
                        seen[m] = true;
                        stack.push_back(m);
                    }
                }
            }
        }
        // Pure nodes belong to the events of the nodes that use their values.
        bool changed = true;
        for (int pass = 0; changed && pass < static_cast<int>(m_graph.nodes.size()) + 1; ++pass)
        {
            changed = false;
            for (const Link& l : m_graph.links)
            {
                Node& src = m_graph.nodes[l.from.node];
                if (HasExec(src))
                {
                    continue;
                }
                for (std::size_t owner : m_graph.nodes[l.to.node].owners)
                {
                    if (std::find(src.owners.begin(), src.owners.end(), owner) == src.owners.end())
                    {
                        src.owners.push_back(owner);
                        changed = true;
                    }
                }
            }
        }
        for (Node& n : m_graph.nodes)
        {
            std::sort(n.owners.begin(), n.owners.end());
        }
    }

    // The hook a node answers (hook.return, hook.call_previous), if exactly one.
    std::optional<std::size_t> AnsweredHook(const Node& n)
    {
        if (n.owners.size() != 1 || m_graph.nodes[n.owners[0]].decl->kind != NodeKind::HOOK)
        {
            return std::nullopt;
        }
        return n.owners[0];
    }

    // --- Types --------------------------------------------------------------

    static bool Allowed(const NodeDecl& d, ValueType t)
    {
        if (t.IsExec())
        {
            return false;
        }
        if (d.wildcardAllowed.empty())
        {
            if (!t.list)
            {
                return true;
            }
            // A list T only where no pin is already list<T>.
            for (const auto& p : d.inputs)
            {
                if (p.wildcard && p.type.list)
                {
                    return false;
                }
            }
            for (const auto& p : d.outputs)
            {
                if (p.wildcard && p.type.list)
                {
                    return false;
                }
            }
            return true;
        }
        return std::find(d.wildcardAllowed.begin(), d.wildcardAllowed.end(), t) != d.wildcardAllowed.end();
    }

    // What T would be for a pin declared as `pin` to have type `seen`.
    static std::optional<ValueType> TFromPin(const PinDecl& pin, ValueType seen)
    {
        if (pin.type.list)
        {
            if (!seen.list)
            {
                return std::nullopt;
            }
            return ValueType{seen.base, false};
        }
        return seen;
    }

    // Offers a type for a node's T. Returns true if T changed.
    bool Offer(Node& n, ValueType t)
    {
        if (!Allowed(*n.decl, t))
        {
            m_rejected.emplace(&n, t);
            return false;
        }
        if (!n.wildcard)
        {
            n.wildcard = t;
            return true;
        }
        // An int and a float meet as float.
        if (*n.wildcard == types::INT && t == types::FLOAT && Allowed(*n.decl, types::FLOAT))
        {
            n.wildcard = types::FLOAT;
            return true;
        }
        return false;
    }

    void BindWildcards()
    {
        // Fixed sources: variables and hooks.
        for (Node& n : m_graph.nodes)
        {
            switch (n.decl->special)
            {
            case NodeSpecial::VARIABLE_GET:
            case NodeSpecial::VARIABLE_SET:
                if (n.variableIndex >= 0)
                {
                    n.wildcard = m_graph.variables[static_cast<std::size_t>(n.variableIndex)].type;
                }
                break;
            case NodeSpecial::HOOK_RETURN:
            case NodeSpecial::CALL_PREVIOUS:
                if (const auto hook = AnsweredHook(n))
                {
                    n.wildcard = *m_graph.nodes[*hook].decl->hookResult;
                }
                break;
            default:
                break;
            }
        }
        // Links, both ways, until nothing changes; then literals; then links again.
        auto propagate = [&]
        {
            bool changed = true;
            for (int pass = 0; changed && pass < 64; ++pass)
            {
                changed = false;
                for (const Link& l : m_graph.links)
                {
                    Node& a = m_graph.nodes[l.from.node];
                    Node& b = m_graph.nodes[l.to.node];
                    const PinDecl& op = a.decl->outputs[l.from.pin];
                    const PinDecl& ip = b.decl->inputs[l.to.pin];
                    if (op.type.IsExec())
                    {
                        continue;
                    }
                    const bool aKnown = !op.wildcard || a.wildcard;
                    const bool bKnown = !ip.wildcard || b.wildcard;
                    if (ip.wildcard && aKnown && b.decl->special == NodeSpecial::NONE)
                    {
                        if (const auto t = TFromPin(ip, a.OutputType(l.from.pin)))
                        {
                            changed |= Offer(b, *t);
                        }
                    }
                    if (op.wildcard && bKnown && !a.wildcard && a.decl->special == NodeSpecial::NONE)
                    {
                        if (const auto t = TFromPin(op, b.InputType(l.to.pin)))
                        {
                            changed |= Offer(a, *t);
                        }
                    }
                }
            }
        };
        propagate();
        bool any = false;
        for (Node& n : m_graph.nodes)
        {
            if (n.wildcard || n.decl->special != NodeSpecial::NONE)
            {
                continue;
            }
            for (auto it = n.literals.begin(); it != n.literals.end(); ++it)
            {
                const PinDecl& pin = n.decl->inputs[static_cast<std::size_t>(n.decl->InputIndex(it.key()))];
                if (pin.wildcard && !pin.type.list)
                {
                    if (const auto t = LiteralType(it.value()))
                    {
                        any |= Offer(n, *t);
                    }
                }
            }
        }
        if (any)
        {
            propagate();
        }

        for (Node& n : m_graph.nodes)
        {
            if (!n.decl->HasWildcard())
            {
                continue;
            }
            if (!n.wildcard)
            {
                if (n.decl->special == NodeSpecial::HOOK_RETURN || n.decl->special == NodeSpecial::CALL_PREVIOUS)
                {
                    if (!n.owners.empty())
                    {
                        Error(n.id, {}, n.type + " must be run by exactly one hook's chain");
                    }
                }
                else if (const auto it = m_rejected.find(&n); it != m_rejected.end())
                {
                    Error(n.id, {}, n.type + " doesn't work on " + TypeName(it->second));
                }
                else if (n.decl->special == NodeSpecial::NONE)
                {
                    Error(n.id, {}, "can't tell what type its pins are: link a value to one of them");
                }
                continue;
            }
            if (n.decl->special == NodeSpecial::NONE && !Allowed(*n.decl, *n.wildcard))
            {
                Error(n.id, {}, n.type + " doesn't work on " + TypeName(*n.wildcard));
            }
            // Wildcard literals, now the type is known.
            for (auto it = n.literals.begin(); it != n.literals.end(); ++it)
            {
                const std::size_t index = static_cast<std::size_t>(n.decl->InputIndex(it.key()));
                if (!n.decl->inputs[index].wildcard)
                {
                    continue;
                }
                if (const auto problem = CheckLiteral(n.InputType(index), it.value()))
                {
                    Error(n.id, it.key(), *problem);
                }
            }
        }
    }

    void CheckLinkTypes()
    {
        for (const Link& l : m_graph.links)
        {
            const Node& a = m_graph.nodes[l.from.node];
            const Node& b = m_graph.nodes[l.to.node];
            const PinDecl& op = a.decl->outputs[l.from.pin];
            if (op.type.IsExec())
            {
                continue;
            }
            if ((op.wildcard && !a.wildcard) || (b.decl->inputs[l.to.pin].wildcard && !b.wildcard))
            {
                continue; // reported already
            }
            const ValueType from = a.OutputType(l.from.pin);
            const ValueType to = b.InputType(l.to.pin);
            if (!CanConvert(from, to))
            {
                Error(b.id, b.decl->inputs[l.to.pin].name,
                      "can't take " + TypeName(from) + " from " + a.id + "." + op.name + " (it needs " + TypeName(to) +
                          ")");
            }
        }
    }

    void CheckInputs()
    {
        for (std::size_t i = 0; i < m_graph.nodes.size(); ++i)
        {
            const Node& n = m_graph.nodes[i];
            const bool isVar =
                n.decl->special == NodeSpecial::VARIABLE_GET || n.decl->special == NodeSpecial::VARIABLE_SET;
            const bool perTank =
                isVar && n.variableIndex >= 0 &&
                m_graph.variables[static_cast<std::size_t>(n.variableIndex)].scope == VariableScope::TANK;
            for (std::size_t p = 0; p < n.decl->inputs.size(); ++p)
            {
                const PinDecl& pin = n.decl->inputs[p];
                if (pin.type.IsExec())
                {
                    continue;
                }
                const bool linked = m_graph.LinkInto(i, p) >= 0;
                if (isVar && pin.name == "tank")
                {
                    if (perTank && !linked)
                    {
                        Error(n.id, "tank", "'" + n.variable + "' is a per-tank variable: link the tank");
                    }
                    else if (!perTank && linked && n.variableIndex >= 0)
                    {
                        Error(n.id, "tank", "'" + n.variable + "' is a room variable: it has no tank");
                    }
                    continue;
                }
                if (linked || n.literals.contains(pin.name) || !pin.defaultValue.is_null() || pin.optional)
                {
                    continue;
                }
                if (pin.wildcard && !n.wildcard)
                {
                    continue; // reported already
                }
                Error(n.id, pin.name,
                      HasLiteral(n.InputType(p)) ? "needs a value: link one or set it in \"inputs\""
                                                 : "needs a link (" + TypeName(n.InputType(p)) + ")");
            }
        }
    }

    void CheckExec()
    {
        const std::size_t count = m_graph.nodes.size();
        // Unreached nodes, empty events, one handler per hook.
        std::set<std::string> hooks;
        for (std::size_t i = 0; i < count; ++i)
        {
            const Node& n = m_graph.nodes[i];
            if (IsRoot(n))
            {
                if (m_graph.LinksFrom(i, 0).empty())
                {
                    Warning(n.id, {}, "nothing is connected to this " + std::string(KindName(n.decl->kind)));
                }
                if (n.decl->kind == NodeKind::HOOK && !hooks.insert(n.type).second)
                {
                    Error(n.id, {}, "a script handles " + n.type + " once");
                }
                continue;
            }
            if (HasExec(n) && n.owners.empty())
            {
                Warning(n.id, {}, "no event runs this node");
            }
        }
        // Answers belong to one hook.
        for (const Node& n : m_graph.nodes)
        {
            if (n.decl->special != NodeSpecial::HOOK_RETURN && n.decl->special != NodeSpecial::CALL_PREVIOUS)
            {
                continue;
            }
            if (!n.owners.empty() && !AnsweredHook(n))
            {
                Error(n.id, {}, n.type + " must be run by exactly one hook's chain");
            }
        }
        // Hooks that never answer.
        for (std::size_t i = 0; i < count; ++i)
        {
            const Node& n = m_graph.nodes[i];
            if (n.decl->kind != NodeKind::HOOK || m_graph.LinksFrom(i, 0).empty())
            {
                continue;
            }
            const bool answers = std::any_of(m_graph.nodes.begin(), m_graph.nodes.end(),
                                             [&](const Node& m)
                                             {
                                                 return m.decl->special == NodeSpecial::HOOK_RETURN &&
                                                        m.owners.size() == 1 && m.owners[0] == i;
                                             });
            if (!answers)
            {
                Warning(n.id, {}, "never reaches hook.return: the previous handler's answer is used");
            }
        }
        // Exec loops must go through a delay.
        std::vector<std::vector<std::size_t>> next(count);
        for (const Link& l : m_graph.links)
        {
            const Node& a = m_graph.nodes[l.from.node];
            if (a.decl->outputs[l.from.pin].type.IsExec() && !a.decl->latent)
            {
                next[l.from.node].push_back(l.to.node);
            }
        }
        ReportCycles(next, "an exec loop without a delay (it would never end): ");
    }

    void ReportCycles(const std::vector<std::vector<std::size_t>>& next, const std::string& what)
    {
        const std::size_t count = next.size();
        std::vector<int> colour(count, 0); // 0 new, 1 on the stack, 2 done
        std::vector<std::size_t> path;
        std::set<std::size_t> reported;
        std::function<void(std::size_t)> visit = [&](std::size_t n)
        {
            colour[n] = 1;
            path.push_back(n);
            for (std::size_t m : next[n])
            {
                if (colour[m] == 1 && !reported.contains(m))
                {
                    reported.insert(m);
                    std::string loop;
                    const auto start = std::find(path.begin(), path.end(), m);
                    for (auto it = start; it != path.end(); ++it)
                    {
                        loop += m_graph.nodes[*it].id + " -> ";
                    }
                    Error(m_graph.nodes[m].id, {}, what + loop + m_graph.nodes[m].id);
                }
                else if (colour[m] == 0)
                {
                    visit(m);
                }
            }
            path.pop_back();
            colour[n] = 2;
        };
        for (std::size_t i = 0; i < count; ++i)
        {
            if (colour[i] == 0)
            {
                visit(i);
            }
        }
    }

    // A value from a node that runs in a chain may only be used by nodes that
    // run in that chain (an event's values exist only while it runs).
    void CheckOwnership()
    {
        std::set<std::pair<std::size_t, std::size_t>> reported;
        for (const Link& l : m_graph.links)
        {
            const Node& a = m_graph.nodes[l.from.node];
            const Node& b = m_graph.nodes[l.to.node];
            if (!HasExec(a) || a.decl->outputs[l.from.pin].type.IsExec())
            {
                continue;
            }
            for (std::size_t owner : b.owners)
            {
                if (std::find(a.owners.begin(), a.owners.end(), owner) != a.owners.end())
                {
                    continue;
                }
                if (!reported.insert({l.from.node, owner}).second)
                {
                    continue;
                }
                Error(b.id, b.decl->inputs[l.to.pin].name,
                      "uses " + a.id + "." + a.decl->outputs[l.from.pin].name + ", which only exists while " +
                          (a.owners.empty() ? std::string("it runs (and nothing runs it)")
                                            : "'" + m_graph.nodes[a.owners[0]].id + "' runs") +
                          ", but it is also used when '" + m_graph.nodes[owner].id + "' runs");
            }
        }
    }

    void CheckDataCycles()
    {
        std::vector<std::vector<std::size_t>> next(m_graph.nodes.size());
        for (const Link& l : m_graph.links)
        {
            if (!HasExec(m_graph.nodes[l.from.node]) && !HasExec(m_graph.nodes[l.to.node]))
            {
                next[l.from.node].push_back(l.to.node);
            }
        }
        ReportCycles(next, "values that depend on themselves: ");
    }
};

} // namespace

CheckResult CheckGraph(const Json& source, const CheckOptions& options)
{
    return Checker(source, options).Run();
}

CheckResult LoadGraphFile(const std::filesystem::path& file, const CheckOptions& options)
{
    std::string error;
    const auto json = LoadJsonFile(file, &error);
    if (!json)
    {
        CheckResult r;
        r.diagnostics.push_back({Diagnostic::Severity::FAILURE, {}, {}, error});
        return r;
    }
    return CheckGraph(*json, options);
}

} // namespace tg::script
