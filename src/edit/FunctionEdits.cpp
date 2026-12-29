#include "edit/FunctionEdits.h"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <tuple>

namespace tg::edit
{

namespace
{

constexpr const char* CALL = "function.call";
constexpr const char* ENTRY = "function.entry";
constexpr const char* RESULT = "function.return";

GraphEdits Fail(std::string why)
{
    GraphEdits out;
    out.error = std::move(why);
    return out;
}

ExtractedFunction NotExtracted(std::string why)
{
    ExtractedFunction out;
    out.edits = Fail(std::move(why));
    return out;
}

std::string Str(const DocJson& j, const char* key)
{
    return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

bool HasArray(const DocJson& j, const char* key)
{
    return j.is_object() && j.contains(key) && j[key].is_array();
}

Json Plain(const DocJson& j)
{
    return Json::parse(j.dump());
}

// The edits that turn one object into another, a key at a time.
void DiffObject(std::vector<DocEdit>& edits, const std::string& path, const DocJson& before, const DocJson& after)
{
    for (auto it = before.begin(); it != before.end(); ++it)
    {
        if (!after.contains(it.key()))
        {
            edits.push_back(DocEdit::Remove(DocPointer(path + "/" + it.key())));
        }
    }
    for (auto it = after.begin(); it != after.end(); ++it)
    {
        if (!before.contains(it.key()) || before[it.key()] != it.value())
        {
            edits.push_back(DocEdit::Set(DocPointer(path + "/" + it.key()), it.value()));
        }
    }
}

// The edits that make a changed copy of the script of the document. These
// edits touch many places at once: they are made on a copy, then compared.
GraphEdits Changes(const MapDocument& doc, const DocJson& after)
{
    const DocJson& before = doc.GetJson();
    GraphEdits out;
    if (HasArray(before, "functions") && HasArray(after, "functions") &&
        before["functions"].size() == after["functions"].size())
    {
        for (std::size_t i = 0; i < after["functions"].size(); ++i)
        {
            if (before["functions"][i].is_object() && after["functions"][i].is_object())
            {
                DiffObject(out.edits, "/functions/" + std::to_string(i), before["functions"][i],
                           after["functions"][i]);
            }
        }
        DocJson rest = after;
        rest["functions"] = before["functions"];
        DiffObject(out.edits, "", before, rest);
    }
    else
    {
        DiffObject(out.edits, "", before, after);
    }
    if (out.edits.empty())
    {
        out.error = "nothing to change";
    }
    return out;
}

// Every graph of a script: its own (named ""), then its functions'.
void EachGraph(DocJson& script, const std::function<void(DocJson&, const std::string&)>& visit)
{
    visit(script, {});
    if (HasArray(script, "functions"))
    {
        for (DocJson& f : script["functions"])
        {
            if (f.is_object())
            {
                visit(f, Str(f, "name"));
            }
        }
    }
}

DocJson* FunctionIn(DocJson& script, const MapDocument& doc, const std::string& name)
{
    const auto i = FindGraphFunction(doc, name);
    return i ? &script["functions"][*i] : nullptr;
}

// Renames a node's pin where links and values name it, or (no new name) removes those.
void ChangePin(DocJson& graph, const std::string& node, const std::string& pin, bool input,
               const std::optional<std::string>& newName)
{
    const std::string text = node + "." + pin;
    const char* end = input ? "to" : "from";
    if (HasArray(graph, "links"))
    {
        DocJson kept = DocJson::array();
        for (DocJson& l : graph["links"])
        {
            if (Str(l, end) == text)
            {
                if (!newName)
                {
                    continue;
                }
                l[end] = node + "." + *newName;
            }
            kept.push_back(std::move(l));
        }
        graph["links"] = std::move(kept);
    }
    if (!input || !HasArray(graph, "nodes"))
    {
        return;
    }
    for (DocJson& n : graph["nodes"])
    {
        if (Str(n, "id") != node || !n.contains("inputs") || !n["inputs"].is_object() || !n["inputs"].contains(pin))
        {
            continue;
        }
        DocJson inputs = DocJson::object();
        for (auto it = n["inputs"].begin(); it != n["inputs"].end(); ++it)
        {
            if (it.key() != pin)
            {
                inputs[it.key()] = it.value();
            }
            else if (newName)
            {
                inputs[*newName] = it.value();
            }
        }
        n["inputs"] = std::move(inputs);
    }
}

// Visits every place a function's pin shows: (graph, node id, whether it is an input there).
void EachPinPlace(DocJson& script, const std::string& function, FunctionSide side,
                  const std::function<void(DocJson&, const std::string&, bool)>& visit)
{
    EachGraph(script,
              [&](DocJson& graph, const std::string& name)
              {
                  if (!HasArray(graph, "nodes"))
                  {
                      return;
                  }
                  std::vector<std::pair<std::string, bool>> places;
                  for (const DocJson& n : graph["nodes"])
                  {
                      if (CalledFunction(n) == function)
                      {
                          places.emplace_back(Str(n, "id"), side == FunctionSide::INPUTS);
                      }
                      else if (name == function && Str(n, "type") == (side == FunctionSide::INPUTS ? ENTRY : RESULT))
                      {
                          places.emplace_back(Str(n, "id"), side == FunctionSide::OUTPUTS);
                      }
                  }
                  for (const auto& [node, input] : places)
                  {
                      visit(graph, node, input);
                  }
              });
}

const char* KeyOf(FunctionSide side)
{
    return side == FunctionSide::INPUTS ? "inputs" : "outputs";
}

// A changed copy of the script, and the function and pin in it an edit is about.
struct PinEdit
{
    DocJson script;
    DocJson* function = nullptr;
    DocJson* pin = nullptr;
    std::string name;
    std::string error;
};

PinEdit EditPin(const MapDocument& doc, const std::string& function, FunctionSide side, std::size_t index)
{
    PinEdit e;
    e.script = doc.GetJson();
    e.function = FunctionIn(e.script, doc, function);
    if (!e.function)
    {
        e.error = "no function '" + function + "'";
    }
    else if (!HasArray(*e.function, KeyOf(side)) || index >= (*e.function)[KeyOf(side)].size() ||
             !(*e.function)[KeyOf(side)][index].is_object())
    {
        e.error = "no such pin";
    }
    else
    {
        e.pin = &(*e.function)[KeyOf(side)][index];
        e.name = Str(*e.pin, "name");
    }
    return e;
}

// Why a pin can't have this name, if it can't.
std::optional<std::string> BadPinName(const DocJson& function, FunctionSide side, const std::string& name)
{
    if (!IsValidNodeId(name))
    {
        return "a name is letters, digits, _ and -";
    }
    if (name == "exec" || name == "then")
    {
        return "'" + name + "' is the exec pin's name";
    }
    if (HasArray(function, KeyOf(side)))
    {
        for (const DocJson& p : function[KeyOf(side)])
        {
            if (Str(p, "name") == name)
            {
                return "there is already '" + name + "'";
            }
        }
    }
    return std::nullopt;
}

// Whether a function the script can call has this name: its own or an imported one.
bool FunctionNamed(const MapDocument& doc, const std::string& name)
{
    return FindGraphFunction(doc, name) || GraphDecls(doc).Find(name);
}

std::set<std::string> ErrorTexts(const script::CheckResult& r)
{
    std::set<std::string> out;
    for (const script::Diagnostic& d : r.diagnostics)
    {
        if (d.severity == script::Diagnostic::Severity::FAILURE)
        {
            out.insert(d.Text().substr(std::string("error: ").size()));
        }
    }
    return out;
}

// The first error the edited script has that the script hadn't.
std::optional<std::string> NewError(const MapDocument& doc, const std::vector<DocEdit>& edits,
                                    const script::CheckOptions& options = {})
{
    MapDocument trial = doc;
    if (!trial.Apply("", edits))
    {
        return "it doesn't fit the script";
    }
    const auto before = ErrorTexts(CheckGraphDocument(doc));
    for (const std::string& e : ErrorTexts(CheckGraphDocument(trial, options)))
    {
        if (!before.count(e))
        {
            return e;
        }
    }
    return std::nullopt;
}

std::string Unused(const std::set<std::string>& used, const std::string& base)
{
    if (!used.count(base))
    {
        return base;
    }
    for (int i = 2;; ++i)
    {
        std::string name = base + "_" + std::to_string(i);
        if (!used.count(name))
        {
            return name;
        }
    }
}

} // namespace

GraphEdits AddImport(const MapDocument& doc, const std::string& import)
{
    if (!script::IsValidScriptName(import))
    {
        return Fail("'" + import + "' is not the name of a function file");
    }
    if (IsFunctionFile(doc.GetJson()))
    {
        return Fail("a function file can't import others");
    }
    const std::vector<std::string> now = GraphImports(doc.GetJson());
    if (std::find(now.begin(), now.end(), import) != now.end())
    {
        return Fail("the script imports '" + import + "' already");
    }
    GraphEdits out;
    if (HasArray(doc.GetJson(), "imports"))
    {
        out.edits.push_back(DocEdit::Insert(DocPointer("/imports/-"), import));
    }
    else
    {
        out.edits.push_back(DocEdit::Set(DocPointer("/imports"), DocJson::array({import})));
    }
    if (const auto why = NewError(doc, out.edits))
    {
        return Fail(*why);
    }
    return out;
}

GraphEdits RemoveImport(const MapDocument& doc, const std::string& import)
{
    if (!HasArray(doc.GetJson(), "imports"))
    {
        return Fail("the script imports nothing");
    }
    const GraphDecls types(doc);
    for (const auto& f : types.Functions())
    {
        if (f->import == import)
        {
            if (const auto calls = FunctionCalls(doc, f->name); !calls.empty())
            {
                const auto& [in, node] = calls.front();
                return Fail("its function '" + f->name + "' is still called by '" + node + "'" +
                            (in.empty() ? "" : " in " + in) + ": delete that first");
            }
        }
    }
    const DocJson& list = doc.GetJson()["imports"];
    for (std::size_t i = 0; i < list.size(); ++i)
    {
        if (list[i] == import)
        {
            GraphEdits out;
            out.edits.push_back(DocEdit::Remove(
                DocPointer(list.size() == 1 ? std::string("/imports") : "/imports/" + std::to_string(i))));
            return out;
        }
    }
    return Fail("the script doesn't import '" + import + "'");
}

SharedFunction ShareFunction(const MapDocument& doc, const std::string& name, const std::string& import)
{
    SharedFunction out;
    const auto fail = [&](std::string why)
    {
        out = {};
        out.edits = Fail(std::move(why));
        return out;
    };
    if (IsFunctionFile(doc.GetJson()))
    {
        return fail("it is in a shared file already");
    }
    if (!script::IsValidScriptName(import))
    {
        return fail("a file's name is letters, digits, _ and -");
    }
    if (!FindGraphFunction(doc, name))
    {
        return fail("no function '" + name + "'");
    }
    // It, and what it calls.
    std::set<std::string> moving{name};
    std::vector<std::string> todo{name};
    while (!todo.empty())
    {
        const std::string at = todo.back();
        todo.pop_back();
        const DocJson& f = GraphRef(doc, at).Json();
        std::set<std::string> locals;
        if (HasArray(f, "locals"))
        {
            for (const DocJson& v : f["locals"])
            {
                locals.insert(Str(v, "name"));
            }
        }
        for (const DocJson& n : GraphNodes(GraphRef(doc, at)))
        {
            if (const std::string type = Str(n, "type"); type == "var.get" || type == "var.set")
            {
                const std::string v = n.contains("settings") ? Str(n["settings"], "variable") : std::string();
                if (!locals.count(v))
                {
                    return fail("'" + at + "' uses the script's variable '" + v +
                                "', which a shared function can't: make it an input");
                }
            }
            const std::string callee = CalledFunction(n);
            if (callee.empty())
            {
                continue;
            }
            if (!FindGraphFunction(doc, callee))
            {
                return fail("'" + at + "' calls '" + callee +
                            "', which is not in this script: a shared function calls only those of its own file");
            }
            if (moving.insert(callee).second)
            {
                todo.push_back(callee);
            }
        }
    }
    out.file = BlankFunctionFile(name);
    DocJson after = doc.GetJson();
    DocJson kept = DocJson::array();
    for (const DocJson& f : doc.GetJson()["functions"])
    {
        const bool goes = moving.count(Str(f, "name")) > 0;
        (goes ? out.file["functions"] : kept).push_back(f);
        if (goes)
        {
            out.moved.push_back(Str(f, "name"));
        }
    }
    if (kept.empty())
    {
        after.erase("functions");
    }
    else
    {
        after["functions"] = std::move(kept);
    }
    if (!HasArray(after, "imports"))
    {
        after["imports"] = DocJson::array();
    }
    after["imports"].push_back(import);
    GraphEdits edits = Changes(doc, after);
    // Checked with the new file as if it were written.
    script::CheckOptions options;
    options.imports = [&, file = std::make_shared<const Json>(Plain(out.file))](const std::string& wanted,
                                                                               std::string& error)
    {
        if (wanted == import)
        {
            return file;
        }
        return doc.GetImportLoader() ? doc.GetImportLoader()(wanted, error) : nullptr;
    };
    if (const auto why = NewError(doc, edits.edits, options))
    {
        return fail(*why);
    }
    out.edits = std::move(edits);
    return out;
}

std::string NewFunctionName(const MapDocument& doc, const std::string& base)
{
    std::set<std::string> used;
    if (HasArray(doc.GetJson(), "functions"))
    {
        for (const DocJson& f : doc.GetJson()["functions"])
        {
            used.insert(Str(f, "name"));
        }
    }
    const GraphDecls types(doc);
    for (const auto& f : types.Functions())
    {
        used.insert(f->name);
    }
    return Unused(used, base);
}

std::vector<std::pair<std::string, std::string>> FunctionCalls(const MapDocument& doc, const std::string& name)
{
    std::vector<std::pair<std::string, std::string>> out;
    const auto look = [&](const std::string& function)
    {
        for (const DocJson& n : GraphNodes(GraphRef(doc, function)))
        {
            if (!name.empty() && CalledFunction(n) == name)
            {
                out.emplace_back(function, Str(n, "id"));
            }
        }
    };
    look({});
    if (HasArray(doc.GetJson(), "functions"))
    {
        for (const DocJson& f : doc.GetJson()["functions"])
        {
            if (const std::string in = Str(f, "name"); !in.empty())
            {
                look(in);
            }
        }
    }
    return out;
}

GraphEdits AddFunction(const MapDocument& doc, const std::string& name, bool pure)
{
    if (!IsValidNodeId(name))
    {
        return Fail("a function's name is letters, digits, _ and -");
    }
    if (FunctionNamed(doc, name))
    {
        return Fail("there is already a function '" + name + "'");
    }
    DocJson f = DocJson::object();
    f["name"] = name;
    if (pure)
    {
        f["pure"] = true;
    }
    f["inputs"] = DocJson::array();
    f["outputs"] = DocJson::array();
    if (pure)
    {
        f["outputs"].push_back({{"name", "result"}, {"type", "int"}});
    }
    f["nodes"] = DocJson::array({{{"id", "in"}, {"type", ENTRY}, {"position", PositionJson({0, 0})}},
                                 {{"id", "out"}, {"type", RESULT}, {"position", PositionJson({480, 0})}}});
    f["links"] = DocJson::array();
    if (pure)
    {
        f["nodes"][1]["inputs"] = DocJson{{"result", 0}}; // until something is linked to it
    }
    else
    {
        f["links"].push_back({{"from", "in.then"}, {"to", "out.exec"}});
    }
    GraphEdits out;
    if (HasArray(doc.GetJson(), "functions"))
    {
        out.edits.push_back(DocEdit::Insert(DocPointer("/functions/-"), std::move(f)));
    }
    else
    {
        out.edits.push_back(DocEdit::Set(DocPointer("/functions"), DocJson::array({std::move(f)})));
    }
    return out;
}

GraphEdits RemoveFunction(const MapDocument& doc, const std::string& name)
{
    const auto i = FindGraphFunction(doc, name);
    if (!i)
    {
        return Fail("no function '" + name + "'");
    }
    std::size_t calls = 0;
    std::string where;
    for (const auto& [in, node] : FunctionCalls(doc, name))
    {
        if (in != name)
        {
            ++calls;
            where = "'" + node + "'" + (in.empty() ? "" : " in " + in);
        }
    }
    if (calls)
    {
        return Fail("the function '" + name + "' is still called " +
                    (calls == 1 ? "by " + where : std::to_string(calls) + " times") + ": delete that first");
    }
    GraphEdits out;
    if (doc.GetJson()["functions"].size() == 1)
    {
        out.edits.push_back(DocEdit::Remove(DocPointer("/functions")));
    }
    else
    {
        out.edits.push_back(DocEdit::Remove(DocPointer("/functions/" + std::to_string(*i))));
    }
    return out;
}

GraphEdits RenameFunction(const MapDocument& doc, const std::string& name, const std::string& newName)
{
    if (name == newName)
    {
        return Fail("nothing to change");
    }
    if (!IsValidNodeId(newName))
    {
        return Fail("a function's name is letters, digits, _ and -");
    }
    if (FunctionNamed(doc, newName))
    {
        return Fail("there is already a function '" + newName + "'");
    }
    DocJson script = doc.GetJson();
    DocJson* f = FunctionIn(script, doc, name);
    if (!f)
    {
        return Fail("no function '" + name + "'");
    }
    (*f)["name"] = newName;
    EachGraph(script,
              [&](DocJson& graph, const std::string&)
              {
                  if (HasArray(graph, "nodes"))
                  {
                      for (DocJson& n : graph["nodes"])
                      {
                          if (CalledFunction(n) == name)
                          {
                              n["settings"]["function"] = newName;
                          }
                      }
                  }
              });
    return Changes(doc, script);
}

GraphEdits SetFunctionPure(const MapDocument& doc, const std::string& name, bool pure)
{
    DocJson script = doc.GetJson();
    DocJson* f = FunctionIn(script, doc, name);
    if (!f)
    {
        return Fail("no function '" + name + "'");
    }
    const GraphDecls types(doc);
    const script::Function* declared = types.Find(name);
    if (!declared || declared->pure == pure)
    {
        return Fail("nothing to change");
    }
    std::string entry, result;
    std::size_t results = 0;
    for (const DocJson& n : GraphNodes(GraphRef(doc, name)))
    {
        const std::string type = Str(n, "type");
        entry = type == ENTRY ? Str(n, "id") : entry;
        result = type == RESULT ? Str(n, "id") : result;
        results += type == RESULT ? 1 : 0;
        const script::NodeDecl* d = types.Of(n, name);
        if (const auto why = d && pure ? script::WhyNotInFunction(*d, CalledFunction(n), true) : std::nullopt)
        {
            return Fail("'" + Str(n, "id") + "': " + *why);
        }
    }
    if (pure && results > 1)
    {
        return Fail("a pure function has one Return: this has " + std::to_string(results));
    }
    if (pure && declared->outputs.empty())
    {
        return Fail("a pure function needs an output: add one first");
    }
    if (!pure)
    {
        for (const auto& [in, node] : FunctionCalls(doc, name))
        {
            if (const script::Function* caller = types.Find(in); caller && caller->pure)
            {
                return Fail("the pure function '" + in + "' calls it");
            }
        }
        (*f).erase("pure");
        if (!entry.empty() && !result.empty() && HasArray(*f, "links"))
        {
            (*f)["links"].push_back({{"from", entry + ".then"}, {"to", result + ".exec"}});
        }
        return Changes(doc, script);
    }
    // The exec pins go, and what is linked to them.
    (*f)["pure"] = true;
    EachPinPlace(script, name, FunctionSide::INPUTS,
                 [&](DocJson& graph, const std::string& node, bool input)
                 {
                     ChangePin(graph, node, input ? "exec" : "then", input, std::nullopt);
                 });
    EachPinPlace(script, name, FunctionSide::OUTPUTS,
                 [&](DocJson& graph, const std::string& node, bool input)
                 {
                     ChangePin(graph, node, input ? "exec" : "then", input, std::nullopt);
                 });
    return Changes(doc, script);
}

GraphEdits AddFunctionPin(const MapDocument& doc, const std::string& function, FunctionSide side)
{
    const auto i = FindGraphFunction(doc, function);
    if (!i)
    {
        return Fail("no function '" + function + "'");
    }
    const DocJson& f = doc.GetJson()["functions"][*i];
    const std::string path = "/functions/" + std::to_string(*i) + "/" + KeyOf(side);
    std::set<std::string> used;
    if (HasArray(f, KeyOf(side)))
    {
        if (f[KeyOf(side)].size() >= script::Limits{}.functionPins)
        {
            return Fail(std::string("a function has at most ") + std::to_string(script::Limits{}.functionPins) + " " +
                        KeyOf(side));
        }
        for (const DocJson& p : f[KeyOf(side)])
        {
            used.insert(Str(p, "name"));
        }
    }
    DocJson pin{{"name", Unused(used, side == FunctionSide::INPUTS ? "value" : "result")}, {"type", "int"}};
    GraphEdits out;
    if (HasArray(f, KeyOf(side)))
    {
        out.edits.push_back(DocEdit::Insert(DocPointer(path + "/-"), std::move(pin)));
    }
    else
    {
        out.edits.push_back(DocEdit::Set(DocPointer(path), DocJson::array({std::move(pin)})));
    }
    return out;
}

GraphEdits RemoveFunctionPin(const MapDocument& doc, const std::string& function, FunctionSide side, std::size_t index)
{
    PinEdit e = EditPin(doc, function, side, index);
    if (!e.error.empty())
    {
        return Fail(e.error);
    }
    (*e.function)[KeyOf(side)].erase(index);
    EachPinPlace(e.script, function, side,
                 [&](DocJson& graph, const std::string& node, bool input)
                 {
                     ChangePin(graph, node, e.name, input, std::nullopt);
                 });
    return Changes(doc, e.script);
}

GraphEdits RenameFunctionPin(const MapDocument& doc, const std::string& function, FunctionSide side, std::size_t index,
                             const std::string& newName)
{
    PinEdit e = EditPin(doc, function, side, index);
    if (!e.error.empty())
    {
        return Fail(e.error);
    }
    if (newName == e.name)
    {
        return Fail("nothing to change");
    }
    if (const auto why = BadPinName(*e.function, side, newName))
    {
        return Fail(*why);
    }
    (*e.pin)["name"] = newName;
    EachPinPlace(e.script, function, side,
                 [&](DocJson& graph, const std::string& node, bool input)
                 {
                     ChangePin(graph, node, e.name, input, newName);
                 });
    return Changes(doc, e.script);
}

GraphEdits SetFunctionPinType(const MapDocument& doc, const std::string& function, FunctionSide side,
                              std::size_t index, const std::string& type)
{
    PinEdit e = EditPin(doc, function, side, index);
    if (!e.error.empty())
    {
        return Fail(e.error);
    }
    const auto t = script::ParseType(type);
    if (!t || t->IsExec())
    {
        return Fail("no type '" + type + "'");
    }
    (*e.pin)["type"] = type;
    const auto fits = [&](const DocJson& value)
    {
        return script::HasLiteral(*t) && !script::CheckLiteral(*t, Plain(value));
    };
    if (e.pin->contains("default") && !fits((*e.pin)["default"]))
    {
        e.pin->erase("default");
    }
    EachPinPlace(e.script, function, side,
                 [&](DocJson& graph, const std::string& node, bool)
                 {
                     for (DocJson& n : graph["nodes"])
                     {
                         if (Str(n, "id") == node && n.contains("inputs") && n["inputs"].is_object() &&
                             n["inputs"].contains(e.name) && !fits(n["inputs"][e.name]))
                         {
                             n["inputs"].erase(e.name);
                         }
                     }
                 });
    return Changes(doc, e.script);
}

GraphEdits MoveFunctionPin(const MapDocument& doc, const std::string& function, FunctionSide side, std::size_t index,
                           int by)
{
    PinEdit e = EditPin(doc, function, side, index);
    if (!e.error.empty())
    {
        return Fail(e.error);
    }
    DocJson& pins = (*e.function)[KeyOf(side)];
    const auto to = static_cast<std::ptrdiff_t>(index) + by;
    if (to < 0 || to >= static_cast<std::ptrdiff_t>(pins.size()))
    {
        return Fail("nothing to change");
    }
    std::swap(pins[index], pins[static_cast<std::size_t>(to)]);
    return Changes(doc, e.script);
}

GraphEdits RenameGraphVariable(const MapDocument& doc, const std::string& function, std::size_t index,
                               const std::string& newName)
{
    DocJson script = doc.GetJson();
    DocJson* owner = function.empty() ? &script : FunctionIn(script, doc, function);
    const char* key = function.empty() ? "variables" : "locals";
    if (!owner || !HasArray(*owner, key) || index >= (*owner)[key].size() || !(*owner)[key][index].is_object())
    {
        return Fail("no such variable");
    }
    const std::string old = Str((*owner)[key][index], "name");
    if (newName == old)
    {
        return Fail("nothing to change");
    }
    if (!IsValidNodeId(newName))
    {
        return Fail("a variable's name is letters, digits, _ and -");
    }
    // A local can't have the name of a script variable, nor the other way round.
    std::string taken;
    const auto look = [&](const DocJson& in, const char* list, const std::string& whose)
    {
        if (HasArray(in, list))
        {
            for (const DocJson& v : in[list])
            {
                taken = Str(v, "name") == newName ? whose : taken;
            }
        }
    };
    look(script, "variables", "the script");
    EachGraph(script,
              [&](DocJson& graph, const std::string& name)
              {
                  if (!name.empty() && (function.empty() || name == function))
                  {
                      look(graph, "locals", "'" + name + "'");
                  }
              });
    if (!taken.empty())
    {
        return Fail(taken + " has a variable '" + newName + "' already");
    }
    (*owner)[key][index]["name"] = newName;
    EachGraph(script,
              [&](DocJson& graph, const std::string& name)
              {
                  if ((!function.empty() && name != function) || !HasArray(graph, "nodes") || old.empty())
                  {
                      return;
                  }
                  for (DocJson& n : graph["nodes"])
                  {
                      if (n.is_object() && n.contains("settings") && Str(n["settings"], "variable") == old)
                      {
                          n["settings"]["variable"] = newName;
                      }
                  }
              });
    return Changes(doc, script);
}

// ---------------------------------------------------------------------------
// Making a function of part of a graph
// ---------------------------------------------------------------------------

namespace
{

using Pin = std::pair<std::size_t, std::size_t>; // node, pin

class Extractor
{
public:
    Extractor(const GraphRef& graph, const script::Graph& checked, std::set<std::size_t> selected)
        : m_graph(graph), m_g(checked), m_in(std::move(selected))
    {
        for (const std::size_t n : m_in)
        {
            m_pure = m_pure && IsPure(n);
        }
    }

