// The node-graph editor: a script (data/scripts/**.json) drawn as nodes and
// links on a canvas that pans and zooms. Nodes come from the script
// registry (the Add panel, or a right click); links are drawn pin to pin and
// checked as they are drawn, with scriptc's checks; literals are edited on
// the pins or in the inspector; comments frame and move groups of nodes.
// Positions and comments are kept in the file, in fields the game ignores.
// While a script is open the map is parked, as when a prefab is edited.

#include "editor/Editor.h"

#include "core/FixedTimestep.h"
#include "core/Guid.h"
#include "core/Log.h"
#include "edit/EntityFields.h"
#include "editor/Placeable.h"
#include "sim/Defs.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <glm/common.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <set>
#include <unordered_set>

namespace tg::editor
{

namespace
{

constexpr const char* NODE_PREFIX = "node:";
constexpr const char* COMMENT_PREFIX = "comment:";
constexpr const char* LINK_PREFIX = "link:";
constexpr float MIN_ZOOM = 0.2f, MAX_ZOOM = 2.0f;
constexpr float SNAP_STEP = 16.0f;
constexpr float PIN_HIT = 8.0f;    // screen pixels
constexpr float CLICK_SLOP = 4.0f; // screen pixels

std::string NodeKey(const std::string& id)
{
    return NODE_PREFIX + id;
}

std::string CommentKey(std::size_t i)
{
    return COMMENT_PREFIX + std::to_string(i);
}

std::string LinkKey(std::size_t i)
{
    return LINK_PREFIX + std::to_string(i);
}

std::optional<std::string> NodeOf(const std::string& key)
{
    return key.rfind(NODE_PREFIX, 0) == 0 ? std::optional<std::string>(key.substr(std::strlen(NODE_PREFIX)))
                                          : std::nullopt;
}

std::optional<std::size_t> IndexAfter(const std::string& key, const char* prefix)
{
    if (key.rfind(prefix, 0) != 0)
    {
        return std::nullopt;
    }
    try
    {
        return static_cast<std::size_t>(std::stoul(key.substr(std::strlen(prefix))));
    }
    catch (...)
    {
        return std::nullopt;
    }
}

std::string Str(const edit::DocJson& j, const char* key, const std::string& fallback = {})
{
    return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : fallback;
}

const script::NodeDecl* DeclOf(const edit::DocJson& node)
{
    return script::FindNode(Str(node, "type"));
}

std::string VariableOf(const edit::DocJson& node)
{
    return node.is_object() && node.contains("settings") && node["settings"].is_object()
               ? Str(node["settings"], "variable")
               : std::string();
}

std::string TitleOf(const script::NodeDecl* decl, const edit::DocJson& node)
{
    if (!decl)
    {
        return Str(node, "type", "?");
    }
    if (decl->special == script::NodeSpecial::VARIABLE_GET)
    {
        return "Get " + (VariableOf(node).empty() ? std::string("?") : VariableOf(node));
    }
    if (decl->special == script::NodeSpecial::VARIABLE_SET)
    {
        return "Set " + (VariableOf(node).empty() ? std::string("?") : VariableOf(node));
    }
    return decl->title;
}

bool Matches(const std::string& text, const char* filter)
{
    if (!filter[0])
    {
        return true;
    }
    std::string a = text, b = filter;
    for (char& c : a)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    for (char& c : b)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return a.find(b) != std::string::npos;
}

// How well a title answers a search, for the node Enter adds: 3 the whole title, 2 its start,
// 1 a word's start, 0 elsewhere ("or" means Or, not For each).
int MatchRank(const std::string& title, const char* filter)
{
    std::string a = title, b = filter;
    for (char& c : a)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    for (char& c : b)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (b.empty())
    {
        return 0;
    }
    if (a == b)
    {
        return 3;
    }
    if (a.starts_with(b))
    {
        return 2;
    }
    return a.find(" " + b) != std::string::npos ? 1 : 0;
}

ImU32 TypeColor(script::ValueType t, float alpha = 1.0f)
{
    ImVec4 c;
    switch (t.base)
    {
    case script::BaseType::EXEC:
        c = {0.95f, 0.95f, 0.95f, 1};
        break;
    case script::BaseType::BOOL:
        c = {0.86f, 0.32f, 0.32f, 1};
        break;
    case script::BaseType::INT:
        c = {0.30f, 0.82f, 0.75f, 1};
        break;
    case script::BaseType::FLOAT:
        c = {0.55f, 0.88f, 0.35f, 1};
        break;
    case script::BaseType::VEC3:
        c = {0.98f, 0.80f, 0.25f, 1};
        break;
    case script::BaseType::STRING:
        c = {0.92f, 0.45f, 0.86f, 1};
        break;
    case script::BaseType::TANK:
        c = {0.98f, 0.58f, 0.22f, 1};
        break;
    case script::BaseType::TEAM:
        c = {0.40f, 0.70f, 1.00f, 1};
        break;
    case script::BaseType::FLAG:
        c = {1.00f, 0.55f, 0.62f, 1};
        break;
    case script::BaseType::ENTITY:
        c = {0.78f, 0.68f, 0.50f, 1};
        break;
    }
    c.w = alpha;
    return ImGui::ColorConvertFloat4ToU32(c);
}

ImU32 KindColor(const script::NodeDecl* decl)
{
    if (!decl)
    {
        return IM_COL32(110, 40, 40, 255);
    }
    switch (decl->kind)
    {
    case script::NodeKind::EVENT:
        return IM_COL32(150, 50, 45, 255);
    case script::NodeKind::HOOK:
        return IM_COL32(110, 60, 150, 255);
    case script::NodeKind::ACTION:
        return IM_COL32(45, 85, 140, 255);
    case script::NodeKind::FLOW:
        return IM_COL32(85, 85, 92, 255);
    case script::NodeKind::PURE_VALUE:
        return IM_COL32(50, 110, 70, 255);
    }
    return IM_COL32(80, 80, 80, 255);
}

ImVec2 Iv(glm::vec2 v)
{
    return {v.x, v.y};
}

glm::vec2 Gv(ImVec2 v)
{
    return {v.x, v.y};
}

// The variable types a script may declare.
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

float BezierDistance(glm::vec2 p, glm::vec2 a, glm::vec2 b, float bend)
{
    const glm::vec2 c1 = a + glm::vec2(bend, 0), c2 = b - glm::vec2(bend, 0);
    float best = FLT_MAX;
    for (int i = 0; i <= 24; ++i)
    {
        const float t = static_cast<float>(i) / 24.0f, u = 1.0f - t;
        const glm::vec2 q = u * u * u * a + 3.0f * u * u * t * c1 + 3.0f * u * t * t * c2 + t * t * t * b;
        best = std::min(best, glm::length(q - p));
    }
    return best;
}

} // namespace

// ---------------------------------------------------------------------------
// Opening and state
// ---------------------------------------------------------------------------

bool Editor::IsScriptJson(const edit::DocJson& json)
{
    return json.is_object() && json.contains("nodes") && !json.contains("entities");
}

void Editor::OpenScript(const std::filesystem::path& file, const std::string& name)
{
    std::string error;
    std::optional<edit::MapDocument> doc;
    std::error_code ec;
    if (!file.empty() && std::filesystem::exists(file, ec))
    {
        doc = edit::MapDocument::Load(file, &error);
        if (!doc)
        {
            SetStatus("Could not open the script: " + error, true);
            return;
        }
        if (!IsScriptJson(doc->GetJson()))
        {
            SetStatus(file.filename().string() + " is not a script", true);
            return;
        }
    }
    else
    {
        doc = edit::MapDocument::FromText(edit::BlankGraph(name).dump(2), &error);
        doc->SetPath(file);
    }
    if ((InGraph() || InModel()) && !ConfirmDiscard())
    {
        return;
    }

    GraphView view;
    view.name = name;
    // A map's script may name the map's entities: offer them, and check them.
    const edit::MapDocument& map = InGraph() || InModel() ? m_parked.back().doc : m_doc;
    if (map.GetJson().contains("entities"))
    {
        for (const edit::DocJson& e : map.Entities())
        {
            if (e.is_object() && e.contains("id") && e["id"].is_string())
            {
                view.entities.emplace_back(e["id"].get<std::string>(), Str(e, "name"));
            }
        }
    }
    view.checkEntities = name.rfind("maps/", 0) == 0 && !view.entities.empty();

    m_placing.reset();
    m_handleDrag.reset();
    if (!InGraph() && !InModel())
    {
        m_parked.push_back({std::move(m_doc), m_selection, m_camera, m_editingPrefab});
    }
    m_modelView.reset();
    m_doc = std::move(*doc);
    m_graphView = std::move(view);
    m_selection.clear();
    m_problems.clear();
    m_sceneRevision = ~0ull;
    m_checkedRevision = ~0ull;
    TG_INFO("editing script {}", file.empty() ? name : file.string());
    SetStatus("Editing script " + name);
}

void Editor::NewScript()
{
    OpenScript({}, "New script");
}

script::CheckOptions Editor::GraphCheckOptions() const
{
    script::CheckOptions options;
    if (m_graphView && m_graphView->checkEntities)
    {
        std::unordered_set<std::string> ids;
        for (const auto& [id, name] : m_graphView->entities)
        {
            ids.insert(id);
        }
        options.entityExists = [ids](const Guid& g)
        {
            return ids.count(g.ToString()) > 0;
        };
    }
    return options;
}

glm::vec2 Editor::GraphNodeSize(const script::NodeDecl* decl, const edit::DocJson& node) const
{
    const float f = ImGui::GetFontSize();
    const float header = f + 10.0f, row = f + 6.0f;
    float width = ImGui::CalcTextSize(TitleOf(decl, node).c_str()).x + 28.0f;
    if (!decl)
    {
        return {std::max(width, 140.0f), header + row};
    }
    const std::size_t rows = std::max(decl->inputs.size(), decl->outputs.size());
    for (std::size_t r = 0; r < rows; ++r)
    {
        float w = 36.0f;
        if (r < decl->inputs.size())
        {
            const script::PinDecl& p = decl->inputs[r];
            w += ImGui::CalcTextSize(p.name.c_str()).x;
            if (!p.type.IsExec() && script::HasLiteral(p.type))
            {
                w += 70.0f; // room for the value
            }
        }
        if (r < decl->outputs.size())
        {
            w += ImGui::CalcTextSize(decl->outputs[r].name.c_str()).x + 16.0f;
        }
        width = std::max(width, w);
    }
    return {std::max(width, 140.0f), header + row * static_cast<float>(rows) + 6.0f};
}

void Editor::RefreshGraph()
{
    GraphView& g = *m_graphView;
    if (!ImGui::GetCurrentContext() || ImGui::GetFrameCount() == 0)
    {
        return; // node sizes need the font, which a frame sets
    }
    if (!g.laidOut)
    {
        // Nodes the file doesn't place are laid out (written with the next save).
        g.laidOut = true;
        m_doc.ApplyAsLoaded(edit::LayoutUnplacedNodes(m_doc,
                                                      [&](const script::Node& n)
                                                      {
                                                          const auto i = edit::FindGraphNode(m_doc, n.id);
                                                          return GraphNodeSize(n.decl, i ? edit::GraphNodes(m_doc)[*i]
                                                                                         : edit::DocJson::object());
                                                      }));
    }
    if (g.checkedRevision == m_doc.Revision())
    {
        return;
    }
    g.checkedRevision = m_doc.Revision();
    g.checked = edit::CheckGraphDocument(m_doc, GraphCheckOptions());
    // Showing one event alone: what to hide (nothing, once the event is gone,
    // or the debugger wants to show a hidden node).
    g.hidden.clear();
    g.hiddenComments.clear();
    if (!g.focus.empty() && !edit::FindGraphNode(m_doc, g.focus))
    {
        g.focus.clear();
    }
    if (!g.focus.empty())
    {
        for (const std::string& id : edit::GraphHiddenBesides(m_doc, g.focus))
        {
            if (g.focusKnown.count(id))
            {
                g.hidden.insert(id);
            }
        }
    }
    if (!g.showNode.empty() && g.hidden.count(g.showNode))
    {
        g.focus.clear();
        g.hidden.clear();
    }
    g.boxes.clear();
    std::vector<std::pair<glm::vec2, glm::vec2>> hiddenBoxes;
    for (const edit::DocJson& n : edit::GraphNodes(m_doc))
    {
        const std::string id = Str(n, "id");
        if (id.empty())
        {
            continue;
        }
        if (g.hidden.count(id))
        {
            const glm::vec2 at = edit::PositionOf(n.value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
            hiddenBoxes.emplace_back(at, at + GraphNodeSize(DeclOf(n), n));
            continue;
        }
        const glm::vec2 at = edit::PositionOf(n.value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
        g.boxes[id] = {at, GraphNodeSize(DeclOf(n), n)};
    }
    // A comment framing only hidden nodes is hidden with them.
    if (!g.hidden.empty() && m_doc.GetJson().contains("comments") && m_doc.GetJson()["comments"].is_array())
    {
        const edit::DocJson& comments = m_doc.GetJson()["comments"];
        for (std::size_t i = 0; i < comments.size(); ++i)
        {
            const glm::vec2 p =
                edit::PositionOf(comments[i].value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
            const glm::vec2 s =
                edit::PositionOf(comments[i].value("size", edit::DocJson())).value_or(glm::vec2(200.0f));
            const auto inside = [&](glm::vec2 lo, glm::vec2 hi)
            {
                return lo.x >= p.x && lo.y >= p.y && hi.x <= p.x + s.x && hi.y <= p.y + s.y;
            };
            bool anyHidden = false, anyShown = false;
            for (const auto& [lo, hi] : hiddenBoxes)
            {
                anyHidden = anyHidden || inside(lo, hi);
            }
            for (const auto& [id, box] : g.boxes)
            {
                anyShown = anyShown || inside(box.first, box.first + box.second);
            }
            if (anyHidden && !anyShown)
            {
                g.hiddenComments.insert(i);
            }
        }
    }
    g.verdictFor.clear();
    // Problems: as the game would load it.
    std::vector<edit::Problem> problems;
    for (const script::Diagnostic& d : g.checked.diagnostics)
    {
        std::string text = d.message;
        if (!d.pin.empty())
        {
            text = "pin '" + d.pin + "': " + text;
        }
        if (!d.node.empty())
        {
            text = "node '" + d.node + "' " + text;
        }
        problems.push_back({d.severity == script::Diagnostic::Severity::FAILURE, text,
                            d.node.empty() ? std::nullopt : edit::FindGraphNode(m_doc, d.node)});
    }
    m_problems = std::move(problems);
    m_sceneError.clear();
    // Drop selections that no longer exist.
    std::erase_if(m_selection,
                  [&](const std::string& key)
                  {
                      if (const auto id = NodeOf(key))
                      {
                          return !g.boxes.count(*id);
                      }
                      if (const auto c = IndexAfter(key, COMMENT_PREFIX))
                      {
                          return !m_doc.GetJson().contains("comments") || *c >= m_doc.GetJson()["comments"].size() ||
                                 g.hiddenComments.count(*c);
                      }
                      if (const auto l = IndexAfter(key, LINK_PREFIX))
                      {
                          const edit::DocJson& links = edit::GraphLinks(m_doc);
                          if (*l >= links.size())
                          {
                              return true;
                          }
                          const auto from = edit::ParseGraphPin(Str(links[*l], "from")),
                                     to = edit::ParseGraphPin(Str(links[*l], "to"));
                          return (from && g.hidden.count(from->node)) || (to && g.hidden.count(to->node));
                      }
                      return true;
                  });
}

void Editor::SetGraphFocus(const std::string& root)
{
    GraphView& g = *m_graphView;
    g.focus = root;
    g.focusKnown.clear();
    for (const edit::DocJson& n : edit::GraphNodes(m_doc))
    {
        g.focusKnown.insert(Str(n, "id"));
    }
    g.checkedRevision = ~0ull; // the boxes again, without what is hidden
    RefreshGraph();
    FrameGraph(false);
    if (!root.empty())
    {
        const auto i = edit::FindGraphNode(m_doc, root);
        const std::string title = i ? TitleOf(DeclOf(edit::GraphNodes(m_doc)[*i]), edit::GraphNodes(m_doc)[*i]) : root;
        SetStatus("Showing only " + title + std::format(" ({} nodes hidden)", g.hidden.size()));
    }
    else
    {
        SetStatus("Showing every event");
    }
}

std::vector<std::string> Editor::SelectedGraphNodes() const
{
    std::vector<std::string> out;
    for (const std::string& key : m_selection)
    {
        if (const auto id = NodeOf(key))
        {
            out.push_back(*id);
        }
    }
    return out;
}

bool Editor::ApplyGraph(const std::string& label, const edit::GraphEdits& edits, std::uint64_t token)
{
    if (!edits.Ok())
    {
        SetStatus(edits.error, true);
        return false;
    }
    return m_doc.Apply(label, edits.edits, token);
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

void Editor::PlaceGraphNode(const std::string& what, glm::vec2 at, const std::optional<edit::GraphPin>& linkFrom)
{
    // "var.get:streak" names a variable node and its variable.
    std::string type = what, variable;
    if (const auto colon = what.find(':'); colon != std::string::npos)
    {
        type = what.substr(0, colon);
        variable = what.substr(colon + 1);
    }
    std::string id;
    if (m_snap)
    {
        at = glm::round(at / SNAP_STEP) * SNAP_STEP;
    }
    const edit::GraphEdits add = edit::AddGraphNode(m_doc, type, at, &id, variable);
    if (!add.Ok())
    {
        SetStatus(add.error, true);
        return;
    }
    std::vector<edit::DocEdit> edits = add.edits;
    // Dropped from a link: joined to the first pin that takes it.
    if (linkFrom)
    {
        edit::MapDocument scratch = m_doc;
        scratch.Apply("", add.edits);
        const script::NodeDecl* decl = script::FindNode(type);
        std::vector<std::string> pins;
        for (const auto& p : decl->inputs)
        {
            pins.push_back(p.name);
        }
        for (const auto& p : decl->outputs)
        {
            pins.push_back(p.name);
        }
        for (const std::string& pin : pins)
        {
            const edit::GraphEdits link = edit::LinkGraphPins(scratch, *linkFrom, {id, pin}, GraphCheckOptions());
            if (link.Ok())
            {
                edits.insert(edits.end(), link.edits.begin(), link.edits.end());
                break;
            }
        }
    }
    const script::NodeDecl* decl = script::FindNode(type);
    if (m_doc.Apply("add " + (decl ? decl->title : type), edits))
    {
        m_selection = {NodeKey(id)};
        SetStatus("Added " + (decl ? decl->title : type));
    }
}

void Editor::DeleteGraphSelection()
{
    std::vector<edit::DocEdit> edits;
    const auto nodes = SelectedGraphNodes();
    std::vector<std::size_t> links, comments;
    for (const std::string& key : m_selection)
    {
        if (const auto l = IndexAfter(key, LINK_PREFIX))
        {
            links.push_back(*l);
        }
        if (const auto c = IndexAfter(key, COMMENT_PREFIX))
        {
            comments.push_back(*c);
        }
    }
    // Links by index first (a node's removal takes its own), then nodes, then comments.
    if (!links.empty())
    {
        const edit::GraphEdits e = edit::UnlinkGraph(m_doc, links);
        edits.insert(edits.end(), e.edits.begin(), e.edits.end());
    }
    if (!nodes.empty())
    {
        edit::MapDocument scratch = m_doc;
        scratch.Apply("", edits);
        const edit::GraphEdits e = edit::RemoveGraphNodes(scratch, nodes);
        edits.insert(edits.end(), e.edits.begin(), e.edits.end());
    }
    std::sort(comments.rbegin(), comments.rend());
    for (const std::size_t c : comments)
    {
        edits.push_back(edit::DocEdit::Remove(edit::DocPointer("/comments/" + std::to_string(c))));
    }
    if (edits.empty())
    {
        return;
    }
    const std::size_t n = m_selection.size();
    if (m_doc.Apply(n == 1 ? "delete" : std::format("delete {} items", n), edits))
    {
        m_selection.clear();
        SetStatus(n == 1 ? "Deleted" : std::format("Deleted {} items", n));
    }
}

void Editor::DuplicateGraphSelection()
{
    std::vector<std::string> copies;
    const edit::GraphEdits e = edit::DuplicateGraphNodes(m_doc, SelectedGraphNodes(), {32, 32}, &copies);
    if (!e.Ok())
    {
        return;
    }
    if (m_doc.Apply(copies.size() == 1 ? "duplicate a node" : "duplicate nodes", e.edits))
    {
        m_selection.clear();
        for (const std::string& id : copies)
        {
            m_selection.push_back(NodeKey(id));
        }
        SetStatus("Duplicated");
    }
}

void Editor::SelectAllGraph()
{
    m_selection.clear();
    for (const auto& [id, box] : m_graphView->boxes)
    {
        m_selection.push_back(NodeKey(id));
    }
}

void Editor::CenterGraphOn(const std::string& node)
{
    GraphView& g = *m_graphView;
    const auto it = g.boxes.find(node);
    if (it == g.boxes.end())
    {
        return;
    }
    m_selection = {NodeKey(node)};
    const glm::vec2 view = glm::max(m_viewMax - m_viewMin, glm::vec2(64.0f));
    g.zoom = std::max(g.zoom, 0.6f);
    g.pan = it->second.first + it->second.second * 0.5f - view * 0.5f / g.zoom;
}

void Editor::FrameGraph(bool selectionOnly)
{
    GraphView& g = *m_graphView;
    const auto selected = SelectedGraphNodes();
    glm::vec2 lo{FLT_MAX}, hi{-FLT_MAX};
    for (const auto& [id, box] : g.boxes)
    {
        if (selectionOnly && !selected.empty() && std::find(selected.begin(), selected.end(), id) == selected.end())
        {
            continue;
        }
        lo = glm::min(lo, box.first);
        hi = glm::max(hi, box.first + box.second);
    }
    const glm::vec2 view = glm::max(m_viewMax - m_viewMin, glm::vec2(64.0f));
    if (lo.x > hi.x)
    { // nothing to frame
        g.zoom = 1.0f;
        g.pan = -view * 0.5f;
        return;
    }
    const glm::vec2 size = hi - lo + glm::vec2(80.0f);
    g.zoom = std::clamp(std::min(view.x / size.x, view.y / size.y), MIN_ZOOM, 1.0f);
    g.pan = (lo + hi) * 0.5f - view * 0.5f / g.zoom;
}

// ---------------------------------------------------------------------------
// The canvas
// ---------------------------------------------------------------------------

void Editor::DrawGraphToolbar()
{
    ImGui::SetCursorPos(ImVec2(6.0f, ImGui::GetCursorPosY() + 4.0f));
    ImGui::BeginGroup();
    if (!m_parked.empty())
    {
        if (ImGui::Button("< Back to the map"))
        {
            BackToMap();
        }
        ImGui::SameLine();
    }
    if (ImGui::Button("Frame"))
    {
        FrameGraph(true);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("Frame the selection, or everything (F)");
    }
    ImGui::SameLine();
    if (ImGui::Button("Whole graph"))
    {
        FrameGraph(false);
    }
    ImGui::SameLine();
    if (ImGui::Button(std::format("{}%###zoom", static_cast<int>(std::round(m_graphView->zoom * 100.0f))).c_str()))
    {
        m_graphView->zoom = 1.0f;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("Zoom (click for 100%%)");
    }
    ImGui::SameLine(0.0f, 18.0f);
    {
        // Show one event or hook alone.
        GraphView& g = *m_graphView;
        std::string current = "Every event";
        std::vector<std::pair<std::string, std::string>> roots; // id, shown
        for (const edit::DocJson& n : edit::GraphNodes(m_doc))
        {
            const script::NodeDecl* d = DeclOf(n);
            if (!d || (d->kind != script::NodeKind::EVENT && d->kind != script::NodeKind::HOOK))
            {
                continue;
            }
            const std::string id = Str(n, "id");
            roots.emplace_back(id, TitleOf(d, n) == id ? id : TitleOf(d, n) + " (" + id + ")");
            if (id == g.focus)
            {
                current = roots.back().second;
            }
        }
        ImGui::SetNextItemWidth(std::min(ImGui::CalcTextSize(current.c_str()).x + 40.0f, 260.0f));
        if (ImGui::BeginCombo("##focus", current.c_str()))
        {
            if (ImGui::Selectable("Every event", g.focus.empty()))
            {
                SetGraphFocus({});
            }
            for (const auto& [id, shown] : roots)
            {
                if (ImGui::Selectable((shown + "##" + id).c_str(), g.focus == id))
                {
                    SetGraphFocus(id);
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Show one event or hook alone, hiding the nodes of the others\n"
                              "(also: right click it in the outliner)");
        }
        if (!g.focus.empty())
        {
            ImGui::SameLine();
            if (ImGui::Button("Show all"))
            {
                SetGraphFocus({});
            }
        }
    }
    ImGui::SameLine(0.0f, 18.0f);
    ImGui::Checkbox("Snap", &m_snap);
    ImGui::SameLine(0.0f, 18.0f);
    if (ImGui::Button("Comment"))
    {
        // Around the selected nodes, or in the middle of the view.
        const GraphView& g = *m_graphView;
        glm::vec2 lo{FLT_MAX}, hi{-FLT_MAX};
        for (const std::string& id : SelectedGraphNodes())
        {
            if (const auto it = g.boxes.find(id); it != g.boxes.end())
            {
                lo = glm::min(lo, it->second.first);
                hi = glm::max(hi, it->second.first + it->second.second);
            }
        }
        if (lo.x > hi.x)
        {
            const glm::vec2 centre = g.pan + (m_viewMax - m_viewMin) * 0.5f / g.zoom;
            lo = centre - glm::vec2(160, 100);
            hi = centre + glm::vec2(160, 100);
        }
        else
        {
            lo -= glm::vec2(24, 48);
            hi += glm::vec2(24, 24);
        }
        edit::DocJson c{
            {"text", "Comment"}, {"position", edit::PositionJson(lo)}, {"size", edit::PositionJson(hi - lo)}};
        const std::size_t index = m_doc.GetJson().contains("comments") ? m_doc.GetJson()["comments"].size() : 0;
        const bool ok = index == 0
                            ? m_doc.Set("add a comment", edit::DocPointer("/comments"), edit::DocJson::array({c}))
                            : m_doc.Insert("add a comment", edit::DocPointer("/comments/-"), c);
        if (ok)
        {
            m_selection = {CommentKey(index)};
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("A comment frame around the selected nodes: moving it moves what is inside");
    }
    ImGui::SameLine(0.0f, 18.0f);
    const auto& checked = m_graphView->checked;
    if (checked.Errors() > 0)
    {
        ImGui::TextColored(ImVec4(1.0f, 0.48f, 0.42f, 1.0f), "%zu error%s", checked.Errors(),
                           checked.Errors() == 1 ? "" : "s");
    }
    else
    {
        ImGui::TextColored(ImVec4(0.48f, 0.89f, 0.58f, 1.0f), "Loads");
    }
    if (checked.Warnings() > 0)
    {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.91f, 0.76f, 0.35f, 1.0f), "%zu warning%s", checked.Warnings(),
                           checked.Warnings() == 1 ? "" : "s");
    }
    if (m_debugger.GetState() == ScriptDebugClient::State::ATTACHED)
    { // the script debugger
        ImGui::SameLine(0.0f, 18.0f);
        if (m_debugger.GetStop())
        {
            ImGui::TextColored(ImVec4(1.0f, 0.83f, 0.3f, 1.0f), "Paused");
        }
        else
        {
            ImGui::TextDisabled("Debugging %s", m_debugger.GetRoom().c_str());
        }
        ImGui::SameLine();
        DrawDebugControls(true);
    }
    ImGui::EndGroup();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f);
}

void Editor::DrawGraphCanvas()
{
    GraphView& g = *m_graphView;
    RefreshGraph();
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 size(std::max(avail.x, 8.0f), std::max(avail.y, 8.0f));
    ImGui::InvisibleButton("##canvas", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    m_viewMin = Gv(origin);
    m_viewMax = m_viewMin + Gv(size);
    m_viewHovered = hovered;
    // Framed once the docked layout has settled (its first frames move things about).
    if (!g.framed && ++g.framesShown >= 3)
    {
        g.framed = true;
        FrameGraph(false);
    }
    if (g.framed && !g.showNode.empty() && g.boxes.count(g.showNode))
    {
        CenterGraphOn(g.showNode);
        g.showNode.clear();
    }
    const glm::vec2 mouse = Gv(io.MousePos);
    const float zoom = g.zoom;
    const auto toScreen = [&](glm::vec2 p)
    {
        return m_viewMin + (p - g.pan) * zoom;
    };
    const auto toCanvas = [&](glm::vec2 s)
    {
        return g.pan + (s - m_viewMin) / zoom;
    };
    const float font = ImGui::GetFontSize();
    const float header = font + 10.0f, rowH = font + 6.0f;

    // Dropped from the Add panel.
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(PLACEABLE_PAYLOAD))
        {
            if (payload->DataSize == sizeof(PlaceablePayload))
            {
                const auto* p = static_cast<const PlaceablePayload*>(payload->Data);
                if (std::strcmp(p->kind, "node") == 0)
                {
                    PlaceGraphNode(p->name, toCanvas(mouse));
                }
            }
        }
        ImGui::EndDragDropTarget();
    }

    // The nodes as drawn: the document's, with the checker's types.
    struct DrawNode
    {
        std::string id;
        const script::NodeDecl* decl = nullptr;
        const script::Node* checked = nullptr;
        const edit::DocJson* json = nullptr;
        glm::vec2 pos{0.0f}, size{0.0f};
    };
    std::vector<DrawNode> nodes;
    for (const edit::DocJson& n : edit::GraphNodes(m_doc))
    {
        const std::string id = Str(n, "id");
        const auto box = g.boxes.find(id);
        if (box == g.boxes.end())
        {
            continue;
        }
        DrawNode d;
        d.id = id;
        d.decl = DeclOf(n);
        const int ci = g.checked.graph.FindNode(id);
        d.checked = ci >= 0 ? &g.checked.graph.nodes[static_cast<std::size_t>(ci)] : nullptr;
        d.json = &n;
        d.pos = edit::PositionOf(n.value("position", edit::DocJson())).value_or(box->second.first);
        d.size = box->second.second;
        nodes.push_back(std::move(d));
    }
    const auto findDraw = [&](const std::string& id) -> const DrawNode*
    {
        for (const DrawNode& d : nodes)
        {
            if (d.id == id)
            {
                return &d;
            }
        }
        return nullptr;
    };
    const auto pinType = [&](const DrawNode& d, bool output, std::size_t i)
    {
        if (d.checked && d.checked->decl)
        {
            return output ? d.checked->OutputType(i) : d.checked->InputType(i);
        }
        return output ? d.decl->outputs[i].type : d.decl->inputs[i].type;
    };
    const auto pinAt = [&](const DrawNode& d, bool output, std::size_t i)
    {
        return toScreen(d.pos + glm::vec2(output ? d.size.x : 0.0f, header + rowH * (static_cast<float>(i) + 0.5f)));
    };
    // Which pins have links.
    std::set<std::string> linked;
    const edit::DocJson& links = edit::GraphLinks(m_doc);
    for (const edit::DocJson& l : links)
    {
        linked.insert(Str(l, "from"));
        linked.insert(Str(l, "to"));
    }
    const auto selected = [&](const std::string& key)
    {
        return std::find(m_selection.begin(), m_selection.end(), key) != m_selection.end();
    };
    const edit::DocJson& comments = m_doc.GetJson().contains("comments") && m_doc.GetJson()["comments"].is_array()
                                        ? m_doc.GetJson()["comments"]
                                        : edit::DocJson::array();

    // What is under the mouse.
    struct Hit
    {
        enum class Kind
        {
            NONE,
            PIN,
            LITERAL,
            NODE,
            COMMENT_HEADER,
            COMMENT_CORNER,
            LINK
        } kind = Kind::NONE;
        std::string node, pin;
        bool output = false;
        std::size_t index = 0;
    };
    const auto hitTest = [&]()
    {
        Hit h;
        for (auto it = nodes.rbegin(); it != nodes.rend(); ++it)
        {
            const DrawNode& d = *it;
            if (!d.decl)
            {
                continue;
            }
            for (std::size_t i = 0; i < d.decl->inputs.size(); ++i)
            {
                if (glm::length(pinAt(d, false, i) - mouse) < PIN_HIT)
                {
                    return Hit{Hit::Kind::PIN, d.id, d.decl->inputs[i].name, false, 0};
                }
            }
            for (std::size_t i = 0; i < d.decl->outputs.size(); ++i)
            {
                if (glm::length(pinAt(d, true, i) - mouse) < PIN_HIT)
                {
                    return Hit{Hit::Kind::PIN, d.id, d.decl->outputs[i].name, true, 0};
                }
            }
        }
        for (auto it = nodes.rbegin(); it != nodes.rend(); ++it)
        {
            const DrawNode& d = *it;
            const glm::vec2 lo = toScreen(d.pos), hi = toScreen(d.pos + d.size);
            if (mouse.x < lo.x || mouse.y < lo.y || mouse.x > hi.x || mouse.y > hi.y)
            {
                continue;
            }
            // A literal: the value written after an unlinked input's name.
            if (d.decl && zoom >= 0.45f)
            {
                for (std::size_t i = 0; i < d.decl->inputs.size(); ++i)
                {
                    const script::PinDecl& p = d.decl->inputs[i];
                    const glm::vec2 at = pinAt(d, false, i);
                    const float start = at.x + (12.0f + ImGui::CalcTextSize(p.name.c_str()).x + 6.0f) * zoom;
                    if (!p.type.IsExec() && script::HasLiteral(pinType(d, false, i)) &&
                        !linked.count(d.id + "." + p.name) && std::abs(mouse.y - at.y) < rowH * zoom * 0.5f &&
                        mouse.x >= start && mouse.x < start + 70.0f * zoom)
                    {
                        return Hit{Hit::Kind::LITERAL, d.id, p.name, false, 0};
                    }
                }
            }
            return Hit{Hit::Kind::NODE, d.id, {}, false, 0};
        }
        for (std::size_t i = comments.size(); i-- > 0;)
        {
            if (g.hiddenComments.count(i))
            {
                continue;
            }
            const glm::vec2 p =
                edit::PositionOf(comments[i].value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
            const glm::vec2 s =
                edit::PositionOf(comments[i].value("size", edit::DocJson())).value_or(glm::vec2(200.0f));
            const glm::vec2 lo = toScreen(p), hi = toScreen(p + s);
            if (glm::length(mouse - hi) < 12.0f)
            {
                return Hit{Hit::Kind::COMMENT_CORNER, {}, {}, false, i};
            }
            if (mouse.x >= lo.x && mouse.x <= hi.x && mouse.y >= lo.y && mouse.y <= lo.y + (font + 10.0f) * zoom)
            {
                return Hit{Hit::Kind::COMMENT_HEADER, {}, {}, false, i};
            }
        }
        for (std::size_t i = 0; i < links.size(); ++i)
        {
            const auto from = edit::ParseGraphPin(Str(links[i], "from"));
            const auto to = edit::ParseGraphPin(Str(links[i], "to"));
            const DrawNode* a = from ? findDraw(from->node) : nullptr;
            const DrawNode* b = to ? findDraw(to->node) : nullptr;
            if (!a || !b || !a->decl || !b->decl)
            {
                continue;
            }
            const int op = a->decl->OutputIndex(from->pin), ip = b->decl->InputIndex(to->pin);
            if (op < 0 || ip < 0)
            {
                continue;
            }
            const glm::vec2 pa = pinAt(*a, true, static_cast<std::size_t>(op)),
                            pb = pinAt(*b, false, static_cast<std::size_t>(ip));
            if (BezierDistance(mouse, pa, pb, std::max(40.0f, std::abs(pb.x - pa.x) * 0.5f)) < 5.0f)
            {
                return Hit{Hit::Kind::LINK, {}, {}, false, i};
            }
        }
        return h;
    };
    const Hit hit = hovered || g.linking || g.pressed ? hitTest() : Hit{};

    // Zoom about the mouse; pan with the right or middle button.
    if (hovered && io.MouseWheel != 0.0f)
    {
        const glm::vec2 before = toCanvas(mouse);
        g.zoom = std::clamp(g.zoom * std::pow(1.15f, io.MouseWheel), MIN_ZOOM, MAX_ZOOM);
        g.pan = before - (mouse - m_viewMin) / g.zoom;
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
    {
        g.rightPressAt = mouse;
    }
    if (ImGui::IsMouseDown(ImGuiMouseButton_Right) && ImGui::IsItemActive() &&
        (g.panning || glm::length(mouse - g.rightPressAt) > CLICK_SLOP))
    {
        g.panning = true;
    }
    if ((g.panning && ImGui::IsMouseDown(ImGuiMouseButton_Right)) ||
        (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Middle)))
    {
        g.pan -= Gv(io.MouseDelta) / g.zoom;
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right))
    {
        if (!g.panning && hovered)
        { // a right click: the palette here
            g.openPalette = true;
            g.paletteAt = toCanvas(mouse);
            g.paletteFrom.reset();
        }
        g.panning = false;
    }

    // Left button: pins link, nodes select and move, the empty canvas box-selects.
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        g.pressed = true;
        g.pressAt = mouse;
        g.pressHit.clear();
        const bool ctrl = io.KeyCtrl || io.KeyShift;
        switch (hit.kind)
        {
        case Hit::Kind::PIN:
            if (io.KeyAlt)
            {
                ApplyGraph("break links", edit::UnlinkGraphPin(m_doc, {hit.node, hit.pin}));
                g.pressed = false;
            }
            else
            {
                g.linking = edit::GraphPin{hit.node, hit.pin};
            }
            break;
        case Hit::Kind::LITERAL:
            g.literalPin = edit::GraphPin{hit.node, hit.pin};
            g.openLiteral = true;
            m_selection = {NodeKey(hit.node)};
            g.pressed = false;
            break;
        case Hit::Kind::NODE:
        case Hit::Kind::COMMENT_HEADER:
        {
            const std::string key = hit.kind == Hit::Kind::NODE ? NodeKey(hit.node) : CommentKey(hit.index);
            if (ctrl)
            {
                if (selected(key))
                {
                    std::erase(m_selection, key);
                }
                else
                {
                    m_selection.push_back(key);
                }
            }
            else if (!selected(key))
            {
                m_selection = {key};
            }
            g.pressHit = key;
            // What moves: the selected nodes and comments, and the nodes inside those comments.
            GraphView::Drag drag;
            drag.token = m_nextToken++;
            drag.mouseStart = mouse;
            std::set<std::string> moving;
            for (const std::string& k : m_selection)
            {
                if (const auto id = NodeOf(k))
                {
                    moving.insert(*id);
                }
                if (const auto c = IndexAfter(k, COMMENT_PREFIX); c && *c < comments.size())
                {
                    const glm::vec2 p =
                        edit::PositionOf(comments[*c].value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
                    const glm::vec2 s =
                        edit::PositionOf(comments[*c].value("size", edit::DocJson())).value_or(glm::vec2(0.0f));
                    drag.comments.emplace_back(*c, p);
                    for (const DrawNode& d : nodes)
                    {
                        if (d.pos.x >= p.x && d.pos.y >= p.y && d.pos.x + d.size.x <= p.x + s.x &&
                            d.pos.y + d.size.y <= p.y + s.y)
                        {
                            moving.insert(d.id);
                        }
                    }
                }
            }
            for (const DrawNode& d : nodes)
            {
                if (moving.count(d.id))
                {
                    drag.nodes.emplace_back(d.id, d.pos);
                }
            }
            g.drag = std::move(drag);
            break;
        }
        case Hit::Kind::COMMENT_CORNER:
        {
            m_selection = {CommentKey(hit.index)};
            GraphView::Drag drag;
            drag.token = m_nextToken++;
            drag.mouseStart = mouse;
            drag.resizing = hit.index;
            drag.sizeStart =
                edit::PositionOf(comments[hit.index].value("size", edit::DocJson())).value_or(glm::vec2(200.0f));
            g.drag = std::move(drag);
            break;
        }
        case Hit::Kind::LINK:
        {
            const std::string key = LinkKey(hit.index);
            if (ctrl && selected(key))
            {
                std::erase(m_selection, key);
            }
            else if (ctrl)
            {
                m_selection.push_back(key);
            }
            else
            {
                m_selection = {key};
            }
            g.pressed = false;
            break;
        }
        case Hit::Kind::NONE:
            if (m_placing && m_placing->kind == "node")
            {
                PlaceGraphNode(m_placing->name, toCanvas(mouse));
                if (!io.KeyShift)
                {
                    m_placing.reset();
                }
                g.pressed = false;
            }
            else
            {
                if (!ctrl)
                {
                    m_selection.clear();
                }
                g.boxSelecting = true;
            }
            break;
        }
    }
    if (g.drag && ImGui::IsMouseDown(ImGuiMouseButton_Left) && glm::length(mouse - g.drag->mouseStart) > CLICK_SLOP)
    {
        const glm::vec2 delta = (mouse - g.drag->mouseStart) / zoom;
        if (g.drag->resizing)
        {
            glm::vec2 s = glm::max(g.drag->sizeStart + delta, glm::vec2(80.0f, 60.0f));
            if (m_snap)
            {
                s = glm::round(s / SNAP_STEP) * SNAP_STEP;
            }
            m_doc.Apply(
                "resize a comment",
                {edit::DocEdit::Set(edit::DocPointer("/comments/" + std::to_string(*g.drag->resizing) + "/size"),
                                    edit::PositionJson(s))},
                g.drag->token);
        }
        else
        {
            // The node under the mouse snaps; the others keep their places around it.
            glm::vec2 snapped = delta;
            if (m_snap && !g.drag->nodes.empty())
            {
                glm::vec2 anchor = g.drag->nodes.front().second;
                for (const auto& [id, p] : g.drag->nodes)
                {
                    if (NodeKey(id) == g.pressHit)
                    {
                        anchor = p;
                    }
                }
                snapped = glm::round((anchor + delta) / SNAP_STEP) * SNAP_STEP - anchor;
            }
            std::vector<std::pair<std::string, glm::vec2>> moved;
            for (const auto& [id, p] : g.drag->nodes)
            {
                moved.emplace_back(id, p + snapped);
            }
            std::vector<edit::DocEdit> edits = edit::MoveGraphNodes(m_doc, moved).edits;
            for (const auto& [c, p] : g.drag->comments)
            {
                edits.push_back(edit::DocEdit::Set(edit::DocPointer("/comments/" + std::to_string(c) + "/position"),
                                                   edit::PositionJson(p + snapped)));
            }
            if (snapped != g.drag->applied)
            {
                g.drag->applied = snapped;
                m_doc.Apply(g.drag->nodes.size() + g.drag->comments.size() == 1 ? "move" : "move nodes", edits,
                            g.drag->token);
            }
        }
    }
    // Linking: the verdict on the pin under the mouse, worked out once per pin.
    if (g.linking && hit.kind == Hit::Kind::PIN)
    {
        const std::string key = hit.node + "." + hit.pin;
        if (g.verdictFor != key)
        {
            g.verdictFor = key;
            g.verdict = edit::LinkGraphPins(m_doc, *g.linking, {hit.node, hit.pin}, GraphCheckOptions());
        }
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
    {
        if (g.linking)
        {
            if (hit.kind == Hit::Kind::PIN && !(hit.node == g.linking->node && hit.pin == g.linking->pin))
            {
                if (g.verdict.Ok() && g.verdictFor == hit.node + "." + hit.pin)
                {
                    if (m_doc.Apply("link", g.verdict.edits))
                    {
                        SetStatus("Linked " + g.linking->Text() + " to " + hit.node + "." + hit.pin);
                    }
                }
                else
                {
                    SetStatus("Can't link: " + g.verdict.error, true);
                }
            }
            else if (hit.kind == Hit::Kind::NONE && hovered)
            { // dropped on nothing: add a node there
                g.openPalette = true;
                g.paletteAt = toCanvas(mouse);
                g.paletteFrom = g.linking;
            }
            g.linking.reset();
            g.verdictFor.clear();
        }
        if (g.boxSelecting)
        {
            const glm::vec2 a = glm::min(g.pressAt, mouse), b = glm::max(g.pressAt, mouse);
            if (glm::length(b - a) > CLICK_SLOP)
            {
                for (const DrawNode& d : nodes)
                {
                    const glm::vec2 lo = toScreen(d.pos), hi = toScreen(d.pos + d.size);
                    if (lo.x <= b.x && hi.x >= a.x && lo.y <= b.y && hi.y >= a.y && !selected(NodeKey(d.id)))
                    {
                        m_selection.push_back(NodeKey(d.id));
                    }
                }
            }
        }
        if (g.drag && g.drag->token && m_doc.UndoLabel().size())
        {
            m_checkedRevision = ~0ull;
        }
        g.drag.reset();
        g.boxSelecting = false;
        g.pressed = false;
    }
    if (g.linking && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    {
        g.linking.reset();
        g.verdictFor.clear();
    }

    // Drawing.
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(30, 32, 36, 255));
    // The grid.
    for (const float step : {SNAP_STEP * 4.0f, SNAP_STEP * 16.0f})
    {
        if (step * zoom < 10.0f)
        {
            continue;
        }
        const ImU32 col = step > SNAP_STEP * 4.0f ? IM_COL32(60, 63, 70, 255) : IM_COL32(42, 44, 50, 255);
        const glm::vec2 start = glm::floor(g.pan / step) * step;
        for (float x = start.x; toScreen({x, 0}).x < m_viewMax.x; x += step)
        {
            draw->AddLine(ImVec2(toScreen({x, 0}).x, origin.y), ImVec2(toScreen({x, 0}).x, origin.y + size.y), col);
        }
        for (float y = start.y; toScreen({0, y}).y < m_viewMax.y; y += step)
        {
            draw->AddLine(ImVec2(origin.x, toScreen({0, y}).y), ImVec2(origin.x + size.x, toScreen({0, y}).y), col);
        }
    }
    const bool labels = zoom >= 0.45f;
    ImFont* imfont = ImGui::GetFont();
    const auto text = [&](glm::vec2 at, ImU32 col, const std::string& s)
    {
        draw->AddText(imfont, font * zoom, Iv(at), col, s.c_str());
    };

    // Comments, under everything.
    for (std::size_t i = 0; i < comments.size(); ++i)
    {
        if (g.hiddenComments.count(i))
        {
            continue;
        }
        const edit::DocJson& c = comments[i];
        const glm::vec2 p = edit::PositionOf(c.value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
        const glm::vec2 s = edit::PositionOf(c.value("size", edit::DocJson())).value_or(glm::vec2(200.0f));
        ImVec4 col(0.35f, 0.45f, 0.60f, 1.0f);
        if (c.contains("color") && c["color"].is_array() && c["color"].size() == 3)
        {
            col = ImVec4(c["color"][0].get<float>(), c["color"][1].get<float>(), c["color"][2].get<float>(), 1.0f);
        }
        const glm::vec2 lo = toScreen(p), hi = toScreen(p + s);
        col.w = 0.18f;
        draw->AddRectFilled(Iv(lo), Iv(hi), ImGui::ColorConvertFloat4ToU32(col), 6.0f * zoom);
        col.w = 0.55f;
        draw->AddRectFilled(Iv(lo), ImVec2(hi.x, lo.y + (font + 10.0f) * zoom), ImGui::ColorConvertFloat4ToU32(col),
                            6.0f * zoom, ImDrawFlags_RoundCornersTop);
        draw->AddRect(Iv(lo), Iv(hi),
                      selected(CommentKey(i)) ? IM_COL32(255, 185, 60, 255) : IM_COL32(255, 255, 255, 40), 6.0f * zoom,
                      0, selected(CommentKey(i)) ? 2.0f : 1.0f);
        if (labels)
        {
            text(lo + glm::vec2(8.0f, 5.0f) * zoom, IM_COL32(240, 240, 240, 255), Str(c, "text"));
        }
        draw->AddTriangleFilled(ImVec2(hi.x - 10, hi.y - 2), ImVec2(hi.x - 2, hi.y - 10), ImVec2(hi.x - 2, hi.y - 2),
                                IM_COL32(255, 255, 255, 70));
    }

    // Links.
    const auto bezier = [&](glm::vec2 a, glm::vec2 b, ImU32 col, float thickness)
    {
        const float bend = std::max(40.0f, std::abs(b.x - a.x) * 0.5f);
        draw->AddBezierCubic(Iv(a), Iv(a + glm::vec2(bend, 0)), Iv(b - glm::vec2(bend, 0)), Iv(b), col, thickness);
    };
    for (std::size_t i = 0; i < links.size(); ++i)
    {
        const auto from = edit::ParseGraphPin(Str(links[i], "from"));
        const auto to = edit::ParseGraphPin(Str(links[i], "to"));
        const DrawNode* a = from ? findDraw(from->node) : nullptr;
        const DrawNode* b = to ? findDraw(to->node) : nullptr;
        if (!a || !b || !a->decl || !b->decl)
        {
            continue;
        }
        const int op = a->decl->OutputIndex(from->pin), ip = b->decl->InputIndex(to->pin);
        if (op < 0 || ip < 0)
        {
            continue;
        }
        const script::ValueType t = pinType(*a, true, static_cast<std::size_t>(op));
        const bool sel = selected(LinkKey(i));
        const bool hot = hit.kind == Hit::Kind::LINK && hit.index == i;
        bezier(pinAt(*a, true, static_cast<std::size_t>(op)), pinAt(*b, false, static_cast<std::size_t>(ip)),
               sel ? IM_COL32(255, 185, 60, 255) : TypeColor(t, hot ? 1.0f : 0.8f),
               (t.IsExec() ? 3.0f : 2.0f) * std::max(zoom, 0.6f) + (sel || hot ? 1.5f : 0.0f));
    }

    // Nodes.
    std::set<std::string> errorNodes, warningNodes;
    for (const script::Diagnostic& d : g.checked.diagnostics)
    {
        (d.severity == script::Diagnostic::Severity::FAILURE ? errorNodes : warningNodes).insert(d.node);
    }
    // The script debugger: breakpoints, what ran (glowing for two seconds,
    // with its latest values) and the node a paused room stopped at.
    const std::string debugKey = GraphDebugKey();
    const auto& debugTrace = m_debugger.GetTrace(debugKey);
    const auto& debugStop = m_debugger.GetStop();
    const double debugNow = MonotonicSeconds();
    for (const DrawNode& d : nodes)
    {
        const glm::vec2 lo = toScreen(d.pos), hi = toScreen(d.pos + d.size);
        if (hi.x < m_viewMin.x || hi.y < m_viewMin.y || lo.x > m_viewMax.x || lo.y > m_viewMax.y)
        {
            continue;
        }
        const float r = 6.0f * zoom;
        const auto run = debugTrace.find(d.id);
        const bool ran = run != debugTrace.end();
        const bool stoppedHere = debugStop && debugStop->script == debugKey && debugStop->node == d.id;
        if (ran && !stoppedHere)
        {
            const float age = static_cast<float>(debugNow - run->second.lastSeen);
            if (age < 2.0f)
            {
                const auto alpha = static_cast<int>(170.0f * (1.0f - age / 2.0f));
                const glm::vec2 grow(3.0f * zoom);
                draw->AddRect(Iv(lo - grow), Iv(hi + grow), IM_COL32(90, 230, 120, alpha), r + 3.0f * zoom, 0, 3.0f);
            }
        }
        draw->AddRectFilled(Iv(lo), Iv(hi), IM_COL32(36, 38, 44, 240), r);
        draw->AddRectFilled(Iv(lo), ImVec2(hi.x, lo.y + header * zoom), KindColor(d.decl), r,
                            ImDrawFlags_RoundCornersTop);
        const bool sel = selected(NodeKey(d.id));
        const ImU32 border = sel                                               ? IM_COL32(255, 185, 60, 255)
                             : errorNodes.count(d.id)                          ? IM_COL32(255, 95, 85, 255)
                             : warningNodes.count(d.id)                        ? IM_COL32(230, 190, 80, 255)
                             : hit.kind == Hit::Kind::NODE && hit.node == d.id ? IM_COL32(255, 255, 255, 110)
                                                                               : IM_COL32(0, 0, 0, 160);
        draw->AddRect(Iv(lo), Iv(hi), border, r, 0, sel || errorNodes.count(d.id) ? 2.0f : 1.0f);
        if (stoppedHere)
        {
            const glm::vec2 grow(3.0f * zoom);
            draw->AddRect(Iv(lo - grow), Iv(hi + grow), IM_COL32(255, 212, 76, 255), r + 3.0f * zoom, 0, 3.0f);
            const float y = lo.y + header * zoom * 0.5f, x = lo.x - 24.0f * zoom, s = 7.0f * std::max(zoom, 0.6f);
            draw->AddTriangleFilled(ImVec2(x - s, y - s), ImVec2(x - s, y + s), ImVec2(x + s, y),
                                    IM_COL32(255, 212, 76, 255));
        }
        if (m_debugger.HasBreakpoint(debugKey, d.id))
        {
            draw->AddCircleFilled(ImVec2(lo.x - 10.0f * zoom, lo.y + header * zoom * 0.5f), 5.5f * std::max(zoom, 0.6f),
                                  IM_COL32(230, 60, 55, 255));
        }
        if (labels)
        {
            text(lo + glm::vec2(10.0f, 5.0f) * zoom, IM_COL32(255, 255, 255, 255), TitleOf(d.decl, *d.json));
        }
        if (labels && ran)
        {
            const std::string count = "x" + std::to_string(run->second.count);
            const float w = ImGui::CalcTextSize(count.c_str()).x * zoom;
            text({hi.x - w - 8.0f * zoom, lo.y + 5.0f * zoom}, IM_COL32(150, 240, 170, 255), count);
        }
        if (!d.decl)
        {
            continue;
        }
        const auto drawPin = [&](bool output, std::size_t i, const script::PinDecl& p)
        {
            const glm::vec2 at = pinAt(d, output, i);
            const script::ValueType t = pinType(d, output, i);
            const bool isLinked = linked.count(d.id + "." + p.name) > 0;
            const float s = 5.0f * std::max(zoom, 0.6f);
            const bool hot = hit.kind == Hit::Kind::PIN && hit.node == d.id && hit.pin == p.name;
            ImU32 col = TypeColor(t);
            if (g.linking && hot && g.verdictFor == d.id + "." + p.name)
            {
                col = g.verdict.Ok() ? IM_COL32(90, 230, 110, 255) : IM_COL32(255, 80, 70, 255);
            }
            if (t.IsExec())
            {
                const ImVec2 a(at.x - s, at.y - s), b(at.x - s, at.y + s), c(at.x + s, at.y);
                if (isLinked || hot)
                {
                    draw->AddTriangleFilled(a, b, c, col);
                }
                else
                {
                    draw->AddTriangle(a, b, c, col, 1.5f);
                }
            }
            else if (t.list)
            {
                if (isLinked || hot)
                {
                    draw->AddRectFilled(ImVec2(at.x - s, at.y - s), ImVec2(at.x + s, at.y + s), col);
                }
                else
                {
                    draw->AddRect(ImVec2(at.x - s, at.y - s), ImVec2(at.x + s, at.y + s), col, 0, 0, 1.5f);
                }
            }
            else if (isLinked || hot)
            {
                draw->AddCircleFilled(Iv(at), s, col);
            }
            else
            {
                draw->AddCircle(Iv(at), s, col, 0, 1.5f);
            }
            if (!labels)
            {
                return;
            }
            // Debugger values: what an output last held, what a paused node's inputs hold.
            if (!t.IsExec() && ((output && ran) || (!output && stoppedHere)))
            {
                const auto& list = output ? run->second.outputs : debugStop->inputs;
                for (const auto& v : list)
                {
                    if (v.pin != p.name)
                    {
                        continue;
                    }
                    std::string shown = v.value;
                    if (shown.size() > 18)
                    {
                        shown = shown.substr(0, 17) + "...";
                    }
                    const float w = ImGui::CalcTextSize(shown.c_str()).x * zoom;
                    const float x = output ? at.x + 10.0f * zoom : at.x - w - 10.0f * zoom;
                    const float y = at.y - font * zoom * 0.5f;
                    draw->AddRectFilled(ImVec2(x - 3.0f * zoom, y - 1.0f),
                                        ImVec2(x + w + 3.0f * zoom, y + font * zoom + 1.0f), IM_COL32(18, 30, 22, 230),
                                        3.0f * zoom);
                    text({x, y}, output ? IM_COL32(150, 240, 170, 255) : IM_COL32(255, 212, 76, 255), shown);
                    break;
                }
            }
            const bool showName = !(t.IsExec() && (p.name == "exec" || p.name == "then"));
            if (output)
            {
                if (showName)
                {
                    const float w = ImGui::CalcTextSize(p.name.c_str()).x * zoom;
                    text({at.x - w - 12.0f * zoom, at.y - font * zoom * 0.5f}, IM_COL32(215, 220, 228, 255), p.name);
                }
                return;
            }
            if (showName)
            {
                text({at.x + 12.0f * zoom, at.y - font * zoom * 0.5f}, IM_COL32(215, 220, 228, 255), p.name);
            }
            if (!t.IsExec() && script::HasLiteral(t) && !isLinked)
            {
                edit::DocJson value = d.json->contains("inputs") && (*d.json)["inputs"].is_object() &&
                                              (*d.json)["inputs"].contains(p.name)
                                          ? (*d.json)["inputs"][p.name]
                                          : edit::DocJson();
                const bool given = !value.is_null();
                if (!given)
                {
                    value = edit::DocJson::parse(
                        (p.defaultValue.is_null() ? script::ZeroLiteral(t) : p.defaultValue).dump());
                }
                std::string shown = GraphLiteralText(t, value);
                if (shown.size() > 12)
                {
                    shown = shown.substr(0, 11) + "…";
                }
                const float x = at.x + (12.0f + ImGui::CalcTextSize(p.name.c_str()).x + 6.0f) * zoom;
                const bool hotLiteral = hit.kind == Hit::Kind::LITERAL && hit.node == d.id && hit.pin == p.name;
                const ImVec2 tl(x - 3.0f * zoom, at.y - font * zoom * 0.5f - 1.0f);
                const ImVec2 br(x + ImGui::CalcTextSize(shown.c_str()).x * zoom + 3.0f * zoom,
                                at.y + font * zoom * 0.5f + 1.0f);
                draw->AddRectFilled(tl, br, hotLiteral ? IM_COL32(80, 85, 95, 255) : IM_COL32(24, 25, 29, 255),
                                    3.0f * zoom);
                text({x, at.y - font * zoom * 0.5f},
                     given ? IM_COL32(170, 210, 255, 255) : IM_COL32(130, 140, 155, 255), shown);
            }
        };
        for (std::size_t i = 0; i < d.decl->inputs.size(); ++i)
        {
            drawPin(false, i, d.decl->inputs[i]);
        }
        for (std::size_t i = 0; i < d.decl->outputs.size(); ++i)
        {
            drawPin(true, i, d.decl->outputs[i]);
        }
    }

    // The link being drawn, and the box being dragged.
    if (g.linking)
    {
        if (const DrawNode* a = findDraw(g.linking->node); a && a->decl)
        {
            const int op = a->decl->OutputIndex(g.linking->pin);
            const int ip = a->decl->InputIndex(g.linking->pin);
            const bool output = op >= 0;
            const std::size_t i = static_cast<std::size_t>(output ? op : ip);
            const glm::vec2 at = pinAt(*a, output, i);
            const ImU32 col = TypeColor(pinType(*a, output, i));
            if (output)
            {
                bezier(at, mouse, col, 2.5f);
            }
            else
            {
                bezier(mouse, at, col, 2.5f);
            }
        }
    }
    if (g.boxSelecting && ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        draw->AddRectFilled(Iv(g.pressAt), Iv(mouse), IM_COL32(255, 185, 60, 30));
        draw->AddRect(Iv(g.pressAt), Iv(mouse), IM_COL32(255, 185, 60, 160));
    }
    // A ghost of the node being placed.
    if (hovered && m_placing && m_placing->kind == "node")
    {
        const std::string type = m_placing->name.substr(0, m_placing->name.find(':'));
        const script::NodeDecl* decl = script::FindNode(type);
        const glm::vec2 s = GraphNodeSize(decl, edit::DocJson{{"type", type}}) * zoom;
        draw->AddRectFilled(Iv(mouse), Iv(mouse + s), IM_COL32(255, 185, 60, 40), 6.0f * zoom);
        draw->AddRect(Iv(mouse), Iv(mouse + s), IM_COL32(255, 185, 60, 160), 6.0f * zoom);
    }

    // What is going on, over the canvas.
    std::string hint;
    if (m_placing && m_placing->kind == "node")
    {
        hint = "Click to add " + m_placing->name + "   Shift+click: add more   Esc: stop";
    }
    else if (g.linking)
    {
        hint = g.verdictFor.empty() || hit.kind != Hit::Kind::PIN
                   ? "Drop on a pin to link, or on the canvas to add a node there   Esc: stop"
                   : (g.verdict.Ok() ? "Release to link" : "Can't link: " + g.verdict.error);
    }
    else
    {
        hint =
            "RMB: add node (drag: pan)   Wheel: zoom   Drag pins to link (Alt+click: break)   F: frame   Del: delete";
    }
    draw->AddText(ImVec2(origin.x + 8, origin.y + 8), IM_COL32(255, 255, 255, 170), hint.c_str());
    if (!g.focus.empty())
    {
        const std::string note = std::format("Showing one event: {} nodes hidden", g.hidden.size());
        draw->AddText(ImVec2(origin.x + 8, origin.y + 8 + ImGui::GetTextLineHeightWithSpacing()),
                      IM_COL32(255, 200, 90, 220), note.c_str());
    }
    if (!m_status.empty())
    {
        const float y = origin.y + size.y - ImGui::GetTextLineHeight() - 8.0f;
        const ImVec2 extent = ImGui::CalcTextSize(m_status.c_str());
        draw->AddRectFilled(ImVec2(origin.x + 4, y - 2), ImVec2(origin.x + 12 + extent.x, y + extent.y + 2),
                            IM_COL32(20, 20, 22, 190), 3.0f);
        draw->AddText(ImVec2(origin.x + 8, y),
                      m_statusBad ? IM_COL32(255, 120, 105, 255) : IM_COL32(220, 225, 230, 255), m_status.c_str());
    }
    draw->PopClipRect();

    // Tooltips: a node's description, a pin's type.
    if (hovered && !g.linking && !g.drag && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    {
        if (hit.kind == Hit::Kind::PIN)
        {
            if (const DrawNode* d = findDraw(hit.node); d && d->decl)
            {
                const int i = hit.output ? d->decl->OutputIndex(hit.pin) : d->decl->InputIndex(hit.pin);
                const script::PinDecl& p = hit.output ? d->decl->outputs[static_cast<std::size_t>(i)]
                                                      : d->decl->inputs[static_cast<std::size_t>(i)];
                ImGui::SetTooltip("%s: %s\n%s", p.name.c_str(),
                                  script::TypeName(pinType(*d, hit.output, static_cast<std::size_t>(i))).c_str(),
                                  p.description.c_str());
            }
        }
        else if (hit.kind == Hit::Kind::NODE)
        {
            if (const DrawNode* d = findDraw(hit.node); d && d->decl)
            {
                std::string tip = d->decl->title + " (" + d->decl->type + ")\n" + d->decl->description;
                if (const auto run = debugTrace.find(d->id); run != debugTrace.end())
                {
                    tip += "\n\nRan " + std::to_string(run->second.count) + " times since the debugger attached; last:";
                    for (const auto& v : run->second.inputs)
                    {
                        tip += "\n  " + v.pin + " = " + v.value;
                    }
                    for (const auto& v : run->second.outputs)
                    {
                        tip += "\n  -> " + v.pin + " = " + v.value;
                    }
                }
                if (m_debugger.HasBreakpoint(debugKey, d->id))
                {
                    tip += "\n\nBreakpoint (F9 to remove)";
                }
                ImGui::SetTooltip("%s", tip.c_str());
            }
        }
    }
    DrawGraphPalette();
    DrawGraphLiteralPopup();
}

void Editor::DrawGraphPalette()
{
    GraphView& g = *m_graphView;
    if (g.openPalette)
    {
        ImGui::OpenPopup("##graphpalette");
        g.openPalette = false;
        g.paletteFilter[0] = '\0';
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(260, 120), ImVec2(360, 460));
    if (!ImGui::BeginPopup("##graphpalette"))
    {
        return;
    }
    if (ImGui::IsWindowAppearing())
    {
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    const bool enter = ImGui::InputTextWithHint("##filter", "Search nodes", g.paletteFilter, sizeof(g.paletteFilter),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
    if (g.paletteFrom)
    {
        ImGui::TextDisabled("Linked to %s", g.paletteFrom->Text().c_str());
    }
    // From a pin: only nodes with a pin of the other side and kind that could take it.
    std::optional<script::ValueType> fromType;
    bool fromOutput = false;
    if (g.paletteFrom)
    {
        const int ci = g.checked.graph.FindNode(g.paletteFrom->node);
        if (ci >= 0)
        {
            const script::Node& n = g.checked.graph.nodes[static_cast<std::size_t>(ci)];
            if (n.decl)
            {
                const int op = n.decl->OutputIndex(g.paletteFrom->pin), ip = n.decl->InputIndex(g.paletteFrom->pin);
                fromOutput = op >= 0;
                if (op >= 0)
                {
                    fromType = n.OutputType(static_cast<std::size_t>(op));
                }
                else if (ip >= 0)
                {
                    fromType = n.InputType(static_cast<std::size_t>(ip));
                }
            }
        }
    }
    const auto fits = [&](const script::NodeDecl& d)
    {
        if (!fromType)
        {
            return true;
        }
        for (const script::PinDecl& p : fromOutput ? d.inputs : d.outputs)
        {
            if (p.type.IsExec() != fromType->IsExec())
            {
                continue;
            }
            if (p.wildcard || fromType->IsExec() ||
                (fromOutput ? script::CanConvert(*fromType, p.type) : script::CanConvert(p.type, *fromType)))
            {
                return true;
            }
        }
        return false;
    };
    ImGui::BeginChild("##list", ImVec2(0, 340), ImGuiChildFlags_None);
    std::optional<std::string> chosen;
    std::string first, firstTitle;
    int firstRank = -1;
    // Enter adds the best match: the first of those that rank highest.
    const auto offer = [&](const std::string& what, const std::string& title)
    {
        const int rank = MatchRank(title, g.paletteFilter);
        if (rank > firstRank)
        {
            first = what, firstTitle = title, firstRank = rank;
        }
    };
    // Variables first: their get and set nodes, ready set.
    const edit::DocJson& vars = m_doc.GetJson().contains("variables") && m_doc.GetJson()["variables"].is_array()
                                    ? m_doc.GetJson()["variables"]
                                    : edit::DocJson::array();
    bool header = false;
    for (const edit::DocJson& v : vars)
    {
        const std::string name = Str(v, "name");
        for (const char* type : {"var.get", "var.set"})
        {
            const std::string label = std::string(type == std::string("var.get") ? "Get " : "Set ") + name;
            if (name.empty() || !Matches(label, g.paletteFilter) || !fits(*script::FindNode(type)))
            {
                continue;
            }
            if (!header)
            {
                ImGui::SeparatorText("Variables");
                header = true;
            }
            const std::string what = std::string(type) + ":" + name;
            offer(what, label);
            if (ImGui::Selectable(label.c_str()))
            {
                chosen = what;
            }
        }
    }
    std::string category;
    for (const script::NodeDecl& d : script::NodeRegistry())
    {
        if (!fits(d) || !(Matches(d.title, g.paletteFilter) || Matches(d.type, g.paletteFilter) ||
                          Matches(d.category, g.paletteFilter)))
        {
            continue;
        }
        if (d.category != category)
        {
            category = d.category;
            ImGui::SeparatorText(category.c_str());
        }
        offer(d.type, d.title);
        ImGui::PushID(d.type.c_str());
        if (ImGui::Selectable(d.title.c_str()))
        {
            chosen = d.type;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("%s\n%s", d.type.c_str(), d.description.c_str());
        }
        ImGui::PopID();
    }
    if (first.empty())
    {
        ImGui::TextDisabled("No node matches");
    }
    ImGui::EndChild();
    if (!first.empty() && g.paletteFilter[0])
    {
        ImGui::TextDisabled("Enter adds %s", firstTitle.c_str());
    }
    if (enter && !first.empty())
    {
        chosen = first;
    }
    if (chosen)
    {
        PlaceGraphNode(*chosen, g.paletteAt, g.paletteFrom);
        g.paletteFrom.reset();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void Editor::DrawGraphLiteralPopup()
{
    GraphView& g = *m_graphView;
    if (g.openLiteral)
    {
        ImGui::OpenPopup("##literal");
        g.openLiteral = false;
    }
    if (!ImGui::BeginPopup("##literal"))
    {
        return;
    }
    const auto i = g.literalPin ? edit::FindGraphNode(m_doc, g.literalPin->node) : std::nullopt;
    const int ci = g.literalPin ? g.checked.graph.FindNode(g.literalPin->node) : -1;
    if (!i || ci < 0)
    {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const script::Node& n = g.checked.graph.nodes[static_cast<std::size_t>(ci)];
    const int p = n.decl ? n.decl->InputIndex(g.literalPin->pin) : -1;
    if (p < 0)
    {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const script::PinDecl& pd = n.decl->inputs[static_cast<std::size_t>(p)];
    const script::ValueType t = n.InputType(static_cast<std::size_t>(p));
    ImGui::Text("%s.%s", g.literalPin->node.c_str(), pd.name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", script::TypeName(t).c_str());
    const edit::DocJson& node = edit::GraphNodes(m_doc)[*i];
    edit::DocJson value =
        node.contains("inputs") && node["inputs"].is_object() && node["inputs"].contains(pd.name)
            ? node["inputs"][pd.name]
            : edit::DocJson::parse((pd.defaultValue.is_null() ? script::ZeroLiteral(t) : pd.defaultValue).dump());
    ImGui::SetNextItemWidth(220.0f);
    if (ImGui::IsWindowAppearing())
    {
        ImGui::SetKeyboardFocusHere();
    }
    if (GraphLiteralWidget("##value", t, pd.options, value))
    {
        ApplyGraph("set " + pd.name, edit::SetGraphLiteral(m_doc, g.literalPin->node, pd.name, value), ItemToken());
    }
    if (ImGui::Button("Default"))
    {
        ApplyGraph("reset " + pd.name, edit::SetGraphLiteral(m_doc, g.literalPin->node, pd.name, nullptr));
    }
    if (!pd.description.empty())
    {
        ImGui::TextDisabled("%s", pd.description.c_str());
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))
    {
        ImGui::CloseCurrentPopup(); // the field has taken its value as Enter left it
    }
    ImGui::EndPopup();
}

std::string Editor::GraphLiteralText(script::ValueType t, const edit::DocJson& v) const
{
    if (v.is_null())
    {
        return "?";
    }
    switch (t.base)
    {
    case script::BaseType::BOOL:
        return v.is_boolean() ? (v.get<bool>() ? "true" : "false") : v.dump();
    case script::BaseType::INT:
    case script::BaseType::FLOAT:
        return v.is_number() ? edit::FormatNumber(v.get<double>()) : v.dump();
    case script::BaseType::VEC3:
        if (v.is_array() && v.size() == 3 && v[0].is_number() && v[1].is_number() && v[2].is_number())
        {
            return std::format("{}, {}, {}", edit::FormatNumber(v[0].get<double>()),
                               edit::FormatNumber(v[1].get<double>()), edit::FormatNumber(v[2].get<double>()));
        }
        return v.dump();
    case script::BaseType::STRING:
        return v.is_string() ? "\"" + v.get<std::string>() + "\"" : v.dump();
    case script::BaseType::TEAM:
        if (v.is_number_integer())
        {
            return v.get<int>() < 0 ? "none" : sim::TeamName(v.get<int>());
        }
        return v.dump();
    case script::BaseType::ENTITY:
        if (v.is_string())
        {
            for (const auto& [id, name] : m_graphView->entities)
            {
                if (id == v.get<std::string>())
                {
                    return name.empty() ? id.substr(0, 8) : name;
                }
            }
            return v.get<std::string>().empty() ? "none" : v.get<std::string>().substr(0, 8);
        }
        return v.dump();
    default:
        return v.dump();
    }
}

bool Editor::GraphLiteralWidget(const char* id, script::ValueType t, const std::vector<std::string>& options,
                                edit::DocJson& value)
{
    switch (t.base)
    {
    case script::BaseType::BOOL:
    {
        bool b = value.is_boolean() && value.get<bool>();
        if (ImGui::Checkbox(id, &b))
        {
            value = b;
            return true;
        }
        return false;
    }
    case script::BaseType::INT:
    {
        int v = value.is_number() ? value.get<int>() : 0;
        if (ImGui::DragInt(id, &v, 0.2f))
        {
            value = v;
            return true;
        }
        return false;
    }
    case script::BaseType::FLOAT:
    {
        float v = value.is_number() ? value.get<float>() : 0.0f;
        if (ImGui::DragFloat(id, &v, 0.05f, 0.0f, 0.0f, "%.3f"))
        {
            value = edit::NumberJson(std::round(static_cast<double>(v) * 1000.0) / 1000.0);
            return true;
        }
        return false;
    }
    case script::BaseType::VEC3:
    {
        float v[3] = {0, 0, 0};
        if (value.is_array() && value.size() == 3)
        {
            for (int i = 0; i < 3; ++i)
            {
                v[i] = value[static_cast<std::size_t>(i)].is_number() ? value[static_cast<std::size_t>(i)].get<float>()
                                                                      : 0.0f;
            }
        }
        if (ImGui::DragFloat3(id, v, 0.05f, 0.0f, 0.0f, "%.2f"))
        {
            value = edit::DocJson::array();
            for (const float f : v)
            {
                value.push_back(edit::NumberJson(std::round(static_cast<double>(f) * 100.0) / 100.0));
            }
            return true;
        }
        return false;
    }
    case script::BaseType::STRING:
    {
        const std::string current = value.is_string() ? value.get<std::string>() : std::string();
        if (!options.empty())
        {
            bool changed = false;
            if (ImGui::BeginCombo(id, current.c_str()))
            {
                for (const std::string& o : options)
                {
                    if (ImGui::Selectable(o.c_str(), o == current))
                    {
                        value = o;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            return changed;
        }
        if (const auto s = TextField(id, current, script::MAX_STRING_LENGTH))
        {
            value = *s;
            return true;
        }
        return false;
    }
    case script::BaseType::TEAM:
    {
        const int current = value.is_number_integer() ? value.get<int>() : -1;
        bool changed = false;
        if (ImGui::BeginCombo(id, current < 0 ? "none" : sim::TeamName(current)))
        {
            for (int team = -1; team <= 3; ++team)
            {
                if (ImGui::Selectable(team < 0 ? "none" : sim::TeamName(team), team == current))
                {
                    value = team;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        return changed;
    }
    case script::BaseType::ENTITY:
    {
        const std::string current = value.is_string() ? value.get<std::string>() : std::string();
        bool changed = false;
        if (ImGui::BeginCombo(id, GraphLiteralText(t, value).c_str()))
        {
            for (const auto& [eid, name] : m_graphView->entities)
            {
                ImGui::PushID(eid.c_str());
                if (ImGui::Selectable(name.empty() ? eid.c_str() : name.c_str(), eid == current))
                {
                    value = eid;
                    changed = true;
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("%s", eid.c_str());
                }
                ImGui::PopID();
            }
            if (m_graphView->entities.empty())
            {
                ImGui::TextDisabled("Open the script from its map to pick its entities");
            }
            ImGui::EndCombo();
        }
        return changed;
    }
    default:
        ImGui::TextDisabled("(links only)");
        return false;
    }
}

// ---------------------------------------------------------------------------
// The panels
// ---------------------------------------------------------------------------

void Editor::DrawGraphOutliner()
{
    GraphView& g = *m_graphView;
    ImGui::TextColored(ImVec4(0.6f, 0.75f, 1.0f, 1.0f), "%s", g.name.c_str());
    ImGui::TextDisabled("%s", m_doc.Path().empty() ? "(not saved yet)" : m_doc.Path().filename().string().c_str());
    static char filter[64] = {};
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##filter", "Filter", filter, sizeof(filter));
    ImGui::BeginChild("##graphlist");
    const auto centreOn = [&](const std::string& id)
    {
        if (const auto it = g.boxes.find(id); it != g.boxes.end())
        {
            g.pan = it->second.first + it->second.second * 0.5f - (m_viewMax - m_viewMin) * 0.5f / g.zoom;
        }
    };
    if (ImGui::CollapsingHeader("Events and hooks", ImGuiTreeNodeFlags_DefaultOpen))
    {
        for (const edit::DocJson& n : edit::GraphNodes(m_doc))
        {
            const script::NodeDecl* d = DeclOf(n);
            if (!d || (d->kind != script::NodeKind::EVENT && d->kind != script::NodeKind::HOOK))
            {
                continue;
            }
            const std::string id = Str(n, "id");
            if (!Matches(TitleOf(d, n) + " " + id, filter))
            {
                continue;
            }
            const bool sel = std::find(m_selection.begin(), m_selection.end(), NodeKey(id)) != m_selection.end();
            // Click: select and centre on it. Double click: show it alone (again: show every event).
            if (ImGui::Selectable((TitleOf(d, n) + "##" + id).c_str(), sel || g.focus == id,
                                  ImGuiSelectableFlags_AllowDoubleClick))
            {
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    SetGraphFocus(g.focus == id ? std::string() : id);
                    m_selection = {NodeKey(id)};
                }
                else
                {
                    if (g.hidden.count(id))
                    {
                        SetGraphFocus({});
                    }
                    m_selection = {NodeKey(id)};
                    centreOn(id);
                }
            }
            if (ImGui::BeginPopupContextItem())
            {
                if (g.focus != id && ImGui::MenuItem("Show only this"))
                {
                    SetGraphFocus(id);
                }
                if (!g.focus.empty() && ImGui::MenuItem("Show every event"))
                {
                    SetGraphFocus({});
                }
                ImGui::EndPopup();
            }
        }
    }
    if (ImGui::CollapsingHeader("Nodes"))
    {
        for (const edit::DocJson& n : edit::GraphNodes(m_doc))
        {
            const script::NodeDecl* d = DeclOf(n);
            const std::string id = Str(n, "id");
            if (!Matches(TitleOf(d, n) + " " + id, filter))
            {
                continue;
            }
            const bool sel = std::find(m_selection.begin(), m_selection.end(), NodeKey(id)) != m_selection.end();
            const bool hiddenNode = g.hidden.count(id) > 0;
            if (hiddenNode)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            }
            const bool clicked = ImGui::Selectable((TitleOf(d, n) + "##" + id).c_str(), sel);
            if (hiddenNode)
            {
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                {
                    ImGui::SetTooltip("Hidden: in another event's chain (click to show every event)");
                }
            }
            if (clicked)
            {
                if (hiddenNode)
                {
                    SetGraphFocus({});
                }
                const ImGuiIO& io = ImGui::GetIO();
                if (io.KeyCtrl)
                {
                    m_selection.push_back(NodeKey(id));
                }
                else
                {
                    m_selection = {NodeKey(id)};
                }
                centreOn(id);
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%s", id.c_str());
        }
    }
    ImGui::EndChild();
}

void Editor::DrawGraphAddPanel()
{
    static char filter[64] = {};
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##filter", "Search nodes", filter, sizeof(filter));
    ImGui::TextDisabled("Drag onto the canvas, or click then click there.");
    ImGui::BeginChild("##nodes");
    const auto item = [&](const std::string& what, const std::string& shown, const std::string& tip)
    {
        const Placeable p{"node", what};
        const bool on = m_placing && *m_placing == p;
        ImGui::PushID(what.c_str());
        if (ImGui::Selectable(shown.c_str(), on))
        {
            if (on)
            {
                m_placing.reset();
            }
            else
            {
                m_placing = p;
            }
        }
        if (!tip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("%s", tip.c_str());
        }
        if (ImGui::BeginDragDropSource())
        {
            PlaceablePayload payload;
            std::snprintf(payload.kind, sizeof(payload.kind), "node");
            std::snprintf(payload.name, sizeof(payload.name), "%s", what.c_str());
            ImGui::SetDragDropPayload(PLACEABLE_PAYLOAD, &payload, sizeof(payload));
            ImGui::Text("Add %s", shown.c_str());
            ImGui::EndDragDropSource();
        }
        ImGui::PopID();
    };
    const edit::DocJson& vars = m_doc.GetJson().contains("variables") && m_doc.GetJson()["variables"].is_array()
                                    ? m_doc.GetJson()["variables"]
                                    : edit::DocJson::array();
    if (!vars.empty() && ImGui::CollapsingHeader("Variables", ImGuiTreeNodeFlags_DefaultOpen))
    {
        for (const edit::DocJson& v : vars)
        {
            const std::string name = Str(v, "name");
            if (name.empty())
            {
                continue;
            }
            if (Matches("Get " + name, filter))
            {
                item("var.get:" + name, "Get " + name, Str(v, "description"));
            }
            if (Matches("Set " + name, filter))
            {
                item("var.set:" + name, "Set " + name, Str(v, "description"));
            }
        }
    }
    std::string category;
    bool open = false;
    for (const script::NodeDecl& d : script::NodeRegistry())
    {
        if (!(Matches(d.title, filter) || Matches(d.type, filter) || Matches(d.category, filter)))
        {
            continue;
        }
        if (d.category != category)
        {
            category = d.category;
            open = ImGui::CollapsingHeader(category.c_str(), filter[0] ? ImGuiTreeNodeFlags_DefaultOpen : 0);
        }
        if (open)
        {
            item(d.type, d.title, d.type + "\n" + d.description);
        }
    }
    ImGui::EndChild();
}

void Editor::InspectGraph()
{
    for (auto it = m_selection.rbegin(); it != m_selection.rend(); ++it)
    {
        if (const auto id = NodeOf(*it))
        {
            return InspectGraphNode(*id);
        }
        if (const auto c = IndexAfter(*it, COMMENT_PREFIX))
        {
            return InspectGraphComment(*c);
        }
        if (const auto l = IndexAfter(*it, LINK_PREFIX))
        {
            return InspectGraphLink(*l);
        }
    }
    // The script itself: its name, description and variables.
    ImGui::SeparatorText("Script");
    const edit::DocJson& j = m_doc.GetJson();
    ImGui::TextDisabled("Name");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (const auto name = TextField("##name", Str(j, "name"), script::Limits{}.nameLength))
    {
        m_doc.Set("rename the script", edit::DocPointer("/name"), *name);
    }
    ImGui::TextDisabled("Description");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (const auto text = TextField("##description", Str(j, "description"), script::Limits{}.descriptionLength))
    {
        m_doc.Set("describe the script", edit::DocPointer("/description"), *text);
    }

    ImGui::SeparatorText("Variables");
    ImGui::TextWrapped("Room variables are one value for the room; tank variables one per tank (their get and set "
                       "nodes take a tank).");
    const edit::DocJson vars =
        j.contains("variables") && j["variables"].is_array() ? j["variables"] : edit::DocJson::array();
    std::optional<std::size_t> remove;
    for (std::size_t i = 0; i < vars.size(); ++i)
    {
        const edit::DocJson& v = vars[i];
        const std::string base = "/variables/" + std::to_string(i);
        ImGui::PushID(static_cast<int>(i));
        ImGui::Separator();
        const std::string oldName = Str(v, "name");
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 60.0f);
        if (const auto name = TextField("##vname", oldName, script::Limits{}.nameLength))
        {
            // Renamed: the nodes that use it follow.
            std::vector<edit::DocEdit> edits{edit::DocEdit::Set(edit::DocPointer(base + "/name"), *name)};
            const edit::DocJson& nodes = edit::GraphNodes(m_doc);
            for (std::size_t n = 0; n < nodes.size(); ++n)
            {
                if (VariableOf(nodes[n]) == oldName && !oldName.empty())
                {
                    edits.push_back(edit::DocEdit::Set(
                        edit::DocPointer("/nodes/" + std::to_string(n) + "/settings/variable"), *name));
                }
            }
            m_doc.Apply("rename a variable", edits);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Delete"))
        {
            remove = i;
        }
        const std::string type = Str(v, "type", "int");
        ImGui::SetNextItemWidth(110.0f);
        if (ImGui::BeginCombo("##type", type.c_str()))
        {
            for (const std::string& t : VariableTypes())
            {
                if (ImGui::Selectable(t.c_str(), t == type) && t != type)
                {
                    std::vector<edit::DocEdit> edits{edit::DocEdit::Set(edit::DocPointer(base + "/type"), t)};
                    if (v.contains("default"))
                    {
                        edits.push_back(edit::DocEdit::Remove(edit::DocPointer(base + "/default")));
                    }
                    m_doc.Apply("change a variable's type", edits);
                }
            }
            ImGui::EndCombo();
        }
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
        m_doc.Remove("delete a variable", edit::DocPointer("/variables/" + std::to_string(*remove)));
    }
    if (ImGui::Button("Add variable"))
    {
        std::set<std::string> used;
        for (const edit::DocJson& v : vars)
        {
            used.insert(Str(v, "name"));
        }
        std::string name = "value";
        for (int n = 2; used.count(name); ++n)
        {
            name = "value" + std::to_string(n);
        }
        const edit::DocJson v{{"name", name}, {"type", "int"}, {"scope", "room"}};
        if (j.contains("variables") && j["variables"].is_array())
        {
            m_doc.Insert("add a variable", edit::DocPointer("/variables/-"), v);
        }
        else
        {
            m_doc.Set("add a variable", edit::DocPointer("/variables"), edit::DocJson::array({v}));
        }
    }
    ImGui::SeparatorText("Graph");
    ImGui::Text("%zu nodes, %zu links", edit::GraphNodes(m_doc).size(), edit::GraphLinks(m_doc).size());
}

void Editor::InspectGraphNode(const std::string& id)
{
    GraphView& g = *m_graphView;
    const auto i = edit::FindGraphNode(m_doc, id);
    if (!i)
    {
        return;
    }
    const edit::DocJson node = edit::GraphNodes(m_doc)[*i];
    const script::NodeDecl* decl = DeclOf(node);
    const int ci = g.checked.graph.FindNode(id);
    const script::Node* checked = ci >= 0 ? &g.checked.graph.nodes[static_cast<std::size_t>(ci)] : nullptr;
    ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f), "%s", TitleOf(decl, node).c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete"))
    {
        DeleteGraphSelection();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Duplicate"))
    {
        DuplicateGraphSelection();
    }
    ImGui::SameLine();
    {
        const std::string key = GraphDebugKey(), nodeId = Str(node, "id");
        bool breakpoint = m_debugger.HasBreakpoint(key, nodeId);
        if (ImGui::Checkbox("Breakpoint", &breakpoint))
        {
            m_debugger.ToggleBreakpoint(key, nodeId);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Pause the room's scripts here, with the debugger attached (F9)");
        }
    }
    ImGui::TextDisabled("%s%s", Str(node, "type").c_str(),
                        decl ? (std::string("  (") + script::KindName(decl->kind) + ")").c_str() : "");
    if (!decl)
    {
        ImGui::TextColored(ImVec4(1.0f, 0.48f, 0.42f, 1.0f), "Unknown node type");
        return;
    }
    ImGui::TextWrapped("%s", decl->description.c_str());
    ImGui::TextDisabled("Id");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (const auto renamed = TextField("##id", id, script::Limits{}.idLength))
    {
        if (ApplyGraph("rename a node", edit::RenameGraphNode(m_doc, id, *renamed)))
        {
            m_selection = {NodeKey(*renamed)};
            m_debugger.RenameBreakpoint(GraphDebugKey(), id, *renamed);
        }
    }
    if (decl->special == script::NodeSpecial::VARIABLE_GET || decl->special == script::NodeSpecial::VARIABLE_SET)
    {
        ImGui::TextDisabled("Variable");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        const std::string current = VariableOf(node);
        if (ImGui::BeginCombo("##variable", current.empty() ? "(choose)" : current.c_str()))
        {
            if (m_doc.GetJson().contains("variables") && m_doc.GetJson()["variables"].is_array())
            {
                for (const edit::DocJson& v : m_doc.GetJson()["variables"])
                {
                    const std::string name = Str(v, "name");
                    if (ImGui::Selectable(name.c_str(), name == current) && name != current)
                    {
                        ApplyGraph("choose a variable", edit::SetGraphNodeVariable(m_doc, id, name));
                    }
                }
            }
            ImGui::EndCombo();
        }
    }
    // Inputs: each one's link, or its value.
    std::map<std::string, std::string> linkedFrom;
    for (const edit::DocJson& l : edit::GraphLinks(m_doc))
    {
        if (const auto to = edit::ParseGraphPin(Str(l, "to")); to && to->node == id)
        {
            linkedFrom[to->pin] = Str(l, "from");
        }
    }
    if (!decl->inputs.empty() && ImGui::BeginTable("##inputs", 2, ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn("Input", ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::SeparatorText("Inputs");
        for (std::size_t p = 0; p < decl->inputs.size(); ++p)
        {
            const script::PinDecl& pd = decl->inputs[p];
            const script::ValueType t = checked && checked->decl ? checked->InputType(p) : pd.type;
            ImGui::PushID(static_cast<int>(p));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(TypeColor(t)), "%s", pd.name.c_str());
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::SetTooltip("%s\n%s", script::TypeName(t).c_str(), pd.description.c_str());
            }
            ImGui::TableNextColumn();
            if (const auto it = linkedFrom.find(pd.name); it != linkedFrom.end())
            {
                ImGui::TextDisabled("from %s", it->second.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("Unlink"))
                {
                    ApplyGraph("unlink", edit::UnlinkGraphPin(m_doc, {id, pd.name}));
                }
            }
            else if (t.IsExec())
            {
                ImGui::TextDisabled("not linked");
            }
            else if (!script::HasLiteral(t))
            {
                ImGui::TextDisabled(pd.optional ? "none (link one)" : "needs a link");
            }
            else
            {
                const bool given =
                    node.contains("inputs") && node["inputs"].is_object() && node["inputs"].contains(pd.name);
                edit::DocJson value =
                    given ? node["inputs"][pd.name]
                          : edit::DocJson::parse(
                                (pd.defaultValue.is_null() ? script::ZeroLiteral(t) : pd.defaultValue).dump());
                ImGui::SetNextItemWidth(given ? -60.0f : -FLT_MIN);
                if (GraphLiteralWidget("##v", t, pd.options, value))
                {
                    ApplyGraph("set " + pd.name, edit::SetGraphLiteral(m_doc, id, pd.name, value), ItemToken());
                }
                if (given)
                {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Default"))
                    {
                        ApplyGraph("reset " + pd.name, edit::SetGraphLiteral(m_doc, id, pd.name, nullptr));
                    }
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (!decl->outputs.empty())
    {
        ImGui::SeparatorText("Outputs");
        for (std::size_t p = 0; p < decl->outputs.size(); ++p)
        {
            const script::PinDecl& pd = decl->outputs[p];
            const script::ValueType t = checked && checked->decl ? checked->OutputType(p) : pd.type;
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(TypeColor(t)), "%s", pd.name.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("%s  %s", script::TypeName(t).c_str(), pd.description.c_str());
        }
    }
    // This node's problems.
    bool header = false;
    for (const script::Diagnostic& d : g.checked.diagnostics)
    {
        if (d.node != id)
        {
            continue;
        }
        if (!header)
        {
            ImGui::SeparatorText("Problems");
            header = true;
        }
        ImGui::TextColored(d.severity == script::Diagnostic::Severity::FAILURE ? ImVec4(1.0f, 0.48f, 0.42f, 1.0f)
                                                                               : ImVec4(0.91f, 0.76f, 0.35f, 1.0f),
                           "%s%s", d.pin.empty() ? "" : (d.pin + ": ").c_str(), d.message.c_str());
    }
}

void Editor::InspectGraphComment(std::size_t index)
{
    const edit::DocJson& c = m_doc.GetJson()["comments"][index];
    const std::string base = "/comments/" + std::to_string(index);
    ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f), "Comment");
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete"))
    {
        DeleteGraphSelection();
    }
    ImGui::TextWrapped("A frame: moving it moves the nodes inside it. Drag its corner to resize it.");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (const auto text = TextField("##text", Str(c, "text"), 1024))
    {
        m_doc.Set("edit a comment", edit::DocPointer(base + "/text"), *text);
    }
    float col[3] = {0.35f, 0.45f, 0.60f};
    if (c.contains("color") && c["color"].is_array() && c["color"].size() == 3)
    {
        for (int i = 0; i < 3; ++i)
        {
            col[i] = c["color"][static_cast<std::size_t>(i)].get<float>();
        }
    }
    if (ImGui::ColorEdit3("Colour", col))
    {
        m_doc.Apply("colour a comment",
                    {edit::DocEdit::Set(edit::DocPointer(base + "/color"),
                                        edit::DocJson::array({std::round(col[0] * 100.0f) / 100.0f,
                                                              std::round(col[1] * 100.0f) / 100.0f,
                                                              std::round(col[2] * 100.0f) / 100.0f}))},
                    ItemToken());
    }
}

void Editor::InspectGraphLink(std::size_t index)
{
    const edit::DocJson& l = edit::GraphLinks(m_doc)[index];
    ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f), "Link");
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete"))
    {
        DeleteGraphSelection();
    }
    ImGui::Text("From %s", Str(l, "from").c_str());
    ImGui::Text("To %s", Str(l, "to").c_str());
}

} // namespace tg::editor
