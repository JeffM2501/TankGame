// Script functions in the node-graph editor: opening one in place of the
// script's own graph, its inspector (name, inputs, outputs, locals), making
// one (empty, or of the selected nodes), and what the debugger shows of one:
// a function runs once per call, so its trace is of a call, or of them all.
// Shared functions are in files of their own (data/scripts/functions/), which
// open like scripts; a script lists the files it imports.

#include "editor/Editor.h"

#include "core/Log.h"
#include "edit/FunctionEdits.h"
#include "script/Debugger.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <format>
#include <set>

namespace tg::editor
{

namespace
{

constexpr ImVec4 BAD(1.0f, 0.48f, 0.42f, 1.0f);
constexpr ImVec4 PAUSED_COLOR(1.0f, 0.83f, 0.3f, 1.0f);

std::string Str(const edit::DocJson& j, const char* key, const std::string& fallback = {})
{
    return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : fallback;
}

// A list of the document's, or an empty one.
edit::DocJson List(const edit::DocJson& j, const char* key)
{
    return j.is_object() && j.contains(key) && j[key].is_array() ? j[key] : edit::DocJson::array();
}

bool Matches(std::string text, std::string filter)
{
    const auto lower = [](std::string& s)
    {
        for (char& c : s)
        {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    };
    lower(text);
    lower(filter);
    return text.find(filter) != std::string::npos;
}

// The types a variable, input or output may have.
const std::vector<std::string>& VariableTypes()
{
    static const std::vector<std::string> types = []
    {
        std::vector<std::string> out;
        for (int b = 1; b < script::BASE_TYPE_COUNT; ++b)
        {
            out.push_back(script::BaseTypeName(static_cast<script::BaseType>(b)));
        }
        for (int b = 1; b < script::BASE_TYPE_COUNT; ++b)
        {
            out.push_back(std::string("list<") + script::BaseTypeName(static_cast<script::BaseType>(b)) + ">");
        }
        return out;
    }();
    return types;
}

// A type picker; the new type when one is chosen.
std::optional<std::string> TypeCombo(const std::string& type)
{
    std::optional<std::string> chosen;
    ImGui::SetNextItemWidth(110.0f);
    if (ImGui::BeginCombo("##type", type.c_str()))
    {
        for (const std::string& t : VariableTypes())
        {
            if (ImGui::Selectable(t.c_str(), t == type) && t != type)
            {
                chosen = t;
            }
        }
        ImGui::EndCombo();
    }
    return chosen;
}

} // namespace

// ---------------------------------------------------------------------------
// Which graph is open
// ---------------------------------------------------------------------------

edit::GraphRef Editor::Shown() const
{
    return {m_doc, m_graphView->function};
}

const script::Graph& Editor::ShownChecked() const
{
    static const script::Graph none;
    const script::Graph* g = edit::CheckedGraph(m_graphView->checked, m_graphView->function);
    return g ? *g : none;
}

const script::NodeDecl* Editor::GraphDecl(const edit::DocJson& node) const
{
    return m_graphView->decls.Of(node, m_graphView->function);
}

void Editor::SetGraphFunction(const std::string& name)
{
    GraphView& g = *m_graphView;
    if (name == g.function)
    {
        return;
    }
    if (!name.empty() && !edit::FindGraphFunction(m_doc, name))
    {
        if (const script::Function* f = g.decls.Find(name); f && !f->import.empty())
        {
            const std::string import = f->import, function = name;
            OpenImport(import, function);
            return;
        }
        SetStatus("The script has no function '" + name + "'", true);
        g.showNode.clear();
        return;
    }
    g.views[g.function] = {g.pan, g.zoom};
    g.function = name;
    g.functionIndex = edit::FindGraphFunction(m_doc, name).value_or(0);
    g.focus.clear();
    g.debugCall.clear();
    g.linking.reset();
    g.drag.reset();
    g.literalPin.reset();
    g.paletteFrom.reset();
    g.verdictFor.clear();
    g.pressed = g.boxSelecting = false;
    m_selection.clear();
    m_placing.reset();
    g.checkedRevision = ~0ull;
    RefreshGraph();
    if (const auto view = g.views.find(name); view != g.views.end())
    {
        g.pan = view->second.first;
        g.zoom = view->second.second;
    }
    else
    {
        FrameGraph(false);
    }
    SetStatus(name.empty() ? OwnGraphName() : "Function " + name);
}

// After any edit, undo or redo: the open function may have a new name or place, or be gone.
void Editor::FollowGraphFunction()
{
    GraphView& g = *m_graphView;
    std::vector<std::string> names;
    for (const edit::DocJson& f : List(m_doc.GetJson(), "functions"))
    {
        names.push_back(Str(f, "name"));
    }
    const bool sameCount = names.size() == g.functionNames.size();
    // Breakpoints go with a renamed function, and with a deleted one.
    for (std::size_t i = 0; i < g.functionNames.size(); ++i)
    {
        if (std::find(names.begin(), names.end(), g.functionNames[i]) == names.end())
        {
            m_debugger.RenameFunction(GraphDebugKey(), g.functionNames[i], sameCount ? names[i] : std::string());
        }
    }
    if (!g.function.empty())
    {
        if (const auto i = edit::FindGraphFunction(m_doc, g.function))
        {
            g.functionIndex = *i;
        }
        else if (sameCount && g.functionIndex < names.size() && !names[g.functionIndex].empty())
        {
            g.function = names[g.functionIndex]; // its renaming undone, say
        }
        else
        {
            g.function.clear();
            m_selection.clear();
            if (const auto view = g.views.find({}); view != g.views.end())
            {
                g.pan = view->second.first;
                g.zoom = view->second.second;
            }
        }
    }
    g.functionNames = std::move(names);
}

// Undo and redo may change a graph other than the open one: show that one.
void Editor::ShowGraphChange(const edit::DocJson& before)
{
    const auto own = [](edit::DocJson j)
    {
        if (j.is_object())
        {
            j.erase("functions");
        }
        return j;
    };
    RefreshGraph();
    const edit::DocJson was = List(before, "functions"), now = List(m_doc.GetJson(), "functions");
    if (was.size() != now.size())
    {
        return; // a function made or removed: RefreshGraph has seen to it
    }
    std::vector<std::string> changed;
    if (own(before) != own(m_doc.GetJson()))
    {
        changed.push_back({});
    }
    for (std::size_t i = 0; i < now.size(); ++i)
    {
        if (was[i] != now[i])
        {
            changed.push_back(Str(now[i], "name"));
        }
    }
    if (!changed.empty() && std::find(changed.begin(), changed.end(), m_graphView->function) == changed.end())
    {
        const std::string status = m_status;
        SetGraphFunction(changed.front());
        SetStatus(status);
    }
}

void Editor::ShowGraphNode(const std::string& function, const std::string& node)
{
    if (function != m_graphView->function)
    {
        SetGraphFunction(function);
        if (function != m_graphView->function)
        {
            return;
        }
    }
    if (!node.empty())
    {
        if (m_graphView->hidden.count(node))
        {
            SetGraphFocus({});
        }
        CenterGraphOn(node);
    }
}

// The variables the open graph's nodes may use: the script's, then the function's locals.
edit::DocJson Editor::GraphVariables() const
{
    edit::DocJson out = List(m_doc.GetJson(), "variables");
    if (!m_graphView->function.empty())
    {
        for (const edit::DocJson& v : List(Shown().Json(), "locals"))
        {
            out.push_back(v);
        }
    }
    return out;
}

// What the node lists offer besides the registry's nodes: calls, and in a
// function its return (and its entry, should it have none).
const std::vector<std::string>& Editor::FunctionNodes()
{
    GraphView& g = *m_graphView;
    std::vector<std::string>& out = g.offered;
    if (g.offeredRevision == g.checkedRevision && g.offeredFunction == g.function)
    {
        return out;
    }
    g.offeredRevision = g.checkedRevision;
    g.offeredFunction = g.function;
    out.clear();
    if (g.function.empty() && InFunctionFile())
    {
        return out;
    }
    const script::Function* open = g.decls.Find(g.function);
    if (open)
    {
        bool entry = false, result = false;
        for (const edit::DocJson& n : edit::GraphNodes(Shown()))
        {
            entry = entry || Str(n, "type") == "function.entry";
            result = result || Str(n, "type") == "function.return";
        }
        if (!entry)
        {
            out.push_back("function.entry");
        }
        if (!result || !open->pure)
        {
            out.push_back("function.return");
        }
    }
    for (const auto& f : g.decls.Functions())
    {
        // An imported function can't call back: only the script's own may make a loop.
        if (!(open && open->pure && !f->pure) &&
            (!f->import.empty() || edit::AddGraphNode(Shown(), "function.call", {}, nullptr, f->name).Ok()))
        {
            out.push_back("function.call:" + f->name);
        }
    }
    return out;
}

// Whether a registry node can go in the open graph.
bool Editor::CanPlace(const script::NodeDecl& decl) const
{
    if (m_graphView->function.empty() && InFunctionFile())
    {
        return false; // a function file has no graph of its own
    }
    const script::Function* open = m_graphView->decls.Find(m_graphView->function);
    return !open || !script::WhyNotInFunction(decl, {}, open->pure);
}

bool Editor::ApplyFunctionEdit(const std::string& label, const edit::GraphEdits& edits, std::uint64_t token)
{
    if (!ApplyGraph(label, edits, token))
    {
        return false;
    }
    RefreshGraph(); // the panels drawn after this need the new declarations
    return true;
}

void Editor::RenameGraphFunction(const std::string& name, const std::string& newName)
{
    if (!ApplyGraph("rename a function", edit::RenameFunction(m_doc, name, newName)))
    {
        return;
    }
    GraphView& g = *m_graphView;
    if (const auto view = g.views.extract(name))
    {
        g.views[newName] = view.mapped();
    }
    if (g.function == name)
    {
        g.function = newName;
    }
    RefreshGraph();
}

void Editor::DeleteGraphFunction(const std::string& name)
{
    if (ApplyFunctionEdit("delete a function", edit::RemoveFunction(m_doc, name)))
    {
        m_graphView->views.erase(name);
        SetStatus("Deleted the function " + name);
    }
}

// ---------------------------------------------------------------------------
// The toolbar and the popup that makes a function
// ---------------------------------------------------------------------------

void Editor::DrawFunctionToolbar()
{
    GraphView& g = *m_graphView;
    bool back = false;
    if (!g.back.empty())
    {
        back = ImGui::Button(("< " + g.back.back().name).c_str());
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Back to the script this was opened from");
        }
        ImGui::SameLine();
    }
    else if (!g.function.empty() && !InFunctionFile())
    {
        if (ImGui::Button("< Script"))
        {
            SetGraphFunction({});
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Back to the script's own graph");
        }
        ImGui::SameLine();
    }
    const std::string current = g.function.empty() ? OwnGraphName() : "Function: " + g.function;
    ImGui::SetNextItemWidth(std::min(ImGui::CalcTextSize(current.c_str()).x + 40.0f, 320.0f));
    std::optional<std::string> open;
    if (ImGui::BeginCombo("##function", current.c_str()))
    {
        if (ImGui::Selectable(OwnGraphName(), g.function.empty()))
        {
            open = std::string();
        }
        for (const edit::DocJson& f : List(m_doc.GetJson(), "functions"))
        {
            const std::string name = Str(f, "name");
            if (!name.empty() && ImGui::Selectable((name + "##f").c_str(), g.function == name))
            {
                open = name;
            }
        }
        for (const auto& f : g.decls.Functions())
        {
            if (!f->import.empty() &&
                ImGui::Selectable((f->name + "  (" + script::FunctionFileName(f->import) + ")").c_str()))
            {
                open = f->name;
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("Which graph to show: the script's, or one of its functions'\n"
                          "(also: double-click a call to open its function)");
    }
    ImGui::SameLine();
    const std::size_t selected = SelectedGraphNodes().size();
    if (ImGui::Button(selected ? "Make function###makefunction" : "New function###makefunction"))
    {
        OpenFunctionPopup();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip(selected ? "Move the selected nodes into a new function, and call it in their place"
                                   : "A new, empty function (select nodes first to make one of them)");
    }
    // A function runs in several calls: which one the debugger's values are of.
    const std::string key = GraphDebugKey();
    const auto stop = m_debugger.GetStopIn(key);
    if (!g.function.empty() && m_debugger.GetState() == ScriptDebugClient::State::ATTACHED)
    {
        std::set<std::string> calls;
        for (const auto& [id, run] : m_debugger.GetTrace(key))
        {
            if (run.place.function == g.function)
            {
                calls.insert(run.place.Call());
            }
        }
        if (stop && stop->function == g.function)
        {
            calls.insert(stop->Call());
        }
        ImGui::SameLine(0.0f, 18.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Called by");
        ImGui::SameLine();
        const std::string shown = !g.debugCall.empty() ? g.debugCall : calls.empty() ? "(not run yet)" : "every call";
        ImGui::SetNextItemWidth(std::min(ImGui::CalcTextSize(shown.c_str()).x + 40.0f, 260.0f));
        if (ImGui::BeginCombo("##call", shown.c_str()))
        {
            if (ImGui::Selectable("every call", g.debugCall.empty()))
            {
                g.debugCall.clear();
            }
            for (const std::string& call : calls)
            {
                if (ImGui::Selectable((call + "##c").c_str(), call == g.debugCall))
                {
                    g.debugCall = call;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Whose runs and values to show: one call's, or how often all of them\n"
                              "ran with the latest values");
        }
    }
    // Last: either may open another file.
    if (back)
    {
        BackFromImport();
    }
    else if (open)
    {
        SetGraphFunction(*open);
    }
}

void Editor::OpenFunctionPopup()
{
    GraphView& g = *m_graphView;
    g.openFunctionPopup = true;
    g.functionError.clear();
    g.functionPure = false;
    std::snprintf(g.functionName, sizeof g.functionName, "%s", edit::NewFunctionName(m_doc, "function").c_str());
}

void Editor::DrawFunctionPopup()
{
    GraphView& g = *m_graphView;
    if (g.openFunctionPopup)
    {
        ImGui::OpenPopup("##newfunction");
        g.openFunctionPopup = false;
    }
    if (!ImGui::BeginPopup("##newfunction"))
    {
        return;
    }
    const std::vector<std::string> nodes = SelectedGraphNodes();
    if (nodes.empty())
    {
        ImGui::TextUnformatted("A new function");
    }
    else
    {
        ImGui::Text("A function of the %zu selected node%s", nodes.size(), nodes.size() == 1 ? "" : "s");
    }
    if (ImGui::IsWindowAppearing())
    {
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(260.0f);
    bool make = ImGui::InputTextWithHint("##name", "Name", g.functionName, sizeof g.functionName,
                                         ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (nodes.empty())
    {
        ImGui::Checkbox("Only works out values", &g.functionPure);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("A pure function: no exec pins and no actions. It is worked out where its value is used.");
        }
    }
    make = ImGui::Button("Make") || make;
    ImGui::SameLine();
    if (ImGui::Button("Cancel"))
    {
        ImGui::CloseCurrentPopup();
    }
    if (!g.functionError.empty())
    {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 340.0f);
        ImGui::TextColored(BAD, "%s", g.functionError.c_str());
        ImGui::PopTextWrapPos();
    }
    if (make)
    {
        const std::string name = g.functionName;
        g.functionError = nodes.empty() ? MakeFunction(name, g.functionPure) : MakeFunctionOf(nodes, name);
        if (g.functionError.empty())
        {
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::EndPopup();
}

// Both return why not, or nothing when it is made.
std::string Editor::MakeFunction(const std::string& name, bool pure)
{
    const edit::GraphEdits e = edit::AddFunction(m_doc, name, pure);
    if (!e.Ok())
    {
        return e.error;
    }
    ApplyFunctionEdit("add a function", e);
    SetGraphFunction(name);
    return {};
}

std::string Editor::MakeFunctionOf(const std::vector<std::string>& nodes, const std::string& name)
{
    const edit::ExtractedFunction e = edit::ExtractFunction(Shown(), nodes, name, GraphCheckOptions());
    if (!e.edits.Ok())
    {
        return e.edits.error;
    }
    if (!ApplyFunctionEdit("make a function", e.edits))
    {
        return "the function doesn't fit the script";
    }
    for (const std::string& id : e.moved)
    {
        m_debugger.RenameBreakpoint(GraphDebugKey(), GraphBreakpoint(id), script::BreakpointId(name, id));
    }
    m_selection = {"node:" + e.call};
    SetStatus("Made the function " + name + (e.note.empty() ? "" : ". Note: " + e.note));
    return {};
}

// ---------------------------------------------------------------------------
// The panels
// ---------------------------------------------------------------------------

void Editor::DrawFunctionList(const char* filter)
{
    GraphView& g = *m_graphView;
    std::optional<std::string> open, remove;
    if (ImGui::Selectable(OwnGraphName(), g.function.empty()))
    {
        open = std::string();
    }
    for (const edit::DocJson& f : List(m_doc.GetJson(), "functions"))
    {
        const std::string name = Str(f, "name");
        if (name.empty() || !Matches(name, filter))
        {
            continue;
        }
        if (ImGui::Selectable((name + "##f").c_str(), g.function == name))
        {
            open = name;
        }
        if (const std::string about = Str(f, "description");
            !about.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("%s", about.c_str());
        }
        if (ImGui::BeginPopupContextItem())
        {
            if (ImGui::MenuItem("Open"))
            {
                open = name;
            }
            if (ImGui::MenuItem("Delete"))
            {
                remove = name;
            }
            ImGui::EndPopup();
        }
        const std::size_t calls = edit::FunctionCalls(m_doc, name).size();
        ImGui::SameLine();
        ImGui::TextDisabled("%zu call%s", calls, calls == 1 ? "" : "s");
    }
    for (const auto& f : g.decls.Functions())
    {
        if (f->import.empty() || !Matches(f->name, filter))
        {
            continue;
        }
        if (ImGui::Selectable((f->name + "##i").c_str()))
        {
            open = f->name;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("%s\nShared: click to open its file", f->description.c_str());
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", script::FunctionFileName(f->import).c_str());
    }
    if (open)
    {
        SetGraphFunction(*open);
        m_selection.clear(); // the inspector shows it, open already or not
    }
    if (remove)
    {
        DeleteGraphFunction(*remove);
    }
}

// The open function: its name, inputs, outputs and locals. Its edits are made
// once the panel is drawn, as they change what it draws.
void Editor::InspectFunction()
{
    const std::string name = m_graphView->function;
    const edit::DocJson f = Shown().Json();
    const std::string base = Shown().Path();
    std::string label;
    edit::GraphEdits edits;
    std::uint64_t token = 0;
    std::optional<std::string> rename;
    const auto want = [&](const char* what, edit::GraphEdits e)
    {
        label = what;
        edits = std::move(e);
    };
    const auto set = [&](const char* what, const std::string& path, const edit::DocJson& value)
    {
        edit::GraphEdits e;
        e.edits.push_back(edit::DocEdit::Set(edit::DocPointer(path), value));
        want(what, std::move(e));
    };

    ImGui::SeparatorText("Function");
    ImGui::TextDisabled("Name");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (const auto text = TextField("##fname", name, script::Limits{}.idLength))
    {
        rename = *text;
    }
    ImGui::TextDisabled("Description");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (const auto text = TextField("##fdescription", Str(f, "description"), script::Limits{}.descriptionLength))
    {
        set("describe a function", base + "/description", *text);
    }
    bool pure = f.is_object() && f.contains("pure") && f["pure"].is_boolean() && f["pure"].get<bool>();
    if (ImGui::Checkbox("Only works out values", &pure))
    {
        want(pure ? "make a function pure" : "make a function an action", edit::SetFunctionPure(m_doc, name, pure));
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("A pure function: no exec pins and no actions. It is worked out where its value is used.");
    }

    for (const auto side : {edit::FunctionSide::INPUTS, edit::FunctionSide::OUTPUTS})
    {
        const bool input = side == edit::FunctionSide::INPUTS;
        const char* key = input ? "inputs" : "outputs";
        ImGui::PushID(key);
        ImGui::SeparatorText(input ? "Inputs" : "Outputs");
        const edit::DocJson pins = List(f, key);
        for (std::size_t i = 0; i < pins.size(); ++i)
        {
            const edit::DocJson& p = pins[i];
            const std::string at = base + "/" + key + "/" + std::to_string(i);
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 118.0f);
            if (const auto text = TextField("##pname", Str(p, "name"), script::Limits{}.idLength))
            {
                want("rename a pin", edit::RenameFunctionPin(m_doc, name, side, i, *text));
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(i == 0);
            if (ImGui::ArrowButton("##up", ImGuiDir_Up))
            {
                want("move a pin", edit::MoveFunctionPin(m_doc, name, side, i, -1));
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(i + 1 == pins.size());
            if (ImGui::ArrowButton("##down", ImGuiDir_Down))
            {
                want("move a pin", edit::MoveFunctionPin(m_doc, name, side, i, 1));
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::SmallButton("Delete"))
            {
                want("delete a pin", edit::RemoveFunctionPin(m_doc, name, side, i));
            }
            const std::string type = Str(p, "type", "int");
            if (const auto t = TypeCombo(type))
            {
                want("change a pin's type", edit::SetFunctionPinType(m_doc, name, side, i, *t));
            }
            if (const auto t = script::ParseType(type); input && t && script::HasLiteral(*t))
            {
                bool given = p.contains("default");
                ImGui::SameLine();
                if (ImGui::Checkbox("Default", &given))
                {
                    if (given)
                    {
                        set("give an input a default", at + "/default",
                            edit::DocJson::parse(script::ZeroLiteral(*t).dump()));
                    }
                    else
                    {
                        edit::GraphEdits e;
                        e.edits.push_back(edit::DocEdit::Remove(edit::DocPointer(at + "/default")));
                        want("take an input's default away", std::move(e));
                    }
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                {
                    ImGui::SetTooltip("Used by calls that give it no value. Without one, every call needs a value.");
                }
                if (p.contains("default"))
                {
                    edit::DocJson value = p["default"];
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    if (GraphLiteralWidget("##default", *t, {}, value))
                    {
                        set("set an input's default", at + "/default", value);
                        token = ItemToken();
                    }
                }
            }
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (const auto text = TextField("##pdesc", Str(p, "description"), script::Limits{}.descriptionLength))
            {
                set("describe a pin", at + "/description", *text);
            }
            ImGui::Separator();
            ImGui::PopID();
        }
        if (ImGui::Button(input ? "Add input" : "Add output"))
        {
            want("add a pin", edit::AddFunctionPin(m_doc, name, side));
        }
        ImGui::PopID();
    }
    InspectGraphVariables();
    ImGui::SeparatorText("Graph");
    ImGui::Text("%zu nodes, %zu links", edit::GraphNodes(Shown()).size(), edit::GraphLinks(Shown()).size());
    const std::size_t calls = edit::FunctionCalls(m_doc, name).size();
    ImGui::TextDisabled(InFunctionFile() ? "Called in %zu place%s of this file" : "Called in %zu place%s", calls,
                        calls == 1 ? "" : "s");
    ImGui::SameLine();
    const bool remove = ImGui::SmallButton("Delete function");
    bool share = false;
    if (InFunctionFile())
    {
        std::string importers;
        for (const std::string& s : m_graphView->importers)
        {
            importers += (importers.empty() ? "" : ", ") + s;
        }
        ImGui::TextWrapped("Imported by %s", importers.empty() ? "no script yet" : importers.c_str());
        ImGui::TextWrapped("Shared: a change to its name, inputs or outputs doesn't reach the scripts that import it. "
                           "Check them afterwards.");
    }
    else
    {
        share = ImGui::Button("Move to a shared file");
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Puts it, and the functions it calls, in data/scripts/functions/%s.json\n"
                              "and imports that here, so that other scripts can too",
                              name.c_str());
        }
    }

    if (share)
    {
        ShareGraphFunction(name);
    }
    else if (rename)
    {
        RenameGraphFunction(name, *rename);
    }
    else if (remove)
    {
        DeleteGraphFunction(name);
    }
    else if (!label.empty())
    {
        ApplyFunctionEdit(label, edits, token);
    }
}

// The script's variables, or the open function's locals.
void Editor::InspectGraphVariables()
{
    const std::string function = m_graphView->function;
    const bool local = !function.empty();
    const char* key = local ? "locals" : "variables";
    const std::string path = Shown().Path() + "/" + key;
    ImGui::SeparatorText(local ? "Locals" : "Variables");
    ImGui::TextWrapped("%s", local ? "Variables of the function's own: each call starts them over."
                                   : "Room variables are one value for the room; tank variables one per tank (their get "
                                     "and set nodes take a tank).");
    const edit::DocJson vars = List(Shown().Json(), key);
    std::optional<std::size_t> remove;
    for (std::size_t i = 0; i < vars.size(); ++i)
    {
        const edit::DocJson& v = vars[i];
        const std::string base = path + "/" + std::to_string(i);
        ImGui::PushID(static_cast<int>(i));
        ImGui::Separator();
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 60.0f);
        if (const auto name = TextField("##vname", Str(v, "name"), script::Limits{}.idLength))
        {
            // The nodes that use it follow, in functions too.
            ApplyFunctionEdit("rename a variable", edit::RenameGraphVariable(m_doc, function, i, *name));
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Delete"))
        {
            remove = i;
        }
        const std::string type = Str(v, "type", "int");
        if (const auto t = TypeCombo(type))
        {
            std::vector<edit::DocEdit> edits{edit::DocEdit::Set(edit::DocPointer(base + "/type"), *t)};
            if (v.contains("default"))
            {
                edits.push_back(edit::DocEdit::Remove(edit::DocPointer(base + "/default")));
            }
            m_doc.Apply("change a variable's type", edits);
        }
        if (!local)
        {
            ImGui::SameLine();
            const std::string scope = Str(v, "scope", "room");
            ImGui::SetNextItemWidth(80.0f);
            if (ImGui::BeginCombo("##scope", scope.c_str()))
            {
                for (const char* s : {"room", "tank"})
                {
                    if (ImGui::Selectable(s, scope == s) && scope != s)
                    {
                        m_doc.Set("change a variable's scope", edit::DocPointer(base + "/scope"), s);
                    }
                }
                ImGui::EndCombo();
            }
        }
        if (const auto t = script::ParseType(type); t && script::HasLiteral(*t))
        {
            edit::DocJson value =
                v.contains("default") ? v["default"] : edit::DocJson::parse(script::ZeroLiteral(*t).dump());
            ImGui::TextDisabled("Starts at");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (GraphLiteralWidget("##default", *t, {}, value))
            {
                m_doc.Apply("set a variable's start", {edit::DocEdit::Set(edit::DocPointer(base + "/default"), value)},
                            ItemToken());
            }
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (const auto d = TextField("##vdesc", Str(v, "description"), script::Limits{}.descriptionLength))
        {
            m_doc.Set("describe a variable", edit::DocPointer(base + "/description"), *d);
        }
        ImGui::PopID();
    }
    if (remove)
    {
        m_doc.Remove(local ? "delete a local" : "delete a variable",
                     edit::DocPointer(path + "/" + std::to_string(*remove)));
    }
    if (ImGui::Button(local ? "Add local" : "Add variable"))
    {
        // A local and a variable of the script can't share a name.
        std::set<std::string> used;
        const auto take = [&](const edit::DocJson& list)
        {
            for (const edit::DocJson& v : list)
            {
                used.insert(Str(v, "name"));
            }
        };
        take(List(m_doc.GetJson(), "variables"));
        for (const edit::DocJson& f : List(m_doc.GetJson(), "functions"))
        {
            take(List(f, "locals"));
        }
        std::string name = "value";
        for (int n = 2; used.count(name); ++n)
        {
            name = "value" + std::to_string(n);
        }
        edit::DocJson v{{"name", name}, {"type", "int"}};
        if (!local)
        {
            v["scope"] = "room";
        }
        const char* label = local ? "add a local" : "add a variable";
        if (Shown().Json().contains(key) && Shown().Json()[key].is_array())
        {
            m_doc.Insert(label, edit::DocPointer(path + "/-"), v);
        }
        else
        {
            m_doc.Set(label, edit::DocPointer(path), edit::DocJson::array({v}));
        }
    }
}

// ---------------------------------------------------------------------------
// Shared functions
// ---------------------------------------------------------------------------

bool Editor::InFunctionFile() const
{
    return InGraph() && edit::IsFunctionFile(m_doc.GetJson());
}

const char* Editor::OwnGraphName() const
{
    return InFunctionFile() ? "The file itself" : "Script's own graph";
}

// Function files as the checker asks for them: read again when they change.
script::ImportLoader Editor::FunctionFileLoader()
{
    return [this](const std::string& name, std::string& error) -> std::shared_ptr<const Json>
    {
        const auto file = script::ScriptPath(m_dataDir, script::FunctionFileName(name));
        std::error_code ec;
        const auto time = std::filesystem::last_write_time(file, ec);
        if (const auto it = m_functionFiles.find(name); !ec && it != m_functionFiles.end() && it->second.time == time)
        {
            return it->second.json;
        }
        auto json = script::ImportsFrom(m_dataDir)(name, error);
        if (json && !ec)
        {
            m_functionFiles[name] = {time, json};
        }
        return json;
    };
}

// The scripts there are, or the function files (by the name scripts import them by).
std::vector<std::string> Editor::ScriptFiles(bool functions) const
{
    std::vector<std::string> out;
    const auto dir = m_dataDir / "scripts";
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        if (it->path().extension() != ".json")
        {
            continue;
        }
        std::string name = it->path().lexically_relative(dir).replace_extension().generic_string();
        if (name.starts_with(script::FUNCTION_FOLDER) != functions)
        {
            continue;
        }
        if (functions)
        {
            name.erase(0, script::FUNCTION_FOLDER.size());
        }
        if (script::IsValidScriptName(name))
        {
            out.push_back(std::move(name));
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool Editor::OpenImport(const std::string& import, const std::string& function, const std::string& node)
{
    const std::string name = script::FunctionFileName(import);
    if (!InGraph() || GraphDebugKey() != name)
    {
        const auto file = script::ScriptPath(m_dataDir, name);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec))
        {
            SetStatus("There is no " + file.generic_string(), true);
            return false;
        }
        // Back to here, unless this has nowhere to be read from again.
        std::vector<GraphView::Return> back;
        if (InGraph() && !InFunctionFile() && !m_doc.Path().empty())
        {
            back = {{m_doc.Path(), m_graphView->name, m_graphView->function}};
        }
        else if (InGraph())
        {
            back = m_graphView->back;
        }
        if (!OpenScript(file, name))
        {
            return false;
        }
        m_graphView->back = std::move(back);
    }
    if (!function.empty() && !edit::FindGraphFunction(m_doc, function))
    {
        SetStatus(name + " has no function '" + function + "'", true);
        return false;
    }
    if (m_graphView->framed)
    {
        ShowGraphNode(function.empty() ? m_graphView->function : function, node);
    }
    else if (!function.empty())
    { // just opened: once it is laid out
        m_graphView->function = function;
        m_graphView->functionIndex = *edit::FindGraphFunction(m_doc, function);
        m_graphView->showFunction = function;
        m_graphView->showNode = node;
    }
    return true;
}

void Editor::BackFromImport()
{
    if (m_graphView->back.empty())
    {
        return;
    }
    std::vector<GraphView::Return> back = m_graphView->back;
    const GraphView::Return to = back.back();
    back.pop_back();
    if (!OpenScript(to.file, to.name))
    {
        return;
    }
    m_graphView->back = std::move(back);
    if (const auto i = edit::FindGraphFunction(m_doc, to.function))
    {
        m_graphView->function = to.function;
        m_graphView->functionIndex = *i;
    }
}

void Editor::NewFunctionFile()
{
    if (!OpenScript({}, "New shared functions"))
    {
        return;
    }
    std::string error;
    auto doc = edit::MapDocument::FromText(edit::BlankFunctionFile("New shared functions").dump(2), &error);
    doc->SetImportLoader(FunctionFileLoader());
    m_doc = std::move(*doc);
    SetStatus("A new function file: make a function, then save it in data/scripts/functions/");
}

// Moves a function to a file of its own. The file is written at once; the
// script's side is an edit like any other.
void Editor::ShareGraphFunction(const std::string& name)
{
    const std::string key = script::FunctionFileName(name);
    const auto file = script::ScriptPath(m_dataDir, key);
    std::error_code ec;
    if (std::filesystem::exists(file, ec))
    {
        SetStatus("There is already a " + key + ": rename the function, or import that", true);
        return;
    }
    const edit::SharedFunction shared = edit::ShareFunction(m_doc, name, name);
    if (!shared.edits.Ok())
    {
        SetStatus(shared.edits.error, true);
        return;
    }
    std::string error;
    std::filesystem::create_directories(file.parent_path(), ec);
    auto doc = edit::MapDocument::FromText(shared.file.dump(2), &error);
    if (!doc || !doc->Save(file, &error))
    {
        SetStatus("Could not write " + key + ": " + error, true);
        return;
    }
    const std::string from = GraphDebugKey();
    for (const std::string& f : shared.moved)
    {
        m_debugger.MoveFunction(from, key, f);
    }
    if (ApplyFunctionEdit("share a function", shared.edits))
    {
        TG_INFO("wrote {}", file.generic_string());
        SetStatus("Moved " + name + " to " + key + (shared.moved.size() > 1 ? ", with what it calls" : "") +
                  ". Save the script to use it.");
    }
}

// The function files a script imports; of a function file, the scripts that import it.
void Editor::InspectImports()
{
    GraphView& g = *m_graphView;
    if (InFunctionFile())
    {
        ImGui::SeparatorText("Imported by");
        for (const std::string& s : g.importers)
        {
            ImGui::BulletText("%s", s.c_str());
        }
        if (g.importers.empty())
        {
            ImGui::TextDisabled("No script yet");
        }
        ImGui::TextWrapped("Its functions see only their own inputs and locals, and each other.");
        return;
    }
    ImGui::SeparatorText("Shared functions");
    std::string open, remove, add;
    const std::vector<std::string> imports = edit::GraphImports(m_doc.GetJson());
    for (const std::string& i : imports)
    {
        ImGui::PushID(i.c_str());
        if (ImGui::SmallButton("Open"))
        {
            open = i;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Remove"))
        {
            remove = i;
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(i.c_str());
        ImGui::PopID();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##import", "Import..."))
    {
        if (ImGui::IsWindowAppearing())
        {
            g.functionFiles = ScriptFiles(true);
        }
        bool any = false;
        for (const std::string& f : g.functionFiles)
        {
            if (std::find(imports.begin(), imports.end(), f) == imports.end())
            {
                any = true;
                if (ImGui::Selectable(f.c_str()))
                {
                    add = f;
                }
            }
        }
        if (!any)
        {
            ImGui::TextDisabled("No other files in data/scripts/functions/");
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("Take in the functions of a file in data/scripts/functions/, to call like the script's own");
    }
    if (!add.empty())
    {
        ApplyFunctionEdit("import functions", edit::AddImport(m_doc, add));
    }
    else if (!remove.empty())
    {
        ApplyFunctionEdit("remove an import", edit::RemoveImport(m_doc, remove));
    }
    else if (!open.empty())
    {
        OpenImport(open, {});
    }
}

// ---------------------------------------------------------------------------
// Debugging in a function
// ---------------------------------------------------------------------------

std::string Editor::GraphBreakpoint(const std::string& node) const
{
    return script::BreakpointId(m_graphView->function, node);
}

std::map<std::string, Editor::ShownRun> Editor::ShownTrace() const
{
    const GraphView& g = *m_graphView;
    std::map<std::string, ShownRun> out;
    for (const auto& [id, run] : m_debugger.GetTrace(GraphDebugKey()))
    {
        if (run.place.function != g.function || (!g.debugCall.empty() && run.place.Call() != g.debugCall))
        {
            continue;
        }
        ShownRun& s = out[run.place.id];
        s.count += run.count;
        if (!s.latest || run.lastSeen >= s.lastSeen)
        {
            s.latest = &run;
            s.lastSeen = run.lastSeen;
        }
    }
    return out;
}

bool Editor::StoppedAt(const std::string& node) const
{
    const auto stop = m_debugger.GetStopIn(GraphDebugKey());
    const GraphView& g = *m_graphView;
    return stop && stop->function == g.function && stop->id == node &&
           (g.debugCall.empty() || stop->Call() == g.debugCall);
}

// The calls a paused function runs in, each a button to its node.
void Editor::DrawDebugCalls(const ScriptDebugClient::Script& script)
{
    const auto stop = m_debugger.GetStop(); // a copy: showing a node can change what is open
    if (!stop || stop->place.function.empty())
    {
        return;
    }
    ImGui::TextColored(PAUSED_COLOR, "In the function %s, called by", stop->place.function.c_str());
    const auto& calls = stop->place.calls;
    for (std::size_t i = calls.size(); i-- > 0;)
    {
        ImGui::PushID(static_cast<int>(i));
        ImGui::Bullet();
        ImGui::SameLine();
        if (ImGui::SmallButton(calls[i].second.c_str()))
        {
            ScriptDebugClient::Place at;
            at.function = calls[i].first;
            at.id = calls[i].second;
            at.calls.assign(calls.begin(), calls.begin() + static_cast<std::ptrdiff_t>(i));
            at.ownCalls = std::min(stop->place.ownCalls, i);
            if (!stop->place.import.empty() && i >= stop->place.ownCalls)
            {
                at.import = stop->place.import; // a call inside the function file
            }
            OpenDebugScript(script, at);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", calls[i].first.empty() ? "in the script's own graph"
                                                        : ("in " + calls[i].first).c_str());
        ImGui::PopID();
    }
}

} // namespace tg::editor