    // Works out what goes where; why it can't be done, if it can't.
    std::optional<std::string> Plan()
    {
        for (const std::size_t n : m_in)
        {
            if (const auto why = CantHold(m_g.nodes[n]))
            {
                return "'" + m_g.nodes[n].id + "': " + *why;
            }
        }
        if (!m_pure)
        {
            if (const auto why = FollowChain())
            {
                return why;
            }
        }
        SortPure();
        return FindPins();
    }

    ExtractedFunction Build(const std::string& name) const;

private:
    struct Named
    {
        std::string name;
        script::ValueType type;
    };

    const GraphRef& m_graph;
    const script::Graph& m_g;
    std::set<std::size_t> m_in;     // the selected nodes
    bool m_pure = true;             // all of them
    std::set<std::size_t> m_stay;   // pure ones the rest of the graph uses too: they stay
    std::set<std::size_t> m_inside; // what the function gets
    std::optional<Pin> m_start;     // the exec input the chain starts at
    std::vector<Pin> m_ends;        // exec outputs that end the function
    std::optional<Pin> m_next;      // where the chain goes on to afterwards
    std::vector<std::pair<Pin, Named>> m_inputs, m_outputs; // by the output pin the value comes from
    std::vector<std::string> m_once;                        // inputs that are read once now

