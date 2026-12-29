#include "script/Graph.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <unordered_map>

namespace tg::script
{

std::string Diagnostic::Text() const
{
    std::string s = severity == Severity::FAILURE ? "error: " : "warning: ";
    if (!import.empty())
    {
        s += FunctionFileName(import) + ": ";
    }
    if (!function.empty())
    {
        s += "function '" + function + "': ";
    }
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

int Graph::FindFunction(std::string_view n) const
{
    for (std::size_t i = 0; i < functions.size(); ++i)
    {
        if (functions[i]->name == n)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::optional<std::string> WhyNotInFunction(const NodeDecl& d, const std::string& callee, bool pure)
{
    if (d.special == NodeSpecial::FUNCTION_ENTRY || d.special == NodeSpecial::FUNCTION_RETURN)
    {
        return std::nullopt;
    }
    if (d.kind == NodeKind::EVENT || d.kind == NodeKind::HOOK)
    {
        return "a function can't handle " + d.type + ": handle it in the script and call the function";
    }
    if (d.special == NodeSpecial::HOOK_RETURN || d.special == NodeSpecial::CALL_PREVIOUS)
    {
        return "a function can't use " + d.type + ": return a value and answer the hook in the script";
    }
    if (d.type == "flow.gate" || d.type == "flow.do_once")
    {
        return "a function can't use " + d.type;
    }
    if (pure && d.kind != NodeKind::PURE_VALUE)
    {
        return "a pure function can only work out values, not run " +
               (d.special == NodeSpecial::FUNCTION_CALL ? "'" + callee + "', which isn't pure" : d.type);
    }
    return std::nullopt;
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

std::string FunctionFileName(std::string_view import)
{
    return std::string(FUNCTION_FOLDER) + std::string(import);
}

ImportLoader ImportsFrom(std::filesystem::path dataDir)
{
    return [dataDir = std::move(dataDir)](const std::string& name, std::string& error) -> std::shared_ptr<const Json>
    {
        auto json = LoadJsonFile(ScriptPath(dataDir, FunctionFileName(name)), &error);
        return json ? std::make_shared<const Json>(std::move(*json)) : nullptr;
    };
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

// The node types a function's signature makes.
void DeclareFunction(Function& f)
{
    PinDecl execIn, execOut;
    execIn.name = "exec";
    execOut.name = "then";
    execIn.type = execOut.type = types::EXEC;
    auto declare = [&](const char* type, std::string title, std::string description, NodeKind kind, NodeSpecial special)
    {
        NodeDecl d;
        d.type = type;
        d.category = "Functions";
        d.title = std::move(title);
        d.description = std::move(description);
        d.kind = f.pure ? NodeKind::PURE_VALUE : kind;
        d.special = special;
        return d;
    };
    f.entry = declare("function.entry", "Entry", "Where " + f.name + " starts, with its inputs.", NodeKind::EVENT,
                      NodeSpecial::FUNCTION_ENTRY);
    f.result = declare("function.return", "Return", "Ends " + f.name + " with its outputs.", NodeKind::ACTION,
                       NodeSpecial::FUNCTION_RETURN);
    f.call = declare("function.call", f.name, f.description, NodeKind::ACTION, NodeSpecial::FUNCTION_CALL);
    if (!f.pure)
    {
        f.entry.outputs.push_back(execOut);
        f.result.inputs.push_back(execIn);
        f.call.inputs.push_back(execIn);
        f.call.outputs.push_back(execOut);
    }
    for (const PinDecl& p : f.inputs)
    {
        f.call.inputs.push_back(p);
        f.entry.outputs.push_back(p);
        f.entry.outputs.back().defaultValue = nullptr;
    }
    for (const PinDecl& p : f.outputs)
    {
        f.result.inputs.push_back(p);
        f.call.outputs.push_back(p);
    }
}

// Checks one graph: a script's, or (with a parent) one of its functions'.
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
            LoadImports();
            if (!CheckSize("nodes", m_opt.limits.nodes) || !CheckSize("links", m_opt.limits.links))
            {
                return {std::move(m_graph), std::move(m_diags)};
            }
            if (!m_graph.library)
            {
                ReadVariables("variables", VariableScope::ROOM);
            }
            ReadSignatures(m_src);
            for (const auto& [name, file] : m_imports)
            {
                m_import = name;
                ReadSignatures(*file);
            }
            m_import.clear();
            m_graph.functions.assign(m_functions.begin(), m_functions.end());
            if (!m_graph.library)
            {
                CheckBody();
            }
            for (std::size_t i = 0; i < m_functions.size(); ++i)
            {
                Checker body(*m_functionSources[i], *this, *m_functions[i]);
                body.RunFunction();
                if (!m_functions[i]->import.empty())
                { // its file's own check gives its warnings
                    std::erase_if(body.m_diags,
                                  [](const Diagnostic& d)
                                  {
                                      return d.severity == Severity::WARNING;
                                  });
                }
                m_diags.insert(m_diags.end(), std::make_move_iterator(body.m_diags.begin()),
                               std::make_move_iterator(body.m_diags.end()));
            }
            CheckCalls();
        }
        return {std::move(m_graph), std::move(m_diags)};
    }

private:
    Checker(const Json& source, const Checker& script, Function& function)
        : m_src(source), m_opt(script.m_opt), m_function(&function), m_functions(script.m_functions)
    {
        m_graph.name = function.name;
        m_graph.description = function.description;
        m_graph.variables = script.m_graph.variables;
        m_unseenVariables = function.import.empty() ? 0 : m_graph.variables.size();
    }

    void RunFunction()
    {
        if (ReadArrays())
        {
            ReadVariables("locals", VariableScope::LOCAL);
            CheckBody();
        }
        m_function->body = std::move(m_graph);
    }

    // The nodes and links, and everything about them.
    void CheckBody()
    {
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
            if (m_function)
            {
                CheckFunctionEnds();
            }
        }
    }

    const Json& m_src;
    const CheckOptions& m_opt;
    Function* m_function = nullptr;                     // whose graph this is, or none: the script's own
    std::vector<std::shared_ptr<Function>> m_functions; // the script's
    std::vector<const Json*> m_functionSources;
    std::vector<std::pair<std::string, std::shared_ptr<const Json>>> m_imports; // the function files taken in
    std::string m_import;                                                       // the one being read, if one is
    std::map<std::string, std::string> m_functionNames; // every function -> the import it came with
    std::size_t m_unseenVariables = 0; // the script's, which an imported function can't use
    Graph m_graph;
    std::vector<Diagnostic> m_diags;
    bool m_structureOk = true;
    std::unordered_map<const Node*, ValueType> m_rejected; // a type offered to a wildcard that can't take it

    void Error(std::string node, std::string pin, std::string message)
    {
        AddProblem(Severity::FAILURE, std::move(node), std::move(pin), std::move(message));
    }
    void Warning(std::string node, std::string pin, std::string message)
    {
        AddProblem(Severity::WARNING, std::move(node), std::move(pin), std::move(message));
    }
    void AddProblem(Severity severity, std::string node, std::string pin, std::string message)
    {
        m_diags.push_back({severity, std::move(node), std::move(pin), std::move(message),
                           m_function ? m_function->name : std::string(), m_function ? m_function->import : m_import});
    }

    // The variable a node of this graph means by a name, or -1.
    int VariableNamed(const std::string& name) const
    {
        for (std::size_t i = m_unseenVariables; i < m_graph.variables.size(); ++i)
        {
            if (m_graph.variables[i].name == name)
            {
                return static_cast<int>(i);
            }
        }
        return -1;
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
        if (const auto l = m_src.find("library"); l != m_src.end())
        {
            if (!l->is_boolean())
            {
                Error({}, {}, "\"library\" must be true or false");
                return false;
            }
            m_graph.library = l->get<bool>();
        }
        if (m_graph.library)
        {
            if (const auto problem = WhyNotLibrary(m_src))
            {
                Error({}, {}, *problem);
                return false;
            }
            if (!m_src.contains("functions") || m_src["functions"].empty())
            {
                Warning({}, {}, "a function file with no functions");
            }
        }
        else if (!ReadArrays() || !OptionalArray("variables") || !OptionalArray("functions") ||
                 !OptionalArray("imports"))
        {
            return false;
        }
        for (auto it = m_src.begin(); it != m_src.end(); ++it)
        {
            static const std::set<std::string> known{"format",    "name",  "description", "variables", "functions",
                                                     "nodes",     "links", "imports",     "library"};
            if (!known.contains(it.key()))
            {
                m_graph.extra[it.key()] = it.value();
            }
        }
        return true;
    }

    // Why a file marked "library" can't be a function file, if it can't.
    static std::optional<std::string> WhyNotLibrary(const Json& j)
    {
        for (const char* key : {"variables", "nodes", "links", "imports"})
        {
            if (const auto it = j.find(key); it != j.end() && !(it->is_array() && it->empty()))
            {
                return std::string("a function file has functions only, no \"") + key + "\"";
            }
        }
        if (const auto f = j.find("functions"); f != j.end() && !f->is_array())
        {
            return "\"functions\" must be an array";
        }
        return std::nullopt;
    }

    // Reads the function files the script takes in.
    void LoadImports()
    {
        const auto it = m_src.find("imports");
        if (it == m_src.end())
        {
            return;
        }
        if (it->size() > m_opt.limits.imports)
        {
            Error({}, {}, "more than " + std::to_string(m_opt.limits.imports) + " imports");
            return;
        }
        for (const Json& i : *it)
        {
            const std::string name = i.is_string() ? i.get<std::string>() : std::string();
            if (!IsValidScriptName(name))
            {
                Error({}, {},
                      "each import is the name of a file in scripts/functions/, without .json, not " +
                          i.dump(-1, ' ', false, Json::error_handler_t::replace));
                continue;
            }
            if (std::find(m_graph.imports.begin(), m_graph.imports.end(), name) != m_graph.imports.end())
            {
                Error({}, {}, "imports '" + name + "' twice");
                continue;
            }
            m_graph.imports.push_back(name);
            std::string error = "function files can't be read here";
            const auto file = m_opt.imports ? m_opt.imports(name, error) : nullptr;
            if (!file)
            {
                Error({}, {}, "can't import '" + name + "': " + error);
                continue;
            }
            m_import = name; // problems from here on are in the file
            if (!file->is_object() || !file->contains("format") || (*file)["format"] != SCRIPT_FORMAT)
            {
                Error({}, {}, "\"format\" must be " + std::to_string(SCRIPT_FORMAT));
            }
            else if (!file->contains("library") || (*file)["library"] != true)
            {
                Error({}, {}, "not a function file: it needs \"library\": true");
            }
            else if (const auto problem = WhyNotLibrary(*file))
            {
                Error({}, {}, *problem);
            }
            else
            {
                m_imports.emplace_back(name, file);
            }
            m_import.clear();
        }
    }

    // "nodes" and "links", which every graph has.
    bool ReadArrays()
    {
        for (const char* key : {"nodes", "links"})
        {
            const auto it = m_src.find(key);
            if (it == m_src.end() || !it->is_array())
            {
                Error({}, {}, std::string("\"") + key + "\" must be an array");
                return false;
            }
        }
        return true;
    }

    bool OptionalArray(const char* key)
    {
        if (const auto v = m_src.find(key); v != m_src.end() && !v->is_array())
        {
            Error({}, {}, std::string("\"") + key + "\" must be an array");
            return false;
        }
        return true;
    }

    // The limit on nodes or links, over the script's graph, its functions' and those it imports.
    bool CheckSize(const char* key, std::size_t limit)
    {
        std::size_t total = m_graph.library ? 0 : m_src[key].size();
        const auto count = [&](const Json& file)
        {
            const auto functions = file.find("functions");
            if (functions == file.end())
            {
                return;
            }
            for (const Json& f : *functions)
            {
                if (f.is_object() && f.contains(key) && f[key].is_array())
                {
                    total += f[key].size();
                }
            }
        };
        count(m_src);
        for (const auto& [name, file] : m_imports)
        {
            count(*file);
        }
        if (total > limit)
        {
            Error({}, {}, "more than " + std::to_string(limit) + " " + key);
            return false;
        }
        return true;
    }

    // --- Functions ----------------------------------------------------------

    void ReadSignatures(const Json& file)
    {
        const auto it = file.find("functions");
        if (it == file.end())
        {
            return;
        }
        if (it->size() + m_functions.size() > m_opt.limits.functions)
        {
            Error({}, {}, "more than " + std::to_string(m_opt.limits.functions) + " functions");
            return;
        }
        for (const Json& j : *it)
        {
            if (!j.is_object())
            {
                Error({}, {}, "each function is an object");
                continue;
            }
            auto f = std::make_shared<Function>();
            f->name = JsonGetOr<std::string>(j, "name", "");
            if (!ValidId(f->name, m_opt.limits.idLength))
            {
                Error({}, {}, "function name '" + f->name + "' must be letters, digits, '_' or '-'");
                continue;
            }
            f->import = m_import;
            if (const auto [same, added] = m_functionNames.emplace(f->name, m_import); !added)
            {
                Error({}, {},
                      "function '" + f->name + "': " +
                          (same->second == m_import ? "declared twice"
                           : same->second.empty()   ? "the script has a function with this name"
                                                    : FunctionFileName(same->second) + " has one with this name too"));
                continue;
            }
            m_function = f.get(); // problems from here on are this function's
            if (const auto d = j.find("description"); d != j.end())
            {
                if (!d->is_string() || d->get_ref<const std::string&>().size() > m_opt.limits.descriptionLength)
                {
                    Error({}, {},
                          "\"description\" must be a string of at most " +
                              std::to_string(m_opt.limits.descriptionLength) + " bytes");
                }
                else
                {
                    f->description = d->get<std::string>();
                }
            }
            if (const auto p = j.find("pure"); p != j.end())
            {
                if (p->is_boolean())
                {
                    f->pure = p->get<bool>();
                }
                else
                {
                    Error({}, {}, "\"pure\" must be true or false");
                }
            }
            f->inputs = ReadFunctionPins(j, "inputs", true);
            f->outputs = ReadFunctionPins(j, "outputs", false);
            if (f->pure && f->outputs.empty())
            {
                Error({}, {}, "a pure function needs an output");
            }
            for (auto field = j.begin(); field != j.end(); ++field)
            {
                static const std::set<std::string> known{"name",   "description", "pure",  "inputs",
                                                         "outputs", "locals",      "nodes", "links"};
                if (!known.contains(field.key()))
                {
                    f->extra[field.key()] = field.value();
                }
            }
            m_function = nullptr;
            DeclareFunction(*f);
            m_functions.push_back(std::move(f));
            m_functionSources.push_back(&j);
        }
    }

    std::vector<PinDecl> ReadFunctionPins(const Json& function, const char* key, bool input)
    {
        std::vector<PinDecl> pins;
        const auto it = function.find(key);
        if (it == function.end())
        {
            return pins;
        }
        if (!it->is_array())
        {
            Error({}, {}, std::string("\"") + key + "\" must be an array");
            return pins;
        }
        if (it->size() > m_opt.limits.functionPins)
        {
            Error({}, {}, "more than " + std::to_string(m_opt.limits.functionPins) + " " + key);
            return pins;
        }
        const std::string kind = input ? "input" : "output";
        for (const Json& j : *it)
        {
            if (!j.is_object())
            {
                Error({}, {}, "each " + kind + " is an object");
                continue;
            }
            PinDecl pin;
            pin.name = JsonGetOr<std::string>(j, "name", "");
            const std::string where = kind + " '" + pin.name + "': ";
            if (!ValidId(pin.name, m_opt.limits.idLength))
            {
                Error({}, {}, kind + " name '" + pin.name + "' must be letters, digits, '_' or '-'");
                continue;
            }
            if (pin.name == "exec" || pin.name == "then")
            {
                Error({}, {}, where + "the name is taken by the exec pin");
                continue;
            }
            if (std::any_of(pins.begin(), pins.end(),
                            [&](const PinDecl& p)
                            {
                                return p.name == pin.name;
                            }))
            {
                Error({}, {}, where + "declared twice");
                continue;
            }
            const std::string typeName = JsonGetOr<std::string>(j, "type", "");
            const auto type = ParseType(typeName);
            if (!type || type->IsExec())
            {
                Error({}, {}, where + "unknown type '" + typeName + "'");
                continue;
            }
            pin.type = *type;
            pin.description = JsonGetOr<std::string>(j, "description", "");
            if (const auto d = j.find("default"); d != j.end())
            {
                if (!input)
                {
                    Error({}, {}, where + "outputs have no default");
                }
                else if (const auto problem = CheckLiteral(pin.type, *d))
                {
                    Error({}, {}, where + "default: " + *problem);
                }
                else if (pin.type.base == BaseType::ENTITY && m_opt.entityExists &&
                         !m_opt.entityExists(*Guid::Parse(d->get<std::string>())))
                {
                    Error({}, {}, where + "default: no entity " + d->get<std::string>() + " in the map");
                }
                else
                {
                    pin.defaultValue = *d;
                }
            }
            pins.push_back(std::move(pin));
        }
        return pins;
    }

    // The declaration of a node that belongs to functions; none if it can't be used (reported).
    const NodeDecl* FunctionNode(Node& node, const Json& n)
    {
        if (node.type != "function.call")
        {
            if (!m_function)
            {
                Error(node.id, {}, node.type + " belongs in a function");
                return nullptr;
            }
            return node.type == "function.entry" ? &m_function->entry : &m_function->result;
        }
        const auto it = n.find("settings");
        if (it == n.end() || !it->is_object() || !it->contains("function") || !(*it)["function"].is_string())
        {
            Error(node.id, {}, "needs \"settings\": { \"function\": \"<name>\" }");
            return nullptr;
        }
        node.function = (*it)["function"].get<std::string>();
        for (const auto& f : m_functions)
        {
            // An imported function sees only its own file's.
            if (f->name == node.function &&
                (!m_function || m_function->import.empty() || m_function->import == f->import))
            {
                return &f->call;
            }
        }
        Error(node.id, {},
              "no function named '" + node.function + "'" +
                  (m_function && !m_function->import.empty() ? " in its file" : ""));
        return nullptr;
    }

    // One entry; a return where one is needed.
    void CheckFunctionEnds()
    {
        std::size_t entries = 0, returns = 0, reached = 0;
        for (const Node& n : m_graph.nodes)
        {
            if (n.decl->special == NodeSpecial::FUNCTION_ENTRY && ++entries > 1)
            {
                Error(n.id, {}, "a function has one function.entry");
            }
            if (n.decl->special == NodeSpecial::FUNCTION_RETURN)
            {
                if (++returns > 1 && m_function->pure)
                {
                    Error(n.id, {}, "a pure function has one function.return");
                }
                reached += n.owners.empty() ? 0 : 1;
            }
        }
        if (m_function->pure)
        {
            if (returns == 0)
            {
                Error({}, {}, "needs a function.return");
            }
            return;
        }
        if (entries == 0)
        {
            Error({}, {}, "needs a function.entry");
        }
        else if (reached == 0 && !m_function->outputs.empty())
        {
            Warning({}, {}, "never reaches function.return: its outputs are always zero or none");
        }
    }

    // Functions that call themselves, and functions nothing calls.
    void CheckCalls()
    {
        const std::size_t count = m_functions.size();
        std::vector<std::set<std::size_t>> calls(count);
        std::vector<bool> used(count, false);
        std::set<std::string> usedImports; // by the script itself
        auto read = [&](const Graph& g, std::set<std::size_t>* into, const std::string& from)
        {
            for (const Node& n : g.nodes)
            {
                if (n.decl->special != NodeSpecial::FUNCTION_CALL)
                {
                    continue;
                }
                const auto f = static_cast<std::size_t>(m_graph.FindFunction(n.function));
                used[f] = true;
                if (from.empty())
                {
                    usedImports.insert(m_functions[f]->import);
                }
                if (into)
                {
                    into->insert(f);
                }
            }
        };
        read(m_graph, nullptr, {});
        for (std::size_t i = 0; i < count; ++i)
        {
            read(m_functions[i]->body, &calls[i], m_functions[i]->import);
        }
        std::vector<int> colour(count, 0); // 0 new, 1 on the path, 2 done
        std::vector<std::size_t> path;
        std::function<void(std::size_t)> visit = [&](std::size_t f)
        {
            colour[f] = 1;
            path.push_back(f);
            for (const std::size_t next : calls[f])
            {
                if (colour[next] == 1)
                {
                    std::string loop;
                    for (auto it = std::find(path.begin(), path.end(), next); it != path.end(); ++it)
                    {
                        loop += m_functions[*it]->name + " -> ";
                    }
                    m_function = m_functions[next].get();
                    Error({}, {}, "calls itself: " + loop + m_functions[next]->name);
                    m_function = nullptr;
                }
                else if (colour[next] == 0)
                {
                    visit(next);
                }
            }
            path.pop_back();
            colour[f] = 2;
        };
        for (std::size_t i = 0; i < count; ++i)
        {
            if (colour[i] == 0)
            {
                visit(i);
            }
            if (!used[i] && !m_graph.library && m_functions[i]->import.empty())
            {
                m_function = m_functions[i].get();
                Warning({}, {}, "nothing calls this function");
                m_function = nullptr;
            }
        }
        for (const auto& [name, file] : m_imports)
        {
            if (!usedImports.contains(name))
            {
                Warning({}, {}, "imports '" + name + "' but calls none of its functions");
            }
        }
    }

    // The script's variables, or (scope LOCAL) a function's locals.
    void ReadVariables(const char* key, VariableScope defaultScope)
    {
        const bool local = defaultScope == VariableScope::LOCAL;
        const auto it = m_src.find(key);
        if (it == m_src.end())
        {
            return;
        }
        if (!it->is_array())
        {
            Error({}, {}, std::string("\"") + key + "\" must be an array");
            return;
        }
        if (it->size() > m_opt.limits.variables)
        {
            Error({}, {}, "more than " + std::to_string(m_opt.limits.variables) + " " + key);
            return;
        }
        for (const Json& v : *it)
        {
            if (!v.is_object())
            {
                Error({}, {}, local ? "each local is an object" : "each variable is an object");
                continue;
            }
            Variable var;
            var.name = JsonGetOr<std::string>(v, "name", "");
            const std::string where = (local ? "local '" : "variable '") + var.name + "': ";
            if (!ValidId(var.name, m_opt.limits.idLength))
            {
                Error({}, {}, "variable name '" + var.name + "' must be letters, digits, '_' or '-'");
                continue;
            }
            if (const int same = VariableNamed(var.name); same >= 0)
            {
                Error({}, {},
                      where + (local && m_graph.variables[static_cast<std::size_t>(same)].scope != VariableScope::LOCAL
                                   ? "the script has a variable with this name"
                                   : "declared twice"));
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
            if (local)
            {
                var.scope = VariableScope::LOCAL;
                if (v.contains("scope"))
                {
                    Error({}, {}, where + "a local has no scope");
                    continue;
                }
            }
            else if (scope == "room")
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
            if (node.type == "function.call" || node.type == "function.entry" || node.type == "function.return")
            {
                node.decl = FunctionNode(node, n);
            }
            else
            {
                node.decl = FindNode(node.type);
                if (!node.decl)
                {
                    Error(node.id, {}, "unknown node type '" + node.type + "'");
                }
            }
            if (!node.decl)
            {
                m_structureOk = false;
                continue;
            }
            if (m_function)
            {
                if (const auto problem = WhyNotInFunction(*node.decl, node.function, m_function->pure))
                {
                    Error(node.id, {}, *problem);
                    m_structureOk = false;
                }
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
        if (node.decl->special == NodeSpecial::FUNCTION_CALL)
        {
            return; // read already (FunctionNode)
        }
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
        node.variableIndex = VariableNamed(node.variable);
        if (node.variableIndex < 0)
        {
            Error(node.id, {},
                  "no variable named '" + node.variable + "'" +
                      (m_function && !m_function->import.empty()
                           ? " (a shared function has only its own locals)"
                           : ""));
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
                        Error(n.id, "tank", "'" + n.variable + (m_graph.variables[static_cast<std::size_t>(n.variableIndex)].scope == VariableScope::LOCAL
                                   ? "' is a local: it has no tank"
                                   : "' is a room variable: it has no tank"));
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
                    Warning(n.id, {},
                            m_function ? std::string("the function does nothing: nothing is connected to its entry")
                                       : "nothing is connected to this " + std::string(KindName(n.decl->kind)));
                }
                if (n.decl->kind == NodeKind::HOOK && !hooks.insert(n.type).second)
                {
                    Error(n.id, {}, "a script handles " + n.type + " once");
                }
                continue;
            }
            if (HasExec(n) && n.owners.empty())
            {
                Warning(n.id, {}, m_function ? "nothing in the function runs this node" : "no event runs this node");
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