    bool IsPure(std::size_t n) const
    {
        return m_g.nodes[n].decl->kind == script::NodeKind::PURE_VALUE;
    }
    bool IsExec(const script::Link& l) const
    {
        return m_g.nodes[l.from.node].decl->outputs[l.from.pin].type.IsExec();
    }
    std::string Text(Pin out) const
    {
        return "'" + m_g.nodes[out.first].id + "." + m_g.nodes[out.first].decl->outputs[out.second].name + "'";
    }

    std::optional<std::string> CantHold(const script::Node& n) const
    {
        if (n.decl->special == script::NodeSpecial::FUNCTION_ENTRY ||
            n.decl->special == script::NodeSpecial::FUNCTION_RETURN)
        {
            return "a function's entry and returns stay in it";
        }
        if (n.variableIndex >= 0 && m_g.variables[static_cast<std::size_t>(n.variableIndex)].scope ==
                                        script::VariableScope::LOCAL)
        {
            return "'" + n.variable + "' is a local of " + m_graph.function + ", which the new function couldn't use";
        }
        return script::WhyNotInFunction(*n.decl, n.function, false);
    }

    // The chain through the selected nodes: where it starts, ends and leaves.
    std::optional<std::string> FollowChain()
    {
        std::set<Pin> starts;
        std::set<std::size_t> run;
        for (const script::Link& l : m_g.links)
        {
            if (IsExec(l) && m_in.count(l.to.node))
            {
                run.insert(l.to.node);
                if (!m_in.count(l.from.node))
                {
                    starts.insert({l.to.node, l.to.pin});
                }
            }
        }
        if (starts.empty())
        { // not linked to anything yet: the node nothing runs
            for (const std::size_t n : m_in)
            {
                if (!IsPure(n) && !run.count(n))
                {
                    for (std::size_t p = 0; p < m_g.nodes[n].decl->inputs.size(); ++p)
                    {
                        if (m_g.nodes[n].decl->inputs[p].type.IsExec())
                        {
                            starts.insert({n, p});
                            break;
                        }
                    }
                }
            }
        }
        if (starts.empty())
        {
            return "nothing starts the selected nodes";
        }
        if (starts.size() > 1)
        {
            return "a function starts in one place, but these start at both '" +
                   m_g.nodes[starts.begin()->first].id + "' and '" + m_g.nodes[std::next(starts.begin())->first].id +
                   "'";
        }
        m_start = *starts.begin();

        // Nested: inside a loop's body or a sequence's earlier outputs, where a
        // chain's end goes back to the loop rather than out.
        std::set<std::pair<std::size_t, bool>> seen;
        std::vector<std::pair<std::size_t, bool>> todo{{m_start->first, false}};
        std::vector<Pin> open;
        std::optional<Pin> nestedExit;
        std::set<Pin> next;
        while (!todo.empty())
        {
            const auto at = todo.back();
            todo.pop_back();
            if (!seen.insert(at).second)
            {
                continue;
            }
            const auto [n, nested] = at;
            const script::NodeDecl& d = *m_g.nodes[n].decl;
            std::vector<std::size_t> outs, linked;
            for (std::size_t p = 0; p < d.outputs.size(); ++p)
            {
                if (d.outputs[p].type.IsExec())
                {
                    outs.push_back(p);
                    if (!m_g.LinksFrom(n, p).empty())
                    {
                        linked.push_back(p);
                    }
                }
            }
            const bool sequence = d.type == "flow.sequence";
            for (const std::size_t p : outs)
            {
                const auto links = m_g.LinksFrom(n, p);
                const bool inner = nested || (d.type == "flow.for_each" && d.outputs[p].name == "body") ||
                                   (sequence && !linked.empty() && p != linked.back());
                if (links.empty())
                {
                    if (!inner && !(sequence && !(linked.empty() && p == outs.front())))
                    {
                        open.push_back({n, p});
                    }
                    continue;
                }
                const script::Link& l = m_g.links[links.front()];
                if (m_in.count(l.to.node))
                {
                    todo.push_back({l.to.node, inner});
                }
                else if (inner)
                {
                    nestedExit = Pin{n, p};
                }
                else
                {
                    m_ends.push_back({n, p});
                    next.insert({l.to.node, l.to.pin});
                }
            }
        }
        for (const std::size_t n : m_in)
        {
            if (!IsPure(n) && !seen.count({n, false}) && !seen.count({n, true}))
            {
                return "'" + m_g.nodes[n].id + "' isn't run by '" + m_g.nodes[m_start->first].id +
                       "': select one chain";
            }
            if (seen.count({n, false}) && seen.count({n, true}))
            {
                return "'" + m_g.nodes[n].id + "' runs both inside a loop or sequence and after it";
            }
        }
        if (nestedExit)
        {
            return "the chain leaves the selection at " + Text(*nestedExit) +
                   ", inside a loop or sequence: select what follows too";
        }
        if (next.size() > 1)
        {
            return "the chain goes on to more than one place after the selection";
        }
        if (!next.empty())
        {
            if (!open.empty())
            {
                return "the chain stops at " + Text(open.front()) +
                       " but goes on another way: a function always goes back to its caller";
            }
            m_next = *next.begin();
        }
        m_ends.insert(m_ends.end(), open.begin(), open.end());
        return std::nullopt;
    }

    // Which pure nodes move, which stay and which do both.
    void SortPure()
    {
        m_inside = m_in;
        if (m_pure)
        {
            return;
        }
        const auto feeders = [&](std::vector<std::size_t> todo)
        {
            std::set<std::size_t> out;
            while (!todo.empty())
            {
                const std::size_t n = todo.back();
                todo.pop_back();
                for (const script::Link& l : m_g.links)
                {
                    if (l.to.node == n && m_in.count(l.from.node) && IsPure(l.from.node) &&
                        out.insert(l.from.node).second)
                    {
                        todo.push_back(l.from.node);
                    }
                }
            }
            return out;
        };
        std::vector<std::size_t> outside, exec;
        for (const script::Link& l : m_g.links)
        {
            if (m_in.count(l.from.node) && IsPure(l.from.node) && !m_in.count(l.to.node))
            {
                outside.push_back(l.from.node);
            }
        }
        for (const std::size_t n : m_in)
        {
            if (!IsPure(n))
            {
                exec.push_back(n);
            }
        }
        m_stay = feeders(outside);
        m_stay.insert(outside.begin(), outside.end());
        const std::set<std::size_t> used = feeders(exec);
        for (const std::size_t n : m_stay)
        {
            if (!used.count(n))
            {
                m_inside.erase(n);
            }
        }
    }

    // Whether a node outside works with something the selection makes.
    bool DependsOnSelection(std::size_t node) const
    {
        std::set<std::size_t> seen{node};
        std::vector<std::size_t> todo{node};
        while (!todo.empty())
        {
            const std::size_t n = todo.back();
            todo.pop_back();
            if (!IsPure(n))
            {
                continue;
            }
            for (const script::Link& l : m_g.links)
            {
                if (l.to.node != n)
                {
                    continue;
                }
                if (m_in.count(l.from.node))
                {
                    return true;
                }
                if (seen.insert(l.from.node).second)
                {
                    todo.push_back(l.from.node);
                }
            }
        }
        return false;
    }

    static const Named* Find(const std::vector<std::pair<Pin, Named>>& list, Pin pin)
    {
        for (const auto& [p, named] : list)
        {
            if (p == pin)
            {
                return &named;
            }
        }
        return nullptr;
    }

    std::optional<std::string> AddPin(std::vector<std::pair<Pin, Named>>& list, Pin pin)
    {
        if (Find(list, pin))
        {
            return std::nullopt;
        }
        const script::Node& n = m_g.nodes[pin.first];
        const script::ValueType type = n.OutputType(pin.second);
        if (type.IsExec())
        {
            return Text(pin) + " has no type yet: link its inputs first";
        }
        std::string base = n.decl->outputs[pin.second].name;
        if (base == "result" || base == "value")
        { // says nothing: the variable's or the node's name does
            base = !n.variable.empty() ? n.variable : n.id;
        }
        std::set<std::string> used{"exec", "then"};
        for (const auto& [p, named] : list)
        {
            used.insert(named.name);
        }
        list.push_back({pin, {Unused(used, base), type}});
        return std::nullopt;
    }

    std::optional<std::string> FindPins()
    {
        std::size_t actions = 0;
        for (const std::size_t n : m_in)
        {
            actions += IsPure(n) ? 0 : 1;
        }
        for (const script::Link& l : m_g.links)
        {
            if (IsExec(l))
            {
                continue;
            }
            const Pin from{l.from.node, l.from.pin};
            std::optional<std::string> why;
            if (m_inside.count(l.to.node) && !m_in.count(l.from.node))
            {
                if (DependsOnSelection(l.from.node))
                {
                    return "'" + m_g.nodes[l.from.node].id +
                           "' works with what the selection makes, and feeds it: select it too";
                }
                if (!Find(m_inputs, from) && actions > 1 && IsPure(l.from.node))
                {
                    m_once.push_back(Text(from));
                }
                why = AddPin(m_inputs, from);
            }
            else if (m_in.count(l.from.node) && (m_pure || !IsPure(l.from.node)) &&
                     (!m_in.count(l.to.node) || m_stay.count(l.to.node)))
            {
                why = AddPin(m_outputs, from);
            }
            if (why)
            {
                return why;
            }
        }
        if (m_pure && m_outputs.empty())
        {
            return "nothing uses what these nodes work out";
        }
        if (!m_pure && m_ends.empty() && !m_outputs.empty())
        {
            return "the chain never ends, so its values would never come back";
        }
        return std::nullopt;
    }
};

ExtractedFunction Extractor::Build(const std::string& name) const
{
    const DocJson& nodes = GraphNodes(m_graph);
    const DocJson& links = GraphLinks(m_graph);
    ExtractedFunction out;

    // The function: an entry left of the nodes, a return right of them.
    std::set<std::string> ids, left;
    glm::vec2 lo(0.0f), hi(0.0f);
    bool any = false;
    DocJson inside = DocJson::array(), outside = DocJson::array();
    std::size_t at = 0;
    for (const DocJson& n : nodes)
    {
        const auto i = static_cast<std::size_t>(m_g.FindNode(Str(n, "id")));
        if (m_inside.count(i))
        {
            inside.push_back(n);
            ids.insert(Str(n, "id"));
            const glm::vec2 p = PositionOf(n.value("position", DocJson())).value_or(glm::vec2(0.0f));
            lo = any ? glm::vec2(std::min(lo.x, p.x), std::min(lo.y, p.y)) : p;
            hi = any ? glm::vec2(std::max(hi.x, p.x), std::max(hi.y, p.y)) : p;
            any = true;
        }
        if (!m_in.count(i) || m_stay.count(i))
        {
            outside.push_back(n);
            left.insert(Str(n, "id"));
        }
        else
        {
            out.moved.push_back(Str(n, "id"));
            at = out.moved.size() == 1 ? outside.size() : at;
        }
    }
    const std::string entry = Unused(ids, "in"), result = Unused(ids, "out");
    const bool returns = m_pure || !m_ends.empty();
    out.call = Unused(left, name);

    DocJson f = DocJson::object();
    f["name"] = name;
    if (m_pure)
    {
        f["pure"] = true;
    }
    for (const auto& [key, list] : {std::pair("inputs", &m_inputs), std::pair("outputs", &m_outputs)})
    {
        f[key] = DocJson::array();
        for (const auto& [pin, named] : *list)
        {
            f[key].push_back({{"name", named.name}, {"type", script::TypeName(named.type)}});
        }
    }
    f["nodes"] = DocJson::array({{{"id", entry}, {"type", ENTRY}, {"position", PositionJson({lo.x - 260.0f, lo.y})}}});
    for (DocJson& n : inside)
    {
        f["nodes"].push_back(std::move(n));
    }
    if (returns)
    {
        f["nodes"].push_back(
            {{"id", result}, {"type", RESULT}, {"position", PositionJson({hi.x + 320.0f, lo.y})}});
    }

    const auto from = [&](Pin p)
    {
        return m_g.nodes[p.first].id + "." + m_g.nodes[p.first].decl->outputs[p.second].name;
    };
    const auto to = [&](Pin p)
    {
        return m_g.nodes[p.first].id + "." + m_g.nodes[p.first].decl->inputs[p.second].name;
    };
    DocJson innerLinks = DocJson::array(), outerLinks = DocJson::array();
    const auto link = [](DocJson& list, const std::string& a, const std::string& b)
    {
        list.push_back({{"from", a}, {"to", b}});
    };
    if (m_start)
    {
        link(innerLinks, entry + ".then", to(*m_start));
    }
    std::set<Pin> given;
    for (std::size_t i = 0; i < m_g.links.size(); ++i)
    {
        const script::Link& l = m_g.links[i];
        const Pin a{l.from.node, l.from.pin}, b{l.to.node, l.to.pin};
        const bool fromIn = m_in.count(a.first) > 0, toIn = m_in.count(b.first) > 0;
        const bool fromOut = !fromIn || m_stay.count(a.first), toOut = !toIn || m_stay.count(b.first);
        if (fromOut && toOut)
        {
            outerLinks.push_back(links[i]); // as it was
        }
        if (m_inside.count(a.first) && m_inside.count(b.first))
        {
            innerLinks.push_back(links[i]);
        }
        if (IsExec(l))
        {
            if (!fromIn && toIn)
            {
                link(outerLinks, from(a), out.call + ".exec");
            }
            continue;
        }
        if (!fromIn && m_inside.count(b.first))
        {
            const std::string& pin = Find(m_inputs, a)->name;
            link(innerLinks, entry + "." + pin, to(b));
            if (given.insert(a).second)
            {
                link(outerLinks, from(a), out.call + "." + pin);
            }
        }
        if (const Named* o = Find(m_outputs, a); o && toOut)
        {
            link(outerLinks, out.call + "." + o->name, to(b));
        }
    }
    if (m_next)
    {
        link(outerLinks, out.call + ".then", to(*m_next));
    }
    if (returns)
    {
        for (const Pin& end : m_ends)
        {
            link(innerLinks, from(end), result + ".exec");
        }
        for (const auto& [pin, named] : m_outputs)
        {
            link(innerLinks, from(pin), result + "." + named.name);
        }
    }
    f["links"] = std::move(innerLinks);

    // The call goes where the chain started.
    glm::vec2 where = lo;
    if (m_start)
    {
        const auto i = FindGraphNode(m_graph, m_g.nodes[m_start->first].id);
        where = PositionOf(nodes[*i].value("position", DocJson())).value_or(lo);
    }
    outside.insert(outside.begin() + static_cast<std::ptrdiff_t>(at),
                   DocJson{{"id", out.call},
                           {"type", CALL},
                           {"settings", DocJson{{"function", name}}},
                           {"position", PositionJson(where)}});

    DocJson script = m_graph.doc.GetJson();
    DocJson* graph = m_graph.function.empty() ? &script : FunctionIn(script, m_graph.doc, m_graph.function);
    (*graph)["nodes"] = std::move(outside);
    (*graph)["links"] = std::move(outerLinks);
    if (!HasArray(script, "functions"))
    {
        script["functions"] = DocJson::array();
    }
    script["functions"].push_back(std::move(f));
    out.edits = Changes(m_graph.doc, script);

    const auto list = [](const std::vector<std::string>& items)
    {
        std::string s;
        for (std::size_t i = 0; i < items.size() && i < 3; ++i)
        {
            s += (i ? ", " : "") + items[i];
        }
        return s + (items.size() > 3 ? " and others" : "");
    };
    if (!m_once.empty())
    {
        out.note = list(m_once) + (m_once.size() == 1 ? " is" : " are") + " now read once, when the function is called";
    }
    std::vector<std::string> stayed;
    for (const std::size_t n : m_stay)
    {
        stayed.push_back("'" + m_g.nodes[n].id + "'");
    }
    if (!stayed.empty())
    {
        out.note += (out.note.empty() ? "" : "; ") + list(stayed) + (stayed.size() == 1 ? " is" : " are") +
                    " used by other nodes, and stayed for them";
    }
    return out;
}

// Errors, whichever graph they are in: nodes that move into a function take theirs along.
std::set<std::tuple<std::string, std::string, std::string>> ErrorsAnywhere(const script::CheckResult& r)
{
    std::set<std::tuple<std::string, std::string, std::string>> out;
    for (const script::Diagnostic& d : r.diagnostics)
    {
        if (d.severity == script::Diagnostic::Severity::FAILURE)
        {
            out.insert({d.node, d.pin, d.message});
        }
    }
    return out;
}

} // namespace

ExtractedFunction ExtractFunction(const GraphRef& graph, const std::vector<std::string>& ids, const std::string& name,
                                  const script::CheckOptions& options)
{
    if (!IsValidNodeId(name))
    {
        return NotExtracted("a function's name is letters, digits, _ and -");
    }
    if (FunctionNamed(graph.doc, name))
    {
        return NotExtracted("there is already a function '" + name + "'");
    }
    const script::CheckResult checked = CheckGraphDocument(graph.doc, options);
    const script::Graph* g = CheckedGraph(checked, graph.function);
    if (!g || g->nodes.size() != GraphNodes(graph).size() || g->links.size() != GraphLinks(graph).size())
    {
        return NotExtracted("the graph has nodes or links that don't load: fix those first");
    }
    std::set<std::size_t> selected;
    for (const std::string& id : ids)
    {
        const int n = g->FindNode(id);
        if (n < 0)
        {
            return NotExtracted("no node '" + id + "'");
        }
        selected.insert(static_cast<std::size_t>(n));
    }
    if (selected.empty())
    {
        return NotExtracted("select the nodes to make a function of");
    }
    Extractor extractor(graph, *g, std::move(selected));
    if (const auto why = extractor.Plan())
    {
        return NotExtracted(*why);
    }
    ExtractedFunction out = extractor.Build(name);

    // The checker has the last word: no error that wasn't there.
    MapDocument trial = graph.doc;
    if (!trial.Apply("", out.edits.edits))
    {
        return NotExtracted("the function doesn't fit the script");
    }
    const auto before = ErrorsAnywhere(checked);
    for (const auto& [node, pin, message] : ErrorsAnywhere(CheckGraphDocument(trial, options)))
    {
        if (!before.count({node, pin, message}))
        {
            return NotExtracted((node.empty() ? "" : "'" + node + (pin.empty() ? "" : "." + pin) + "': ") + message);
        }
    }
    return out;
}

} // namespace tg::edit
