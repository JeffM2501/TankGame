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

namespace tg::editor {

namespace {

constexpr const char* kNodePrefix = "node:";
constexpr const char* kCommentPrefix = "comment:";
constexpr const char* kLinkPrefix = "link:";
constexpr float kMinZoom = 0.2f, kMaxZoom = 2.0f;
constexpr float kSnapStep = 16.0f;
constexpr float kPinHit = 8.0f;   // screen pixels
constexpr float kClickSlop = 4.0f; // screen pixels

std::string nodeKey(const std::string& id)
{
    return kNodePrefix + id;
}

std::string commentKey(std::size_t i)
{
    return kCommentPrefix + std::to_string(i);
}

std::string linkKey(std::size_t i)
{
    return kLinkPrefix + std::to_string(i);
}

std::optional<std::string> nodeOf(const std::string& key)
{
    return key.rfind(kNodePrefix, 0) == 0 ? std::optional<std::string>(key.substr(std::strlen(kNodePrefix)))
                                          : std::nullopt;
}

std::optional<std::size_t> indexAfter(const std::string& key, const char* prefix)
{
    if (key.rfind(prefix, 0) != 0)
        return std::nullopt;
    try {
        return static_cast<std::size_t>(std::stoul(key.substr(std::strlen(prefix))));
    } catch (...) {
        return std::nullopt;
    }
}

std::string str(const edit::DocJson& j, const char* key, const std::string& fallback = {})
{
    return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : fallback;
}

const script::NodeDecl* declOf(const edit::DocJson& node)
{
    return script::findNode(str(node, "type"));
}

std::string variableOf(const edit::DocJson& node)
{
    return node.is_object() && node.contains("settings") && node["settings"].is_object()
               ? str(node["settings"], "variable")
               : std::string();
}

std::string titleOf(const script::NodeDecl* decl, const edit::DocJson& node)
{
    if (!decl)
        return str(node, "type", "?");
    if (decl->special == script::NodeSpecial::VariableGet)
        return "Get " + (variableOf(node).empty() ? std::string("?") : variableOf(node));
    if (decl->special == script::NodeSpecial::VariableSet)
        return "Set " + (variableOf(node).empty() ? std::string("?") : variableOf(node));
    return decl->title;
}

bool matches(const std::string& text, const char* filter)
{
    if (!filter[0])
        return true;
    std::string a = text, b = filter;
    for (char& c : a)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : b)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return a.find(b) != std::string::npos;
}

// How well a title answers a search, for the node Enter adds: 3 the whole title, 2 its start,
// 1 a word's start, 0 elsewhere ("or" means Or, not For each).
int matchRank(const std::string& title, const char* filter)
{
    std::string a = title, b = filter;
    for (char& c : a)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : b)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (b.empty())
        return 0;
    if (a == b)
        return 3;
    if (a.starts_with(b))
        return 2;
    return a.find(" " + b) != std::string::npos ? 1 : 0;
}

ImU32 typeColor(script::ValueType t, float alpha = 1.0f)
{
    ImVec4 c;
    switch (t.base) {
    case script::BaseType::Exec: c = {0.95f, 0.95f, 0.95f, 1}; break;
    case script::BaseType::Bool: c = {0.86f, 0.32f, 0.32f, 1}; break;
    case script::BaseType::Int: c = {0.30f, 0.82f, 0.75f, 1}; break;
    case script::BaseType::Float: c = {0.55f, 0.88f, 0.35f, 1}; break;
    case script::BaseType::Vec3: c = {0.98f, 0.80f, 0.25f, 1}; break;
    case script::BaseType::String: c = {0.92f, 0.45f, 0.86f, 1}; break;
    case script::BaseType::Tank: c = {0.98f, 0.58f, 0.22f, 1}; break;
    case script::BaseType::Team: c = {0.40f, 0.70f, 1.00f, 1}; break;
    case script::BaseType::Flag: c = {1.00f, 0.55f, 0.62f, 1}; break;
    case script::BaseType::Entity: c = {0.78f, 0.68f, 0.50f, 1}; break;
    }
    c.w = alpha;
    return ImGui::ColorConvertFloat4ToU32(c);
}

ImU32 kindColor(const script::NodeDecl* decl)
{
    if (!decl)
        return IM_COL32(110, 40, 40, 255);
    switch (decl->kind) {
    case script::NodeKind::Event: return IM_COL32(150, 50, 45, 255);
    case script::NodeKind::Hook: return IM_COL32(110, 60, 150, 255);
    case script::NodeKind::Action: return IM_COL32(45, 85, 140, 255);
    case script::NodeKind::Flow: return IM_COL32(85, 85, 92, 255);
    case script::NodeKind::Pure: return IM_COL32(50, 110, 70, 255);
    }
    return IM_COL32(80, 80, 80, 255);
}

ImVec2 iv(glm::vec2 v)
{
    return {v.x, v.y};
}

glm::vec2 gv(ImVec2 v)
{
    return {v.x, v.y};
}

// The variable types a script may declare.
const std::vector<std::string>& variableTypes()
{
    static const std::vector<std::string> types = [] {
        std::vector<std::string> out;
        for (int b = 1; b < script::kBaseTypeCount; ++b)
            out.push_back(script::baseTypeName(static_cast<script::BaseType>(b)));
        for (int b = 1; b < script::kBaseTypeCount; ++b)
            out.push_back(std::string("list<") + script::baseTypeName(static_cast<script::BaseType>(b)) + ">");
        return out;
    }();
    return types;
}

float bezierDistance(glm::vec2 p, glm::vec2 a, glm::vec2 b, float bend)
{
    const glm::vec2 c1 = a + glm::vec2(bend, 0), c2 = b - glm::vec2(bend, 0);
    float best = FLT_MAX;
    for (int i = 0; i <= 24; ++i) {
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

bool Editor::isScriptJson(const edit::DocJson& json)
{
    return json.is_object() && json.contains("nodes") && !json.contains("entities");
}

void Editor::openScript(const std::filesystem::path& file, const std::string& name)
{
    std::string error;
    std::optional<edit::MapDocument> doc;
    std::error_code ec;
    if (!file.empty() && std::filesystem::exists(file, ec)) {
        doc = edit::MapDocument::load(file, &error);
        if (!doc) {
            setStatus("Could not open the script: " + error, true);
            return;
        }
        if (!isScriptJson(doc->json())) {
            setStatus(file.filename().string() + " is not a script", true);
            return;
        }
    } else {
        doc = edit::MapDocument::fromText(edit::blankGraph(name).dump(2), &error);
        doc->setPath(file);
    }
    if ((inGraph() || inModel()) && !confirmDiscard())
        return;

    GraphView view;
    view.name = name;
    // A map's script may name the map's entities: offer them, and check them.
    const edit::MapDocument& map = inGraph() || inModel() ? m_parked.back().doc : m_doc;
    if (map.json().contains("entities"))
        for (const edit::DocJson& e : map.entities())
            if (e.is_object() && e.contains("id") && e["id"].is_string())
                view.entities.emplace_back(e["id"].get<std::string>(), str(e, "name"));
    view.checkEntities = name.rfind("maps/", 0) == 0 && !view.entities.empty();

    m_placing.reset();
    m_handleDrag.reset();
    if (!inGraph() && !inModel())
        m_parked.push_back({std::move(m_doc), m_selection, m_camera, m_editingPrefab});
    m_modelView.reset();
    m_doc = std::move(*doc);
    m_graphView = std::move(view);
    m_selection.clear();
    m_problems.clear();
    m_sceneRevision = ~0ull;
    m_checkedRevision = ~0ull;
    TG_INFO("editing script {}", file.empty() ? name : file.string());
    setStatus("Editing script " + name);
}

void Editor::newScript()
{
    openScript({}, "New script");
}

script::CheckOptions Editor::graphCheckOptions() const
{
    script::CheckOptions options;
    if (m_graphView && m_graphView->checkEntities) {
        std::unordered_set<std::string> ids;
        for (const auto& [id, name] : m_graphView->entities)
            ids.insert(id);
        options.entityExists = [ids](const Guid& g) { return ids.count(g.toString()) > 0; };
    }
    return options;
}

glm::vec2 Editor::graphNodeSize(const script::NodeDecl* decl, const edit::DocJson& node) const
{
    const float f = ImGui::GetFontSize();
    const float header = f + 10.0f, row = f + 6.0f;
    float width = ImGui::CalcTextSize(titleOf(decl, node).c_str()).x + 28.0f;
    if (!decl)
        return {std::max(width, 140.0f), header + row};
    const std::size_t rows = std::max(decl->inputs.size(), decl->outputs.size());
    for (std::size_t r = 0; r < rows; ++r) {
        float w = 36.0f;
        if (r < decl->inputs.size()) {
            const script::PinDecl& p = decl->inputs[r];
            w += ImGui::CalcTextSize(p.name.c_str()).x;
            if (!p.type.isExec() && script::hasLiteral(p.type))
                w += 70.0f; // room for the value
        }
        if (r < decl->outputs.size())
            w += ImGui::CalcTextSize(decl->outputs[r].name.c_str()).x + 16.0f;
        width = std::max(width, w);
    }
    return {std::max(width, 140.0f), header + row * static_cast<float>(rows) + 6.0f};
}

void Editor::refreshGraph()
{
    GraphView& g = *m_graphView;
    if (!ImGui::GetCurrentContext() || ImGui::GetFrameCount() == 0)
        return; // node sizes need the font, which a frame sets
    if (!g.laidOut) {
        // Nodes the file doesn't place are laid out (written with the next save).
        g.laidOut = true;
        m_doc.applyAsLoaded(edit::layoutUnplacedNodes(m_doc, [&](const script::Node& n) {
            const auto i = edit::findGraphNode(m_doc, n.id);
            return graphNodeSize(n.decl, i ? edit::graphNodes(m_doc)[*i] : edit::DocJson::object());
        }));
    }
    if (g.checkedRevision == m_doc.revision())
        return;
    g.checkedRevision = m_doc.revision();
    g.checked = edit::checkGraphDocument(m_doc, graphCheckOptions());
    // Showing one event alone: what to hide (nothing, once the event is gone,
    // or the debugger wants to show a hidden node).
    g.hidden.clear();
    g.hiddenComments.clear();
    if (!g.focus.empty() && !edit::findGraphNode(m_doc, g.focus))
        g.focus.clear();
    if (!g.focus.empty())
        for (const std::string& id : edit::graphHiddenBesides(m_doc, g.focus))
            if (g.focusKnown.count(id))
                g.hidden.insert(id);
    if (!g.showNode.empty() && g.hidden.count(g.showNode)) {
        g.focus.clear();
        g.hidden.clear();
    }
    g.boxes.clear();
    std::vector<std::pair<glm::vec2, glm::vec2>> hiddenBoxes;
    for (const edit::DocJson& n : edit::graphNodes(m_doc)) {
        const std::string id = str(n, "id");
        if (id.empty())
            continue;
        if (g.hidden.count(id)) {
            const glm::vec2 at = edit::positionOf(n.value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
            hiddenBoxes.emplace_back(at, at + graphNodeSize(declOf(n), n));
            continue;
        }
        const glm::vec2 at = edit::positionOf(n.value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
        g.boxes[id] = {at, graphNodeSize(declOf(n), n)};
    }
    // A comment framing only hidden nodes is hidden with them.
    if (!g.hidden.empty() && m_doc.json().contains("comments") && m_doc.json()["comments"].is_array()) {
        const edit::DocJson& comments = m_doc.json()["comments"];
        for (std::size_t i = 0; i < comments.size(); ++i) {
            const glm::vec2 p = edit::positionOf(comments[i].value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
            const glm::vec2 s = edit::positionOf(comments[i].value("size", edit::DocJson())).value_or(glm::vec2(200.0f));
            const auto inside = [&](glm::vec2 lo, glm::vec2 hi) {
                return lo.x >= p.x && lo.y >= p.y && hi.x <= p.x + s.x && hi.y <= p.y + s.y;
            };
            bool anyHidden = false, anyShown = false;
            for (const auto& [lo, hi] : hiddenBoxes)
                anyHidden = anyHidden || inside(lo, hi);
            for (const auto& [id, box] : g.boxes)
                anyShown = anyShown || inside(box.first, box.first + box.second);
            if (anyHidden && !anyShown)
                g.hiddenComments.insert(i);
        }
    }
    g.verdictFor.clear();
    // Problems: as the game would load it.
    std::vector<edit::Problem> problems;
    for (const script::Diagnostic& d : g.checked.diagnostics) {
        std::string text = d.message;
        if (!d.pin.empty())
            text = "pin '" + d.pin + "': " + text;
        if (!d.node.empty())
            text = "node '" + d.node + "' " + text;
        problems.push_back({d.severity == script::Diagnostic::Severity::Error, text,
                            d.node.empty() ? std::nullopt : edit::findGraphNode(m_doc, d.node)});
    }
    m_problems = std::move(problems);
    m_sceneError.clear();
    // Drop selections that no longer exist.
    std::erase_if(m_selection, [&](const std::string& key) {
        if (const auto id = nodeOf(key))
            return !g.boxes.count(*id);
        if (const auto c = indexAfter(key, kCommentPrefix))
            return !m_doc.json().contains("comments") || *c >= m_doc.json()["comments"].size() ||
                   g.hiddenComments.count(*c);
        if (const auto l = indexAfter(key, kLinkPrefix)) {
            const edit::DocJson& links = edit::graphLinks(m_doc);
            if (*l >= links.size())
                return true;
            const auto from = edit::parseGraphPin(str(links[*l], "from")), to = edit::parseGraphPin(str(links[*l], "to"));
            return (from && g.hidden.count(from->node)) || (to && g.hidden.count(to->node));
        }
        return true;
    });
}

void Editor::setGraphFocus(const std::string& root)
{
    GraphView& g = *m_graphView;
    g.focus = root;
    g.focusKnown.clear();
    for (const edit::DocJson& n : edit::graphNodes(m_doc))
        g.focusKnown.insert(str(n, "id"));
    g.checkedRevision = ~0ull; // the boxes again, without what is hidden
    refreshGraph();
    frameGraph(false);
    if (!root.empty()) {
        const auto i = edit::findGraphNode(m_doc, root);
        const std::string title = i ? titleOf(declOf(edit::graphNodes(m_doc)[*i]), edit::graphNodes(m_doc)[*i]) : root;
        setStatus("Showing only " + title + std::format(" ({} nodes hidden)", g.hidden.size()));
    } else {
        setStatus("Showing every event");
    }
}

std::vector<std::string> Editor::selectedGraphNodes() const
{
    std::vector<std::string> out;
    for (const std::string& key : m_selection)
        if (const auto id = nodeOf(key))
            out.push_back(*id);
    return out;
}

bool Editor::applyGraph(const std::string& label, const edit::GraphEdits& edits, std::uint64_t token)
{
    if (!edits.ok()) {
        setStatus(edits.error, true);
        return false;
    }
    return m_doc.apply(label, edits.edits, token);
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

void Editor::placeGraphNode(const std::string& what, glm::vec2 at, const std::optional<edit::GraphPin>& linkFrom)
{
    // "var.get:streak" names a variable node and its variable.
    std::string type = what, variable;
    if (const auto colon = what.find(':'); colon != std::string::npos) {
        type = what.substr(0, colon);
        variable = what.substr(colon + 1);
    }
    std::string id;
    if (m_snap)
        at = glm::round(at / kSnapStep) * kSnapStep;
    const edit::GraphEdits add = edit::addGraphNode(m_doc, type, at, &id, variable);
    if (!add.ok()) {
        setStatus(add.error, true);
        return;
    }
    std::vector<edit::DocEdit> edits = add.edits;
    // Dropped from a link: joined to the first pin that takes it.
    if (linkFrom) {
        edit::MapDocument scratch = m_doc;
        scratch.apply("", add.edits);
        const script::NodeDecl* decl = script::findNode(type);
        std::vector<std::string> pins;
        for (const auto& p : decl->inputs)
            pins.push_back(p.name);
        for (const auto& p : decl->outputs)
            pins.push_back(p.name);
        for (const std::string& pin : pins) {
            const edit::GraphEdits link = edit::linkGraphPins(scratch, *linkFrom, {id, pin}, graphCheckOptions());
            if (link.ok()) {
                edits.insert(edits.end(), link.edits.begin(), link.edits.end());
                break;
            }
        }
    }
    const script::NodeDecl* decl = script::findNode(type);
    if (m_doc.apply("add " + (decl ? decl->title : type), edits)) {
        m_selection = {nodeKey(id)};
        setStatus("Added " + (decl ? decl->title : type));
    }
}

void Editor::deleteGraphSelection()
{
    std::vector<edit::DocEdit> edits;
    const auto nodes = selectedGraphNodes();
    std::vector<std::size_t> links, comments;
    for (const std::string& key : m_selection) {
        if (const auto l = indexAfter(key, kLinkPrefix))
            links.push_back(*l);
        if (const auto c = indexAfter(key, kCommentPrefix))
            comments.push_back(*c);
    }
    // Links by index first (a node's removal takes its own), then nodes, then comments.
    if (!links.empty()) {
        const edit::GraphEdits e = edit::unlinkGraph(m_doc, links);
        edits.insert(edits.end(), e.edits.begin(), e.edits.end());
    }
    if (!nodes.empty()) {
        edit::MapDocument scratch = m_doc;
        scratch.apply("", edits);
        const edit::GraphEdits e = edit::removeGraphNodes(scratch, nodes);
        edits.insert(edits.end(), e.edits.begin(), e.edits.end());
    }
    std::sort(comments.rbegin(), comments.rend());
    for (const std::size_t c : comments)
        edits.push_back(edit::DocEdit::remove(edit::DocPointer("/comments/" + std::to_string(c))));
    if (edits.empty())
        return;
    const std::size_t n = m_selection.size();
    if (m_doc.apply(n == 1 ? "delete" : std::format("delete {} items", n), edits)) {
        m_selection.clear();
        setStatus(n == 1 ? "Deleted" : std::format("Deleted {} items", n));
    }
}

void Editor::duplicateGraphSelection()
{
    std::vector<std::string> copies;
    const edit::GraphEdits e = edit::duplicateGraphNodes(m_doc, selectedGraphNodes(), {32, 32}, &copies);
    if (!e.ok())
        return;
    if (m_doc.apply(copies.size() == 1 ? "duplicate a node" : "duplicate nodes", e.edits)) {
        m_selection.clear();
        for (const std::string& id : copies)
            m_selection.push_back(nodeKey(id));
        setStatus("Duplicated");
    }
}

void Editor::selectAllGraph()
{
    m_selection.clear();
    for (const auto& [id, box] : m_graphView->boxes)
        m_selection.push_back(nodeKey(id));
}

void Editor::centerGraphOn(const std::string& node)
{
    GraphView& g = *m_graphView;
    const auto it = g.boxes.find(node);
    if (it == g.boxes.end())
        return;
    m_selection = {nodeKey(node)};
    const glm::vec2 view = glm::max(m_viewMax - m_viewMin, glm::vec2(64.0f));
    g.zoom = std::max(g.zoom, 0.6f);
    g.pan = it->second.first + it->second.second * 0.5f - view * 0.5f / g.zoom;
}

void Editor::frameGraph(bool selectionOnly)
{
    GraphView& g = *m_graphView;
    const auto selected = selectedGraphNodes();
    glm::vec2 lo{FLT_MAX}, hi{-FLT_MAX};
    for (const auto& [id, box] : g.boxes) {
        if (selectionOnly && !selected.empty() && std::find(selected.begin(), selected.end(), id) == selected.end())
            continue;
        lo = glm::min(lo, box.first);
        hi = glm::max(hi, box.first + box.second);
    }
    const glm::vec2 view = glm::max(m_viewMax - m_viewMin, glm::vec2(64.0f));
    if (lo.x > hi.x) { // nothing to frame
        g.zoom = 1.0f;
        g.pan = -view * 0.5f;
        return;
    }
    const glm::vec2 size = hi - lo + glm::vec2(80.0f);
    g.zoom = std::clamp(std::min(view.x / size.x, view.y / size.y), kMinZoom, 1.0f);
    g.pan = (lo + hi) * 0.5f - view * 0.5f / g.zoom;
}

// ---------------------------------------------------------------------------
// The canvas
// ---------------------------------------------------------------------------

void Editor::drawGraphToolbar()
{
    ImGui::SetCursorPos(ImVec2(6.0f, ImGui::GetCursorPosY() + 4.0f));
    ImGui::BeginGroup();
    if (!m_parked.empty()) {
        if (ImGui::Button("< Back to the map"))
            backToMap();
        ImGui::SameLine();
    }
    if (ImGui::Button("Frame"))
        frameGraph(true);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("Frame the selection, or everything (F)");
    ImGui::SameLine();
    if (ImGui::Button("Whole graph"))
        frameGraph(false);
    ImGui::SameLine();
    if (ImGui::Button(std::format("{}%###zoom", static_cast<int>(std::round(m_graphView->zoom * 100.0f))).c_str()))
        m_graphView->zoom = 1.0f;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("Zoom (click for 100%%)");
    ImGui::SameLine(0.0f, 18.0f);
    {
        // Show one event or hook alone.
        GraphView& g = *m_graphView;
        std::string current = "Every event";
        std::vector<std::pair<std::string, std::string>> roots; // id, shown
        for (const edit::DocJson& n : edit::graphNodes(m_doc)) {
            const script::NodeDecl* d = declOf(n);
            if (!d || (d->kind != script::NodeKind::Event && d->kind != script::NodeKind::Hook))
                continue;
            const std::string id = str(n, "id");
            roots.emplace_back(id, titleOf(d, n) == id ? id : titleOf(d, n) + " (" + id + ")");
            if (id == g.focus)
                current = roots.back().second;
        }
        ImGui::SetNextItemWidth(std::min(ImGui::CalcTextSize(current.c_str()).x + 40.0f, 260.0f));
        if (ImGui::BeginCombo("##focus", current.c_str())) {
            if (ImGui::Selectable("Every event", g.focus.empty()))
                setGraphFocus({});
            for (const auto& [id, shown] : roots)
                if (ImGui::Selectable((shown + "##" + id).c_str(), g.focus == id))
                    setGraphFocus(id);
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("Show one event or hook alone, hiding the nodes of the others\n"
                              "(also: right click it in the outliner)");
        if (!g.focus.empty()) {
            ImGui::SameLine();
            if (ImGui::Button("Show all"))
                setGraphFocus({});
        }
    }
    ImGui::SameLine(0.0f, 18.0f);
    ImGui::Checkbox("Snap", &m_snap);
    ImGui::SameLine(0.0f, 18.0f);
    if (ImGui::Button("Comment")) {
        // Around the selected nodes, or in the middle of the view.
        const GraphView& g = *m_graphView;
        glm::vec2 lo{FLT_MAX}, hi{-FLT_MAX};
        for (const std::string& id : selectedGraphNodes())
            if (const auto it = g.boxes.find(id); it != g.boxes.end()) {
                lo = glm::min(lo, it->second.first);
                hi = glm::max(hi, it->second.first + it->second.second);
            }
        if (lo.x > hi.x) {
            const glm::vec2 centre = g.pan + (m_viewMax - m_viewMin) * 0.5f / g.zoom;
            lo = centre - glm::vec2(160, 100);
            hi = centre + glm::vec2(160, 100);
        } else {
            lo -= glm::vec2(24, 48);
            hi += glm::vec2(24, 24);
        }
        edit::DocJson c{{"text", "Comment"}, {"position", edit::positionJson(lo)}, {"size", edit::positionJson(hi - lo)}};
        const std::size_t index = m_doc.json().contains("comments") ? m_doc.json()["comments"].size() : 0;
        const bool ok = index == 0 ? m_doc.set("add a comment", edit::DocPointer("/comments"), edit::DocJson::array({c}))
                                   : m_doc.insert("add a comment", edit::DocPointer("/comments/-"), c);
        if (ok)
            m_selection = {commentKey(index)};
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("A comment frame around the selected nodes: moving it moves what is inside");
    ImGui::SameLine(0.0f, 18.0f);
    const auto& checked = m_graphView->checked;
    if (checked.errors() > 0)
        ImGui::TextColored(ImVec4(1.0f, 0.48f, 0.42f, 1.0f), "%zu error%s", checked.errors(), checked.errors() == 1 ? "" : "s");
    else
        ImGui::TextColored(ImVec4(0.48f, 0.89f, 0.58f, 1.0f), "Loads");
    if (checked.warnings() > 0) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.91f, 0.76f, 0.35f, 1.0f), "%zu warning%s", checked.warnings(),
                           checked.warnings() == 1 ? "" : "s");
    }
    if (m_debugger.state() == ScriptDebugClient::State::Attached) { // the script debugger
        ImGui::SameLine(0.0f, 18.0f);
        if (m_debugger.stop())
            ImGui::TextColored(ImVec4(1.0f, 0.83f, 0.3f, 1.0f), "Paused");
        else
            ImGui::TextDisabled("Debugging %s", m_debugger.room().c_str());
        ImGui::SameLine();
        drawDebugControls(true);
    }
    ImGui::EndGroup();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f);
}

void Editor::drawGraphCanvas()
{
    GraphView& g = *m_graphView;
    refreshGraph();
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 size(std::max(avail.x, 8.0f), std::max(avail.y, 8.0f));
    ImGui::InvisibleButton("##canvas", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    m_viewMin = gv(origin);
    m_viewMax = m_viewMin + gv(size);
    m_viewHovered = hovered;
    // Framed once the docked layout has settled (its first frames move things about).
    if (!g.framed && ++g.framesShown >= 3) {
        g.framed = true;
        frameGraph(false);
    }
    if (g.framed && !g.showNode.empty() && g.boxes.count(g.showNode)) {
        centerGraphOn(g.showNode);
        g.showNode.clear();
    }
    const glm::vec2 mouse = gv(io.MousePos);
    const float zoom = g.zoom;
    const auto toScreen = [&](glm::vec2 p) { return m_viewMin + (p - g.pan) * zoom; };
    const auto toCanvas = [&](glm::vec2 s) { return g.pan + (s - m_viewMin) / zoom; };
    const float font = ImGui::GetFontSize();
    const float header = font + 10.0f, rowH = font + 6.0f;

    // Dropped from the Add panel.
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kPlaceablePayload)) {
            if (payload->DataSize == sizeof(PlaceablePayload)) {
                const auto* p = static_cast<const PlaceablePayload*>(payload->Data);
                if (std::strcmp(p->kind, "node") == 0)
                    placeGraphNode(p->name, toCanvas(mouse));
            }
        }
        ImGui::EndDragDropTarget();
    }

    // The nodes as drawn: the document's, with the checker's types.
    struct DrawNode {
        std::string id;
        const script::NodeDecl* decl = nullptr;
        const script::Node* checked = nullptr;
        const edit::DocJson* json = nullptr;
        glm::vec2 pos{0.0f}, size{0.0f};
    };
    std::vector<DrawNode> nodes;
    for (const edit::DocJson& n : edit::graphNodes(m_doc)) {
        const std::string id = str(n, "id");
        const auto box = g.boxes.find(id);
        if (box == g.boxes.end())
            continue;
        DrawNode d;
        d.id = id;
        d.decl = declOf(n);
        const int ci = g.checked.graph.findNode(id);
        d.checked = ci >= 0 ? &g.checked.graph.nodes[static_cast<std::size_t>(ci)] : nullptr;
        d.json = &n;
        d.pos = edit::positionOf(n.value("position", edit::DocJson())).value_or(box->second.first);
        d.size = box->second.second;
        nodes.push_back(std::move(d));
    }
    const auto findDraw = [&](const std::string& id) -> const DrawNode* {
        for (const DrawNode& d : nodes)
            if (d.id == id)
                return &d;
        return nullptr;
    };
    const auto pinType = [&](const DrawNode& d, bool output, std::size_t i) {
        if (d.checked && d.checked->decl)
            return output ? d.checked->outputType(i) : d.checked->inputType(i);
        return output ? d.decl->outputs[i].type : d.decl->inputs[i].type;
    };
    const auto pinAt = [&](const DrawNode& d, bool output, std::size_t i) {
        return toScreen(d.pos + glm::vec2(output ? d.size.x : 0.0f, header + rowH * (static_cast<float>(i) + 0.5f)));
    };
    // Which pins have links.
    std::set<std::string> linked;
    const edit::DocJson& links = edit::graphLinks(m_doc);
    for (const edit::DocJson& l : links) {
        linked.insert(str(l, "from"));
        linked.insert(str(l, "to"));
    }
    const auto selected = [&](const std::string& key) {
        return std::find(m_selection.begin(), m_selection.end(), key) != m_selection.end();
    };
    const edit::DocJson& comments =
        m_doc.json().contains("comments") && m_doc.json()["comments"].is_array() ? m_doc.json()["comments"]
                                                                                 : edit::DocJson::array();

    // What is under the mouse.
    struct Hit {
        enum class Kind { None, Pin, Literal, Node, CommentHeader, CommentCorner, Link } kind = Kind::None;
        std::string node, pin;
        bool output = false;
        std::size_t index = 0;
    };
    const auto hitTest = [&]() {
        Hit h;
        for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
            const DrawNode& d = *it;
            if (!d.decl)
                continue;
            for (std::size_t i = 0; i < d.decl->inputs.size(); ++i)
                if (glm::length(pinAt(d, false, i) - mouse) < kPinHit)
                    return Hit{Hit::Kind::Pin, d.id, d.decl->inputs[i].name, false, 0};
            for (std::size_t i = 0; i < d.decl->outputs.size(); ++i)
                if (glm::length(pinAt(d, true, i) - mouse) < kPinHit)
                    return Hit{Hit::Kind::Pin, d.id, d.decl->outputs[i].name, true, 0};
        }
        for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
            const DrawNode& d = *it;
            const glm::vec2 lo = toScreen(d.pos), hi = toScreen(d.pos + d.size);
            if (mouse.x < lo.x || mouse.y < lo.y || mouse.x > hi.x || mouse.y > hi.y)
                continue;
            // A literal: the value written after an unlinked input's name.
            if (d.decl && zoom >= 0.45f)
                for (std::size_t i = 0; i < d.decl->inputs.size(); ++i) {
                    const script::PinDecl& p = d.decl->inputs[i];
                    const glm::vec2 at = pinAt(d, false, i);
                    const float start = at.x + (12.0f + ImGui::CalcTextSize(p.name.c_str()).x + 6.0f) * zoom;
                    if (!p.type.isExec() && script::hasLiteral(pinType(d, false, i)) && !linked.count(d.id + "." + p.name) &&
                        std::abs(mouse.y - at.y) < rowH * zoom * 0.5f && mouse.x >= start && mouse.x < start + 70.0f * zoom)
                        return Hit{Hit::Kind::Literal, d.id, p.name, false, 0};
                }
            return Hit{Hit::Kind::Node, d.id, {}, false, 0};
        }
        for (std::size_t i = comments.size(); i-- > 0;) {
            if (g.hiddenComments.count(i))
                continue;
            const glm::vec2 p = edit::positionOf(comments[i].value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
            const glm::vec2 s = edit::positionOf(comments[i].value("size", edit::DocJson())).value_or(glm::vec2(200.0f));
            const glm::vec2 lo = toScreen(p), hi = toScreen(p + s);
            if (glm::length(mouse - hi) < 12.0f)
                return Hit{Hit::Kind::CommentCorner, {}, {}, false, i};
            if (mouse.x >= lo.x && mouse.x <= hi.x && mouse.y >= lo.y && mouse.y <= lo.y + (font + 10.0f) * zoom)
                return Hit{Hit::Kind::CommentHeader, {}, {}, false, i};
        }
        for (std::size_t i = 0; i < links.size(); ++i) {
            const auto from = edit::parseGraphPin(str(links[i], "from"));
            const auto to = edit::parseGraphPin(str(links[i], "to"));
            const DrawNode* a = from ? findDraw(from->node) : nullptr;
            const DrawNode* b = to ? findDraw(to->node) : nullptr;
            if (!a || !b || !a->decl || !b->decl)
                continue;
            const int op = a->decl->outputIndex(from->pin), ip = b->decl->inputIndex(to->pin);
            if (op < 0 || ip < 0)
                continue;
            const glm::vec2 pa = pinAt(*a, true, static_cast<std::size_t>(op)), pb = pinAt(*b, false, static_cast<std::size_t>(ip));
            if (bezierDistance(mouse, pa, pb, std::max(40.0f, std::abs(pb.x - pa.x) * 0.5f)) < 5.0f)
                return Hit{Hit::Kind::Link, {}, {}, false, i};
        }
        return h;
    };
    const Hit hit = hovered || g.linking || g.pressed ? hitTest() : Hit{};

    // Zoom about the mouse; pan with the right or middle button.
    if (hovered && io.MouseWheel != 0.0f) {
        const glm::vec2 before = toCanvas(mouse);
        g.zoom = std::clamp(g.zoom * std::pow(1.15f, io.MouseWheel), kMinZoom, kMaxZoom);
        g.pan = before - (mouse - m_viewMin) / g.zoom;
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        g.rightPressAt = mouse;
    if (ImGui::IsMouseDown(ImGuiMouseButton_Right) && ImGui::IsItemActive() &&
        (g.panning || glm::length(mouse - g.rightPressAt) > kClickSlop))
        g.panning = true;
    if ((g.panning && ImGui::IsMouseDown(ImGuiMouseButton_Right)) ||
        (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Middle)))
        g.pan -= gv(io.MouseDelta) / g.zoom;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        if (!g.panning && hovered) { // a right click: the palette here
            g.openPalette = true;
            g.paletteAt = toCanvas(mouse);
            g.paletteFrom.reset();
        }
        g.panning = false;
    }

    // Left button: pins link, nodes select and move, the empty canvas box-selects.
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        g.pressed = true;
        g.pressAt = mouse;
        g.pressHit.clear();
        const bool ctrl = io.KeyCtrl || io.KeyShift;
        switch (hit.kind) {
        case Hit::Kind::Pin:
            if (io.KeyAlt) {
                applyGraph("break links", edit::unlinkGraphPin(m_doc, {hit.node, hit.pin}));
                g.pressed = false;
            } else {
                g.linking = edit::GraphPin{hit.node, hit.pin};
            }
            break;
        case Hit::Kind::Literal:
            g.literalPin = edit::GraphPin{hit.node, hit.pin};
            g.openLiteral = true;
            m_selection = {nodeKey(hit.node)};
            g.pressed = false;
            break;
        case Hit::Kind::Node:
        case Hit::Kind::CommentHeader: {
            const std::string key = hit.kind == Hit::Kind::Node ? nodeKey(hit.node) : commentKey(hit.index);
            if (ctrl) {
                if (selected(key))
                    std::erase(m_selection, key);
                else
                    m_selection.push_back(key);
            } else if (!selected(key)) {
                m_selection = {key};
            }
            g.pressHit = key;
            // What moves: the selected nodes and comments, and the nodes inside those comments.
            GraphView::Drag drag;
            drag.token = m_nextToken++;
            drag.mouseStart = mouse;
            std::set<std::string> moving;
            for (const std::string& k : m_selection) {
                if (const auto id = nodeOf(k))
                    moving.insert(*id);
                if (const auto c = indexAfter(k, kCommentPrefix); c && *c < comments.size()) {
                    const glm::vec2 p = edit::positionOf(comments[*c].value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
                    const glm::vec2 s = edit::positionOf(comments[*c].value("size", edit::DocJson())).value_or(glm::vec2(0.0f));
                    drag.comments.emplace_back(*c, p);
                    for (const DrawNode& d : nodes)
                        if (d.pos.x >= p.x && d.pos.y >= p.y && d.pos.x + d.size.x <= p.x + s.x && d.pos.y + d.size.y <= p.y + s.y)
                            moving.insert(d.id);
                }
            }
            for (const DrawNode& d : nodes)
                if (moving.count(d.id))
                    drag.nodes.emplace_back(d.id, d.pos);
            g.drag = std::move(drag);
            break;
        }
        case Hit::Kind::CommentCorner: {
            m_selection = {commentKey(hit.index)};
            GraphView::Drag drag;
            drag.token = m_nextToken++;
            drag.mouseStart = mouse;
            drag.resizing = hit.index;
            drag.sizeStart = edit::positionOf(comments[hit.index].value("size", edit::DocJson())).value_or(glm::vec2(200.0f));
            g.drag = std::move(drag);
            break;
        }
        case Hit::Kind::Link: {
            const std::string key = linkKey(hit.index);
            if (ctrl && selected(key))
                std::erase(m_selection, key);
            else if (ctrl)
                m_selection.push_back(key);
            else
                m_selection = {key};
            g.pressed = false;
            break;
        }
        case Hit::Kind::None:
            if (m_placing && m_placing->kind == "node") {
                placeGraphNode(m_placing->name, toCanvas(mouse));
                if (!io.KeyShift)
                    m_placing.reset();
                g.pressed = false;
            } else {
                if (!ctrl)
                    m_selection.clear();
                g.boxSelecting = true;
            }
            break;
        }
    }
    if (g.drag && ImGui::IsMouseDown(ImGuiMouseButton_Left) && glm::length(mouse - g.drag->mouseStart) > kClickSlop) {
        const glm::vec2 delta = (mouse - g.drag->mouseStart) / zoom;
        if (g.drag->resizing) {
            glm::vec2 s = glm::max(g.drag->sizeStart + delta, glm::vec2(80.0f, 60.0f));
            if (m_snap)
                s = glm::round(s / kSnapStep) * kSnapStep;
            m_doc.apply("resize a comment",
                        {edit::DocEdit::set(edit::DocPointer("/comments/" + std::to_string(*g.drag->resizing) + "/size"),
                                            edit::positionJson(s))},
                        g.drag->token);
        } else {
            // The node under the mouse snaps; the others keep their places around it.
            glm::vec2 snapped = delta;
            if (m_snap && !g.drag->nodes.empty()) {
                glm::vec2 anchor = g.drag->nodes.front().second;
                for (const auto& [id, p] : g.drag->nodes)
                    if (nodeKey(id) == g.pressHit)
                        anchor = p;
                snapped = glm::round((anchor + delta) / kSnapStep) * kSnapStep - anchor;
            }
            std::vector<std::pair<std::string, glm::vec2>> moved;
            for (const auto& [id, p] : g.drag->nodes)
                moved.emplace_back(id, p + snapped);
            std::vector<edit::DocEdit> edits = edit::moveGraphNodes(m_doc, moved).edits;
            for (const auto& [c, p] : g.drag->comments)
                edits.push_back(edit::DocEdit::set(edit::DocPointer("/comments/" + std::to_string(c) + "/position"),
                                                   edit::positionJson(p + snapped)));
            if (snapped != g.drag->applied) {
                g.drag->applied = snapped;
                m_doc.apply(g.drag->nodes.size() + g.drag->comments.size() == 1 ? "move" : "move nodes", edits, g.drag->token);
            }
        }
    }
    // Linking: the verdict on the pin under the mouse, worked out once per pin.
    if (g.linking && hit.kind == Hit::Kind::Pin) {
        const std::string key = hit.node + "." + hit.pin;
        if (g.verdictFor != key) {
            g.verdictFor = key;
            g.verdict = edit::linkGraphPins(m_doc, *g.linking, {hit.node, hit.pin}, graphCheckOptions());
        }
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (g.linking) {
            if (hit.kind == Hit::Kind::Pin && !(hit.node == g.linking->node && hit.pin == g.linking->pin)) {
                if (g.verdict.ok() && g.verdictFor == hit.node + "." + hit.pin) {
                    if (m_doc.apply("link", g.verdict.edits))
                        setStatus("Linked " + g.linking->text() + " to " + hit.node + "." + hit.pin);
                } else {
                    setStatus("Can't link: " + g.verdict.error, true);
                }
            } else if (hit.kind == Hit::Kind::None && hovered) { // dropped on nothing: add a node there
                g.openPalette = true;
                g.paletteAt = toCanvas(mouse);
                g.paletteFrom = g.linking;
            }
            g.linking.reset();
            g.verdictFor.clear();
        }
        if (g.boxSelecting) {
            const glm::vec2 a = glm::min(g.pressAt, mouse), b = glm::max(g.pressAt, mouse);
            if (glm::length(b - a) > kClickSlop)
                for (const DrawNode& d : nodes) {
                    const glm::vec2 lo = toScreen(d.pos), hi = toScreen(d.pos + d.size);
                    if (lo.x <= b.x && hi.x >= a.x && lo.y <= b.y && hi.y >= a.y && !selected(nodeKey(d.id)))
                        m_selection.push_back(nodeKey(d.id));
                }
        }
        if (g.drag && g.drag->token && m_doc.undoLabel().size())
            m_checkedRevision = ~0ull;
        g.drag.reset();
        g.boxSelecting = false;
        g.pressed = false;
    }
    if (g.linking && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        g.linking.reset();
        g.verdictFor.clear();
    }

    // Drawing.
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(30, 32, 36, 255));
    // The grid.
    for (const float step : {kSnapStep * 4.0f, kSnapStep * 16.0f}) {
        if (step * zoom < 10.0f)
            continue;
        const ImU32 col = step > kSnapStep * 4.0f ? IM_COL32(60, 63, 70, 255) : IM_COL32(42, 44, 50, 255);
        const glm::vec2 start = glm::floor(g.pan / step) * step;
        for (float x = start.x; toScreen({x, 0}).x < m_viewMax.x; x += step)
            draw->AddLine(ImVec2(toScreen({x, 0}).x, origin.y), ImVec2(toScreen({x, 0}).x, origin.y + size.y), col);
        for (float y = start.y; toScreen({0, y}).y < m_viewMax.y; y += step)
            draw->AddLine(ImVec2(origin.x, toScreen({0, y}).y), ImVec2(origin.x + size.x, toScreen({0, y}).y), col);
    }
    const bool labels = zoom >= 0.45f;
    ImFont* imfont = ImGui::GetFont();
    const auto text = [&](glm::vec2 at, ImU32 col, const std::string& s) {
        draw->AddText(imfont, font * zoom, iv(at), col, s.c_str());
    };

    // Comments, under everything.
    for (std::size_t i = 0; i < comments.size(); ++i) {
        if (g.hiddenComments.count(i))
            continue;
        const edit::DocJson& c = comments[i];
        const glm::vec2 p = edit::positionOf(c.value("position", edit::DocJson())).value_or(glm::vec2(0.0f));
        const glm::vec2 s = edit::positionOf(c.value("size", edit::DocJson())).value_or(glm::vec2(200.0f));
        ImVec4 col(0.35f, 0.45f, 0.60f, 1.0f);
        if (c.contains("color") && c["color"].is_array() && c["color"].size() == 3)
            col = ImVec4(c["color"][0].get<float>(), c["color"][1].get<float>(), c["color"][2].get<float>(), 1.0f);
        const glm::vec2 lo = toScreen(p), hi = toScreen(p + s);
        col.w = 0.18f;
        draw->AddRectFilled(iv(lo), iv(hi), ImGui::ColorConvertFloat4ToU32(col), 6.0f * zoom);
        col.w = 0.55f;
        draw->AddRectFilled(iv(lo), ImVec2(hi.x, lo.y + (font + 10.0f) * zoom), ImGui::ColorConvertFloat4ToU32(col),
                            6.0f * zoom, ImDrawFlags_RoundCornersTop);
        draw->AddRect(iv(lo), iv(hi), selected(commentKey(i)) ? IM_COL32(255, 185, 60, 255) : IM_COL32(255, 255, 255, 40),
                      6.0f * zoom, 0, selected(commentKey(i)) ? 2.0f : 1.0f);
        if (labels)
            text(lo + glm::vec2(8.0f, 5.0f) * zoom, IM_COL32(240, 240, 240, 255), str(c, "text"));
        draw->AddTriangleFilled(ImVec2(hi.x - 10, hi.y - 2), ImVec2(hi.x - 2, hi.y - 10), ImVec2(hi.x - 2, hi.y - 2),
                                IM_COL32(255, 255, 255, 70));
    }

    // Links.
    const auto bezier = [&](glm::vec2 a, glm::vec2 b, ImU32 col, float thickness) {
        const float bend = std::max(40.0f, std::abs(b.x - a.x) * 0.5f);
        draw->AddBezierCubic(iv(a), iv(a + glm::vec2(bend, 0)), iv(b - glm::vec2(bend, 0)), iv(b), col, thickness);
    };
    for (std::size_t i = 0; i < links.size(); ++i) {
        const auto from = edit::parseGraphPin(str(links[i], "from"));
        const auto to = edit::parseGraphPin(str(links[i], "to"));
        const DrawNode* a = from ? findDraw(from->node) : nullptr;
        const DrawNode* b = to ? findDraw(to->node) : nullptr;
        if (!a || !b || !a->decl || !b->decl)
            continue;
        const int op = a->decl->outputIndex(from->pin), ip = b->decl->inputIndex(to->pin);
        if (op < 0 || ip < 0)
            continue;
        const script::ValueType t = pinType(*a, true, static_cast<std::size_t>(op));
        const bool sel = selected(linkKey(i));
        const bool hot = hit.kind == Hit::Kind::Link && hit.index == i;
        bezier(pinAt(*a, true, static_cast<std::size_t>(op)), pinAt(*b, false, static_cast<std::size_t>(ip)),
               sel ? IM_COL32(255, 185, 60, 255) : typeColor(t, hot ? 1.0f : 0.8f),
               (t.isExec() ? 3.0f : 2.0f) * std::max(zoom, 0.6f) + (sel || hot ? 1.5f : 0.0f));
    }

    // Nodes.
    std::set<std::string> errorNodes, warningNodes;
    for (const script::Diagnostic& d : g.checked.diagnostics)
        (d.severity == script::Diagnostic::Severity::Error ? errorNodes : warningNodes).insert(d.node);
    // The script debugger: breakpoints, what ran (glowing for two seconds,
    // with its latest values) and the node a paused room stopped at.
    const std::string debugKey = graphDebugKey();
    const auto& debugTrace = m_debugger.trace(debugKey);
    const auto& debugStop = m_debugger.stop();
    const double debugNow = monotonicSeconds();
    for (const DrawNode& d : nodes) {
        const glm::vec2 lo = toScreen(d.pos), hi = toScreen(d.pos + d.size);
        if (hi.x < m_viewMin.x || hi.y < m_viewMin.y || lo.x > m_viewMax.x || lo.y > m_viewMax.y)
            continue;
        const float r = 6.0f * zoom;
        const auto run = debugTrace.find(d.id);
        const bool ran = run != debugTrace.end();
        const bool stoppedHere = debugStop && debugStop->script == debugKey && debugStop->node == d.id;
        if (ran && !stoppedHere) {
            const float age = static_cast<float>(debugNow - run->second.lastSeen);
            if (age < 2.0f) {
                const auto alpha = static_cast<int>(170.0f * (1.0f - age / 2.0f));
                const glm::vec2 grow(3.0f * zoom);
                draw->AddRect(iv(lo - grow), iv(hi + grow), IM_COL32(90, 230, 120, alpha), r + 3.0f * zoom, 0, 3.0f);
            }
        }
        draw->AddRectFilled(iv(lo), iv(hi), IM_COL32(36, 38, 44, 240), r);
        draw->AddRectFilled(iv(lo), ImVec2(hi.x, lo.y + header * zoom), kindColor(d.decl), r, ImDrawFlags_RoundCornersTop);
        const bool sel = selected(nodeKey(d.id));
        const ImU32 border = sel                       ? IM_COL32(255, 185, 60, 255)
                             : errorNodes.count(d.id)   ? IM_COL32(255, 95, 85, 255)
                             : warningNodes.count(d.id) ? IM_COL32(230, 190, 80, 255)
                             : hit.kind == Hit::Kind::Node && hit.node == d.id ? IM_COL32(255, 255, 255, 110)
                                                                               : IM_COL32(0, 0, 0, 160);
        draw->AddRect(iv(lo), iv(hi), border, r, 0, sel || errorNodes.count(d.id) ? 2.0f : 1.0f);
        if (stoppedHere) {
            const glm::vec2 grow(3.0f * zoom);
            draw->AddRect(iv(lo - grow), iv(hi + grow), IM_COL32(255, 212, 76, 255), r + 3.0f * zoom, 0, 3.0f);
            const float y = lo.y + header * zoom * 0.5f, x = lo.x - 24.0f * zoom, s = 7.0f * std::max(zoom, 0.6f);
            draw->AddTriangleFilled(ImVec2(x - s, y - s), ImVec2(x - s, y + s), ImVec2(x + s, y), IM_COL32(255, 212, 76, 255));
        }
        if (m_debugger.hasBreakpoint(debugKey, d.id))
            draw->AddCircleFilled(ImVec2(lo.x - 10.0f * zoom, lo.y + header * zoom * 0.5f), 5.5f * std::max(zoom, 0.6f),
                                  IM_COL32(230, 60, 55, 255));
        if (labels)
            text(lo + glm::vec2(10.0f, 5.0f) * zoom, IM_COL32(255, 255, 255, 255), titleOf(d.decl, *d.json));
        if (labels && ran) {
            const std::string count = "x" + std::to_string(run->second.count);
            const float w = ImGui::CalcTextSize(count.c_str()).x * zoom;
            text({hi.x - w - 8.0f * zoom, lo.y + 5.0f * zoom}, IM_COL32(150, 240, 170, 255), count);
        }
        if (!d.decl)
            continue;
        const auto drawPin = [&](bool output, std::size_t i, const script::PinDecl& p) {
            const glm::vec2 at = pinAt(d, output, i);
            const script::ValueType t = pinType(d, output, i);
            const bool isLinked = linked.count(d.id + "." + p.name) > 0;
            const float s = 5.0f * std::max(zoom, 0.6f);
            const bool hot = hit.kind == Hit::Kind::Pin && hit.node == d.id && hit.pin == p.name;
            ImU32 col = typeColor(t);
            if (g.linking && hot && g.verdictFor == d.id + "." + p.name)
                col = g.verdict.ok() ? IM_COL32(90, 230, 110, 255) : IM_COL32(255, 80, 70, 255);
            if (t.isExec()) {
                const ImVec2 a(at.x - s, at.y - s), b(at.x - s, at.y + s), c(at.x + s, at.y);
                if (isLinked || hot)
                    draw->AddTriangleFilled(a, b, c, col);
                else
                    draw->AddTriangle(a, b, c, col, 1.5f);
            } else if (t.list) {
                if (isLinked || hot)
                    draw->AddRectFilled(ImVec2(at.x - s, at.y - s), ImVec2(at.x + s, at.y + s), col);
                else
                    draw->AddRect(ImVec2(at.x - s, at.y - s), ImVec2(at.x + s, at.y + s), col, 0, 0, 1.5f);
            } else if (isLinked || hot) {
                draw->AddCircleFilled(iv(at), s, col);
            } else {
                draw->AddCircle(iv(at), s, col, 0, 1.5f);
            }
            if (!labels)
                return;
            // Debugger values: what an output last held, what a paused node's inputs hold.
            if (!t.isExec() && ((output && ran) || (!output && stoppedHere))) {
                const auto& list = output ? run->second.outputs : debugStop->inputs;
                for (const auto& v : list) {
                    if (v.pin != p.name)
                        continue;
                    std::string shown = v.value;
                    if (shown.size() > 18)
                        shown = shown.substr(0, 17) + "...";
                    const float w = ImGui::CalcTextSize(shown.c_str()).x * zoom;
                    const float x = output ? at.x + 10.0f * zoom : at.x - w - 10.0f * zoom;
                    const float y = at.y - font * zoom * 0.5f;
                    draw->AddRectFilled(ImVec2(x - 3.0f * zoom, y - 1.0f), ImVec2(x + w + 3.0f * zoom, y + font * zoom + 1.0f),
                                        IM_COL32(18, 30, 22, 230), 3.0f * zoom);
                    text({x, y}, output ? IM_COL32(150, 240, 170, 255) : IM_COL32(255, 212, 76, 255), shown);
                    break;
                }
            }
            const bool showName = !(t.isExec() && (p.name == "exec" || p.name == "then"));
            if (output) {
                if (showName) {
                    const float w = ImGui::CalcTextSize(p.name.c_str()).x * zoom;
                    text({at.x - w - 12.0f * zoom, at.y - font * zoom * 0.5f}, IM_COL32(215, 220, 228, 255), p.name);
                }
                return;
            }
            if (showName)
                text({at.x + 12.0f * zoom, at.y - font * zoom * 0.5f}, IM_COL32(215, 220, 228, 255), p.name);
            if (!t.isExec() && script::hasLiteral(t) && !isLinked) {
                edit::DocJson value = d.json->contains("inputs") && (*d.json)["inputs"].is_object() &&
                                              (*d.json)["inputs"].contains(p.name)
                                          ? (*d.json)["inputs"][p.name]
                                          : edit::DocJson();
                const bool given = !value.is_null();
                if (!given)
                    value = edit::DocJson::parse((p.defaultValue.is_null() ? script::zeroLiteral(t) : p.defaultValue).dump());
                std::string shown = graphLiteralText(t, value);
                if (shown.size() > 12)
                    shown = shown.substr(0, 11) + "…";
                const float x = at.x + (12.0f + ImGui::CalcTextSize(p.name.c_str()).x + 6.0f) * zoom;
                const bool hotLiteral = hit.kind == Hit::Kind::Literal && hit.node == d.id && hit.pin == p.name;
                const ImVec2 tl(x - 3.0f * zoom, at.y - font * zoom * 0.5f - 1.0f);
                const ImVec2 br(x + ImGui::CalcTextSize(shown.c_str()).x * zoom + 3.0f * zoom, at.y + font * zoom * 0.5f + 1.0f);
                draw->AddRectFilled(tl, br, hotLiteral ? IM_COL32(80, 85, 95, 255) : IM_COL32(24, 25, 29, 255), 3.0f * zoom);
                text({x, at.y - font * zoom * 0.5f}, given ? IM_COL32(170, 210, 255, 255) : IM_COL32(130, 140, 155, 255), shown);
            }
        };
        for (std::size_t i = 0; i < d.decl->inputs.size(); ++i)
            drawPin(false, i, d.decl->inputs[i]);
        for (std::size_t i = 0; i < d.decl->outputs.size(); ++i)
            drawPin(true, i, d.decl->outputs[i]);
    }

    // The link being drawn, and the box being dragged.
    if (g.linking) {
        if (const DrawNode* a = findDraw(g.linking->node); a && a->decl) {
            const int op = a->decl->outputIndex(g.linking->pin);
            const int ip = a->decl->inputIndex(g.linking->pin);
            const bool output = op >= 0;
            const std::size_t i = static_cast<std::size_t>(output ? op : ip);
            const glm::vec2 at = pinAt(*a, output, i);
            const ImU32 col = typeColor(pinType(*a, output, i));
            if (output)
                bezier(at, mouse, col, 2.5f);
            else
                bezier(mouse, at, col, 2.5f);
        }
    }
    if (g.boxSelecting && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        draw->AddRectFilled(iv(g.pressAt), iv(mouse), IM_COL32(255, 185, 60, 30));
        draw->AddRect(iv(g.pressAt), iv(mouse), IM_COL32(255, 185, 60, 160));
    }
    // A ghost of the node being placed.
    if (hovered && m_placing && m_placing->kind == "node") {
        const std::string type = m_placing->name.substr(0, m_placing->name.find(':'));
        const script::NodeDecl* decl = script::findNode(type);
        const glm::vec2 s = graphNodeSize(decl, edit::DocJson{{"type", type}}) * zoom;
        draw->AddRectFilled(iv(mouse), iv(mouse + s), IM_COL32(255, 185, 60, 40), 6.0f * zoom);
        draw->AddRect(iv(mouse), iv(mouse + s), IM_COL32(255, 185, 60, 160), 6.0f * zoom);
    }

    // What is going on, over the canvas.
    std::string hint;
    if (m_placing && m_placing->kind == "node")
        hint = "Click to add " + m_placing->name + "   Shift+click: add more   Esc: stop";
    else if (g.linking)
        hint = g.verdictFor.empty() || hit.kind != Hit::Kind::Pin
                   ? "Drop on a pin to link, or on the canvas to add a node there   Esc: stop"
                   : (g.verdict.ok() ? "Release to link" : "Can't link: " + g.verdict.error);
    else
        hint = "RMB: add node (drag: pan)   Wheel: zoom   Drag pins to link (Alt+click: break)   F: frame   Del: delete";
    draw->AddText(ImVec2(origin.x + 8, origin.y + 8), IM_COL32(255, 255, 255, 170), hint.c_str());
    if (!g.focus.empty()) {
        const std::string note = std::format("Showing one event: {} nodes hidden", g.hidden.size());
        draw->AddText(ImVec2(origin.x + 8, origin.y + 8 + ImGui::GetTextLineHeightWithSpacing()), IM_COL32(255, 200, 90, 220),
                      note.c_str());
    }
    if (!m_status.empty()) {
        const float y = origin.y + size.y - ImGui::GetTextLineHeight() - 8.0f;
        const ImVec2 extent = ImGui::CalcTextSize(m_status.c_str());
        draw->AddRectFilled(ImVec2(origin.x + 4, y - 2), ImVec2(origin.x + 12 + extent.x, y + extent.y + 2),
                            IM_COL32(20, 20, 22, 190), 3.0f);
        draw->AddText(ImVec2(origin.x + 8, y), m_statusBad ? IM_COL32(255, 120, 105, 255) : IM_COL32(220, 225, 230, 255),
                      m_status.c_str());
    }
    draw->PopClipRect();

    // Tooltips: a node's description, a pin's type.
    if (hovered && !g.linking && !g.drag && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        if (hit.kind == Hit::Kind::Pin) {
            if (const DrawNode* d = findDraw(hit.node); d && d->decl) {
                const int i = hit.output ? d->decl->outputIndex(hit.pin) : d->decl->inputIndex(hit.pin);
                const script::PinDecl& p = hit.output ? d->decl->outputs[static_cast<std::size_t>(i)]
                                                      : d->decl->inputs[static_cast<std::size_t>(i)];
                ImGui::SetTooltip("%s: %s\n%s", p.name.c_str(),
                                  script::typeName(pinType(*d, hit.output, static_cast<std::size_t>(i))).c_str(),
                                  p.description.c_str());
            }
        } else if (hit.kind == Hit::Kind::Node) {
            if (const DrawNode* d = findDraw(hit.node); d && d->decl) {
                std::string tip = d->decl->title + " (" + d->decl->type + ")\n" + d->decl->description;
                if (const auto run = debugTrace.find(d->id); run != debugTrace.end()) {
                    tip += "\n\nRan " + std::to_string(run->second.count) + " times since the debugger attached; last:";
                    for (const auto& v : run->second.inputs)
                        tip += "\n  " + v.pin + " = " + v.value;
                    for (const auto& v : run->second.outputs)
                        tip += "\n  -> " + v.pin + " = " + v.value;
                }
                if (m_debugger.hasBreakpoint(debugKey, d->id))
                    tip += "\n\nBreakpoint (F9 to remove)";
                ImGui::SetTooltip("%s", tip.c_str());
            }
        }
    }
    drawGraphPalette();
    drawGraphLiteralPopup();
}

void Editor::drawGraphPalette()
{
    GraphView& g = *m_graphView;
    if (g.openPalette) {
        ImGui::OpenPopup("##graphpalette");
        g.openPalette = false;
        g.paletteFilter[0] = '\0';
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(260, 120), ImVec2(360, 460));
    if (!ImGui::BeginPopup("##graphpalette"))
        return;
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-FLT_MIN);
    const bool enter = ImGui::InputTextWithHint("##filter", "Search nodes", g.paletteFilter, sizeof(g.paletteFilter),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
    if (g.paletteFrom)
        ImGui::TextDisabled("Linked to %s", g.paletteFrom->text().c_str());
    // From a pin: only nodes with a pin of the other side and kind that could take it.
    std::optional<script::ValueType> fromType;
    bool fromOutput = false;
    if (g.paletteFrom) {
        const int ci = g.checked.graph.findNode(g.paletteFrom->node);
        if (ci >= 0) {
            const script::Node& n = g.checked.graph.nodes[static_cast<std::size_t>(ci)];
            if (n.decl) {
                const int op = n.decl->outputIndex(g.paletteFrom->pin), ip = n.decl->inputIndex(g.paletteFrom->pin);
                fromOutput = op >= 0;
                if (op >= 0)
                    fromType = n.outputType(static_cast<std::size_t>(op));
                else if (ip >= 0)
                    fromType = n.inputType(static_cast<std::size_t>(ip));
            }
        }
    }
    const auto fits = [&](const script::NodeDecl& d) {
        if (!fromType)
            return true;
        for (const script::PinDecl& p : fromOutput ? d.inputs : d.outputs) {
            if (p.type.isExec() != fromType->isExec())
                continue;
            if (p.wildcard || fromType->isExec() ||
                (fromOutput ? script::canConvert(*fromType, p.type) : script::canConvert(p.type, *fromType)))
                return true;
        }
        return false;
    };
    ImGui::BeginChild("##list", ImVec2(0, 340), ImGuiChildFlags_None);
    std::optional<std::string> chosen;
    std::string first, firstTitle;
    int firstRank = -1;
    // Enter adds the best match: the first of those that rank highest.
    const auto offer = [&](const std::string& what, const std::string& title) {
        const int rank = matchRank(title, g.paletteFilter);
        if (rank > firstRank) {
            first = what, firstTitle = title, firstRank = rank;
        }
    };
    // Variables first: their get and set nodes, ready set.
    const edit::DocJson& vars = m_doc.json().contains("variables") && m_doc.json()["variables"].is_array()
                                    ? m_doc.json()["variables"]
                                    : edit::DocJson::array();
    bool header = false;
    for (const edit::DocJson& v : vars) {
        const std::string name = str(v, "name");
        for (const char* type : {"var.get", "var.set"}) {
            const std::string label = std::string(type == std::string("var.get") ? "Get " : "Set ") + name;
            if (name.empty() || !matches(label, g.paletteFilter) || !fits(*script::findNode(type)))
                continue;
            if (!header) {
                ImGui::SeparatorText("Variables");
                header = true;
            }
            const std::string what = std::string(type) + ":" + name;
            offer(what, label);
            if (ImGui::Selectable(label.c_str()))
                chosen = what;
        }
    }
    std::string category;
    for (const script::NodeDecl& d : script::nodeRegistry()) {
        if (!fits(d) || !(matches(d.title, g.paletteFilter) || matches(d.type, g.paletteFilter) ||
                          matches(d.category, g.paletteFilter)))
            continue;
        if (d.category != category) {
            category = d.category;
            ImGui::SeparatorText(category.c_str());
        }
        offer(d.type, d.title);
        ImGui::PushID(d.type.c_str());
        if (ImGui::Selectable(d.title.c_str()))
            chosen = d.type;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("%s\n%s", d.type.c_str(), d.description.c_str());
        ImGui::PopID();
    }
    if (first.empty())
        ImGui::TextDisabled("No node matches");
    ImGui::EndChild();
    if (!first.empty() && g.paletteFilter[0])
        ImGui::TextDisabled("Enter adds %s", firstTitle.c_str());
    if (enter && !first.empty())
        chosen = first;
    if (chosen) {
        placeGraphNode(*chosen, g.paletteAt, g.paletteFrom);
        g.paletteFrom.reset();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void Editor::drawGraphLiteralPopup()
{
    GraphView& g = *m_graphView;
    if (g.openLiteral) {
        ImGui::OpenPopup("##literal");
        g.openLiteral = false;
    }
    if (!ImGui::BeginPopup("##literal"))
        return;
    const auto i = g.literalPin ? edit::findGraphNode(m_doc, g.literalPin->node) : std::nullopt;
    const int ci = g.literalPin ? g.checked.graph.findNode(g.literalPin->node) : -1;
    if (!i || ci < 0) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const script::Node& n = g.checked.graph.nodes[static_cast<std::size_t>(ci)];
    const int p = n.decl ? n.decl->inputIndex(g.literalPin->pin) : -1;
    if (p < 0) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const script::PinDecl& pd = n.decl->inputs[static_cast<std::size_t>(p)];
    const script::ValueType t = n.inputType(static_cast<std::size_t>(p));
    ImGui::Text("%s.%s", g.literalPin->node.c_str(), pd.name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", script::typeName(t).c_str());
    const edit::DocJson& node = edit::graphNodes(m_doc)[*i];
    edit::DocJson value = node.contains("inputs") && node["inputs"].is_object() && node["inputs"].contains(pd.name)
                              ? node["inputs"][pd.name]
                              : edit::DocJson::parse((pd.defaultValue.is_null() ? script::zeroLiteral(t) : pd.defaultValue).dump());
    ImGui::SetNextItemWidth(220.0f);
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    if (graphLiteralWidget("##value", t, pd.options, value))
        applyGraph("set " + pd.name, edit::setGraphLiteral(m_doc, g.literalPin->node, pd.name, value), itemToken());
    if (ImGui::Button("Default"))
        applyGraph("reset " + pd.name, edit::setGraphLiteral(m_doc, g.literalPin->node, pd.name, nullptr));
    if (!pd.description.empty())
        ImGui::TextDisabled("%s", pd.description.c_str());
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))
        ImGui::CloseCurrentPopup(); // the field has taken its value as Enter left it
    ImGui::EndPopup();
}

std::string Editor::graphLiteralText(script::ValueType t, const edit::DocJson& v) const
{
    if (v.is_null())
        return "?";
    switch (t.base) {
    case script::BaseType::Bool: return v.is_boolean() ? (v.get<bool>() ? "true" : "false") : v.dump();
    case script::BaseType::Int:
    case script::BaseType::Float: return v.is_number() ? edit::formatNumber(v.get<double>()) : v.dump();
    case script::BaseType::Vec3:
        if (v.is_array() && v.size() == 3 && v[0].is_number() && v[1].is_number() && v[2].is_number())
            return std::format("{}, {}, {}", edit::formatNumber(v[0].get<double>()), edit::formatNumber(v[1].get<double>()),
                               edit::formatNumber(v[2].get<double>()));
        return v.dump();
    case script::BaseType::String: return v.is_string() ? "\"" + v.get<std::string>() + "\"" : v.dump();
    case script::BaseType::Team:
        if (v.is_number_integer())
            return v.get<int>() < 0 ? "none" : sim::teamName(v.get<int>());
        return v.dump();
    case script::BaseType::Entity:
        if (v.is_string()) {
            for (const auto& [id, name] : m_graphView->entities)
                if (id == v.get<std::string>())
                    return name.empty() ? id.substr(0, 8) : name;
            return v.get<std::string>().empty() ? "none" : v.get<std::string>().substr(0, 8);
        }
        return v.dump();
    default: return v.dump();
    }
}

bool Editor::graphLiteralWidget(const char* id, script::ValueType t, const std::vector<std::string>& options,
                                edit::DocJson& value)
{
    switch (t.base) {
    case script::BaseType::Bool: {
        bool b = value.is_boolean() && value.get<bool>();
        if (ImGui::Checkbox(id, &b)) {
            value = b;
            return true;
        }
        return false;
    }
    case script::BaseType::Int: {
        int v = value.is_number() ? value.get<int>() : 0;
        if (ImGui::DragInt(id, &v, 0.2f)) {
            value = v;
            return true;
        }
        return false;
    }
    case script::BaseType::Float: {
        float v = value.is_number() ? value.get<float>() : 0.0f;
        if (ImGui::DragFloat(id, &v, 0.05f, 0.0f, 0.0f, "%.3f")) {
            value = edit::numberJson(std::round(static_cast<double>(v) * 1000.0) / 1000.0);
            return true;
        }
        return false;
    }
    case script::BaseType::Vec3: {
        float v[3] = {0, 0, 0};
        if (value.is_array() && value.size() == 3)
            for (int i = 0; i < 3; ++i)
                v[i] = value[static_cast<std::size_t>(i)].is_number() ? value[static_cast<std::size_t>(i)].get<float>() : 0.0f;
        if (ImGui::DragFloat3(id, v, 0.05f, 0.0f, 0.0f, "%.2f")) {
            value = edit::DocJson::array();
            for (const float f : v)
                value.push_back(edit::numberJson(std::round(static_cast<double>(f) * 100.0) / 100.0));
            return true;
        }
        return false;
    }
    case script::BaseType::String: {
        const std::string current = value.is_string() ? value.get<std::string>() : std::string();
        if (!options.empty()) {
            bool changed = false;
            if (ImGui::BeginCombo(id, current.c_str())) {
                for (const std::string& o : options)
                    if (ImGui::Selectable(o.c_str(), o == current)) {
                        value = o;
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            return changed;
        }
        if (const auto s = textField(id, current, script::kMaxStringLength)) {
            value = *s;
            return true;
        }
        return false;
    }
    case script::BaseType::Team: {
        const int current = value.is_number_integer() ? value.get<int>() : -1;
        bool changed = false;
        if (ImGui::BeginCombo(id, current < 0 ? "none" : sim::teamName(current))) {
            for (int team = -1; team <= 3; ++team)
                if (ImGui::Selectable(team < 0 ? "none" : sim::teamName(team), team == current)) {
                    value = team;
                    changed = true;
                }
            ImGui::EndCombo();
        }
        return changed;
    }
    case script::BaseType::Entity: {
        const std::string current = value.is_string() ? value.get<std::string>() : std::string();
        bool changed = false;
        if (ImGui::BeginCombo(id, graphLiteralText(t, value).c_str())) {
            for (const auto& [eid, name] : m_graphView->entities) {
                ImGui::PushID(eid.c_str());
                if (ImGui::Selectable(name.empty() ? eid.c_str() : name.c_str(), eid == current)) {
                    value = eid;
                    changed = true;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", eid.c_str());
                ImGui::PopID();
            }
            if (m_graphView->entities.empty())
                ImGui::TextDisabled("Open the script from its map to pick its entities");
            ImGui::EndCombo();
        }
        return changed;
    }
    default: ImGui::TextDisabled("(links only)"); return false;
    }
}

// ---------------------------------------------------------------------------
// The panels
// ---------------------------------------------------------------------------

void Editor::drawGraphOutliner()
{
    GraphView& g = *m_graphView;
    ImGui::TextColored(ImVec4(0.6f, 0.75f, 1.0f, 1.0f), "%s", g.name.c_str());
    ImGui::TextDisabled("%s", m_doc.path().empty() ? "(not saved yet)" : m_doc.path().filename().string().c_str());
    static char filter[64] = {};
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##filter", "Filter", filter, sizeof(filter));
    ImGui::BeginChild("##graphlist");
    const auto centreOn = [&](const std::string& id) {
        if (const auto it = g.boxes.find(id); it != g.boxes.end())
            g.pan = it->second.first + it->second.second * 0.5f - (m_viewMax - m_viewMin) * 0.5f / g.zoom;
    };
    if (ImGui::CollapsingHeader("Events and hooks", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (const edit::DocJson& n : edit::graphNodes(m_doc)) {
            const script::NodeDecl* d = declOf(n);
            if (!d || (d->kind != script::NodeKind::Event && d->kind != script::NodeKind::Hook))
                continue;
            const std::string id = str(n, "id");
            if (!matches(titleOf(d, n) + " " + id, filter))
                continue;
            const bool sel = std::find(m_selection.begin(), m_selection.end(), nodeKey(id)) != m_selection.end();
            // Click: select and centre on it. Double click: show it alone (again: show every event).
            if (ImGui::Selectable((titleOf(d, n) + "##" + id).c_str(), sel || g.focus == id,
                                  ImGuiSelectableFlags_AllowDoubleClick)) {
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    setGraphFocus(g.focus == id ? std::string() : id);
                    m_selection = {nodeKey(id)};
                } else {
                    if (g.hidden.count(id))
                        setGraphFocus({});
                    m_selection = {nodeKey(id)};
                    centreOn(id);
                }
            }
            if (ImGui::BeginPopupContextItem()) {
                if (g.focus != id && ImGui::MenuItem("Show only this"))
                    setGraphFocus(id);
                if (!g.focus.empty() && ImGui::MenuItem("Show every event"))
                    setGraphFocus({});
                ImGui::EndPopup();
            }
        }
    }
    if (ImGui::CollapsingHeader("Nodes")) {
        for (const edit::DocJson& n : edit::graphNodes(m_doc)) {
            const script::NodeDecl* d = declOf(n);
            const std::string id = str(n, "id");
            if (!matches(titleOf(d, n) + " " + id, filter))
                continue;
            const bool sel = std::find(m_selection.begin(), m_selection.end(), nodeKey(id)) != m_selection.end();
            const bool hiddenNode = g.hidden.count(id) > 0;
            if (hiddenNode)
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            const bool clicked = ImGui::Selectable((titleOf(d, n) + "##" + id).c_str(), sel);
            if (hiddenNode) {
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                    ImGui::SetTooltip("Hidden: in another event's chain (click to show every event)");
            }
            if (clicked) {
                if (hiddenNode)
                    setGraphFocus({});
                const ImGuiIO& io = ImGui::GetIO();
                if (io.KeyCtrl)
                    m_selection.push_back(nodeKey(id));
                else
                    m_selection = {nodeKey(id)};
                centreOn(id);
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%s", id.c_str());
        }
    }
    ImGui::EndChild();
}

void Editor::drawGraphAddPanel()
{
    static char filter[64] = {};
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##filter", "Search nodes", filter, sizeof(filter));
    ImGui::TextDisabled("Drag onto the canvas, or click then click there.");
    ImGui::BeginChild("##nodes");
    const auto item = [&](const std::string& what, const std::string& shown, const std::string& tip) {
        const Placeable p{"node", what};
        const bool on = m_placing && *m_placing == p;
        ImGui::PushID(what.c_str());
        if (ImGui::Selectable(shown.c_str(), on)) {
            if (on)
                m_placing.reset();
            else
                m_placing = p;
        }
        if (!tip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("%s", tip.c_str());
        if (ImGui::BeginDragDropSource()) {
            PlaceablePayload payload;
            std::snprintf(payload.kind, sizeof(payload.kind), "node");
            std::snprintf(payload.name, sizeof(payload.name), "%s", what.c_str());
            ImGui::SetDragDropPayload(kPlaceablePayload, &payload, sizeof(payload));
            ImGui::Text("Add %s", shown.c_str());
            ImGui::EndDragDropSource();
        }
        ImGui::PopID();
    };
    const edit::DocJson& vars = m_doc.json().contains("variables") && m_doc.json()["variables"].is_array()
                                    ? m_doc.json()["variables"]
                                    : edit::DocJson::array();
    if (!vars.empty() && ImGui::CollapsingHeader("Variables", ImGuiTreeNodeFlags_DefaultOpen))
        for (const edit::DocJson& v : vars) {
            const std::string name = str(v, "name");
            if (name.empty())
                continue;
            if (matches("Get " + name, filter))
                item("var.get:" + name, "Get " + name, str(v, "description"));
            if (matches("Set " + name, filter))
                item("var.set:" + name, "Set " + name, str(v, "description"));
        }
    std::string category;
    bool open = false;
    for (const script::NodeDecl& d : script::nodeRegistry()) {
        if (!(matches(d.title, filter) || matches(d.type, filter) || matches(d.category, filter)))
            continue;
        if (d.category != category) {
            category = d.category;
            open = ImGui::CollapsingHeader(category.c_str(), filter[0] ? ImGuiTreeNodeFlags_DefaultOpen : 0);
        }
        if (open)
            item(d.type, d.title, d.type + "\n" + d.description);
    }
    ImGui::EndChild();
}

void Editor::inspectGraph()
{
    for (auto it = m_selection.rbegin(); it != m_selection.rend(); ++it) {
        if (const auto id = nodeOf(*it))
            return inspectGraphNode(*id);
        if (const auto c = indexAfter(*it, kCommentPrefix))
            return inspectGraphComment(*c);
        if (const auto l = indexAfter(*it, kLinkPrefix))
            return inspectGraphLink(*l);
    }
    // The script itself: its name, description and variables.
    ImGui::SeparatorText("Script");
    const edit::DocJson& j = m_doc.json();
    ImGui::TextDisabled("Name");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (const auto name = textField("##name", str(j, "name"), script::Limits{}.nameLength))
        m_doc.set("rename the script", edit::DocPointer("/name"), *name);
    ImGui::TextDisabled("Description");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (const auto text = textField("##description", str(j, "description"), script::Limits{}.descriptionLength))
        m_doc.set("describe the script", edit::DocPointer("/description"), *text);

    ImGui::SeparatorText("Variables");
    ImGui::TextWrapped("Room variables are one value for the room; tank variables one per tank (their get and set "
                       "nodes take a tank).");
    const edit::DocJson vars = j.contains("variables") && j["variables"].is_array() ? j["variables"] : edit::DocJson::array();
    std::optional<std::size_t> remove;
    for (std::size_t i = 0; i < vars.size(); ++i) {
        const edit::DocJson& v = vars[i];
        const std::string base = "/variables/" + std::to_string(i);
        ImGui::PushID(static_cast<int>(i));
        ImGui::Separator();
        const std::string oldName = str(v, "name");
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 60.0f);
        if (const auto name = textField("##vname", oldName, script::Limits{}.nameLength)) {
            // Renamed: the nodes that use it follow.
            std::vector<edit::DocEdit> edits{edit::DocEdit::set(edit::DocPointer(base + "/name"), *name)};
            const edit::DocJson& nodes = edit::graphNodes(m_doc);
            for (std::size_t n = 0; n < nodes.size(); ++n)
                if (variableOf(nodes[n]) == oldName && !oldName.empty())
                    edits.push_back(edit::DocEdit::set(edit::DocPointer("/nodes/" + std::to_string(n) + "/settings/variable"), *name));
            m_doc.apply("rename a variable", edits);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Delete"))
            remove = i;
        const std::string type = str(v, "type", "int");
        ImGui::SetNextItemWidth(110.0f);
        if (ImGui::BeginCombo("##type", type.c_str())) {
            for (const std::string& t : variableTypes())
                if (ImGui::Selectable(t.c_str(), t == type) && t != type) {
                    std::vector<edit::DocEdit> edits{edit::DocEdit::set(edit::DocPointer(base + "/type"), t)};
                    if (v.contains("default"))
                        edits.push_back(edit::DocEdit::remove(edit::DocPointer(base + "/default")));
                    m_doc.apply("change a variable's type", edits);
                }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        const std::string scope = str(v, "scope", "room");
        ImGui::SetNextItemWidth(80.0f);
        if (ImGui::BeginCombo("##scope", scope.c_str())) {
            for (const char* s : {"room", "tank"})
                if (ImGui::Selectable(s, scope == s) && scope != s)
                    m_doc.set("change a variable's scope", edit::DocPointer(base + "/scope"), s);
            ImGui::EndCombo();
        }
        if (const auto t = script::parseType(type); t && script::hasLiteral(*t)) {
            edit::DocJson value = v.contains("default") ? v["default"] : edit::DocJson::parse(script::zeroLiteral(*t).dump());
            ImGui::TextDisabled("Starts at");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (graphLiteralWidget("##default", *t, {}, value))
                m_doc.apply("set a variable's start", {edit::DocEdit::set(edit::DocPointer(base + "/default"), value)},
                            itemToken());
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (const auto d = textField("##vdesc", str(v, "description"), script::Limits{}.descriptionLength))
            m_doc.set("describe a variable", edit::DocPointer(base + "/description"), *d);
        ImGui::PopID();
    }
    if (remove)
        m_doc.remove("delete a variable", edit::DocPointer("/variables/" + std::to_string(*remove)));
    if (ImGui::Button("Add variable")) {
        std::set<std::string> used;
        for (const edit::DocJson& v : vars)
            used.insert(str(v, "name"));
        std::string name = "value";
        for (int n = 2; used.count(name); ++n)
            name = "value" + std::to_string(n);
        const edit::DocJson v{{"name", name}, {"type", "int"}, {"scope", "room"}};
        if (j.contains("variables") && j["variables"].is_array())
            m_doc.insert("add a variable", edit::DocPointer("/variables/-"), v);
        else
            m_doc.set("add a variable", edit::DocPointer("/variables"), edit::DocJson::array({v}));
    }
    ImGui::SeparatorText("Graph");
    ImGui::Text("%zu nodes, %zu links", edit::graphNodes(m_doc).size(), edit::graphLinks(m_doc).size());
}

void Editor::inspectGraphNode(const std::string& id)
{
    GraphView& g = *m_graphView;
    const auto i = edit::findGraphNode(m_doc, id);
    if (!i)
        return;
    const edit::DocJson node = edit::graphNodes(m_doc)[*i];
    const script::NodeDecl* decl = declOf(node);
    const int ci = g.checked.graph.findNode(id);
    const script::Node* checked = ci >= 0 ? &g.checked.graph.nodes[static_cast<std::size_t>(ci)] : nullptr;
    ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f), "%s", titleOf(decl, node).c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete"))
        deleteGraphSelection();
    ImGui::SameLine();
    if (ImGui::SmallButton("Duplicate"))
        duplicateGraphSelection();
    ImGui::SameLine();
    {
        const std::string key = graphDebugKey(), nodeId = str(node, "id");
        bool breakpoint = m_debugger.hasBreakpoint(key, nodeId);
        if (ImGui::Checkbox("Breakpoint", &breakpoint))
            m_debugger.toggleBreakpoint(key, nodeId);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("Pause the room's scripts here, with the debugger attached (F9)");
    }
    ImGui::TextDisabled("%s%s", str(node, "type").c_str(), decl ? (std::string("  (") + script::kindName(decl->kind) + ")").c_str() : "");
    if (!decl) {
        ImGui::TextColored(ImVec4(1.0f, 0.48f, 0.42f, 1.0f), "Unknown node type");
        return;
    }
    ImGui::TextWrapped("%s", decl->description.c_str());
    ImGui::TextDisabled("Id");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (const auto renamed = textField("##id", id, script::Limits{}.idLength))
        if (applyGraph("rename a node", edit::renameGraphNode(m_doc, id, *renamed))) {
            m_selection = {nodeKey(*renamed)};
            m_debugger.renameBreakpoint(graphDebugKey(), id, *renamed);
        }
    if (decl->special == script::NodeSpecial::VariableGet || decl->special == script::NodeSpecial::VariableSet) {
        ImGui::TextDisabled("Variable");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        const std::string current = variableOf(node);
        if (ImGui::BeginCombo("##variable", current.empty() ? "(choose)" : current.c_str())) {
            if (m_doc.json().contains("variables") && m_doc.json()["variables"].is_array())
                for (const edit::DocJson& v : m_doc.json()["variables"]) {
                    const std::string name = str(v, "name");
                    if (ImGui::Selectable(name.c_str(), name == current) && name != current)
                        applyGraph("choose a variable", edit::setGraphNodeVariable(m_doc, id, name));
                }
            ImGui::EndCombo();
        }
    }
    // Inputs: each one's link, or its value.
    std::map<std::string, std::string> linkedFrom;
    for (const edit::DocJson& l : edit::graphLinks(m_doc))
        if (const auto to = edit::parseGraphPin(str(l, "to")); to && to->node == id)
            linkedFrom[to->pin] = str(l, "from");
    if (!decl->inputs.empty() && ImGui::BeginTable("##inputs", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Input", ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::SeparatorText("Inputs");
        for (std::size_t p = 0; p < decl->inputs.size(); ++p) {
            const script::PinDecl& pd = decl->inputs[p];
            const script::ValueType t = checked && checked->decl ? checked->inputType(p) : pd.type;
            ImGui::PushID(static_cast<int>(p));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(typeColor(t)), "%s", pd.name.c_str());
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip("%s\n%s", script::typeName(t).c_str(), pd.description.c_str());
            ImGui::TableNextColumn();
            if (const auto it = linkedFrom.find(pd.name); it != linkedFrom.end()) {
                ImGui::TextDisabled("from %s", it->second.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("Unlink"))
                    applyGraph("unlink", edit::unlinkGraphPin(m_doc, {id, pd.name}));
            } else if (t.isExec()) {
                ImGui::TextDisabled("not linked");
            } else if (!script::hasLiteral(t)) {
                ImGui::TextDisabled(pd.optional ? "none (link one)" : "needs a link");
            } else {
                const bool given = node.contains("inputs") && node["inputs"].is_object() && node["inputs"].contains(pd.name);
                edit::DocJson value = given ? node["inputs"][pd.name]
                                            : edit::DocJson::parse((pd.defaultValue.is_null() ? script::zeroLiteral(t) : pd.defaultValue).dump());
                ImGui::SetNextItemWidth(given ? -60.0f : -FLT_MIN);
                if (graphLiteralWidget("##v", t, pd.options, value))
                    applyGraph("set " + pd.name, edit::setGraphLiteral(m_doc, id, pd.name, value), itemToken());
                if (given) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Default"))
                        applyGraph("reset " + pd.name, edit::setGraphLiteral(m_doc, id, pd.name, nullptr));
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (!decl->outputs.empty()) {
        ImGui::SeparatorText("Outputs");
        for (std::size_t p = 0; p < decl->outputs.size(); ++p) {
            const script::PinDecl& pd = decl->outputs[p];
            const script::ValueType t = checked && checked->decl ? checked->outputType(p) : pd.type;
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(typeColor(t)), "%s", pd.name.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("%s  %s", script::typeName(t).c_str(), pd.description.c_str());
        }
    }
    // This node's problems.
    bool header = false;
    for (const script::Diagnostic& d : g.checked.diagnostics) {
        if (d.node != id)
            continue;
        if (!header) {
            ImGui::SeparatorText("Problems");
            header = true;
        }
        ImGui::TextColored(d.severity == script::Diagnostic::Severity::Error ? ImVec4(1.0f, 0.48f, 0.42f, 1.0f)
                                                                             : ImVec4(0.91f, 0.76f, 0.35f, 1.0f),
                           "%s%s", d.pin.empty() ? "" : (d.pin + ": ").c_str(), d.message.c_str());
    }
}

void Editor::inspectGraphComment(std::size_t index)
{
    const edit::DocJson& c = m_doc.json()["comments"][index];
    const std::string base = "/comments/" + std::to_string(index);
    ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f), "Comment");
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete"))
        deleteGraphSelection();
    ImGui::TextWrapped("A frame: moving it moves the nodes inside it. Drag its corner to resize it.");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (const auto text = textField("##text", str(c, "text"), 1024))
        m_doc.set("edit a comment", edit::DocPointer(base + "/text"), *text);
    float col[3] = {0.35f, 0.45f, 0.60f};
    if (c.contains("color") && c["color"].is_array() && c["color"].size() == 3)
        for (int i = 0; i < 3; ++i)
            col[i] = c["color"][static_cast<std::size_t>(i)].get<float>();
    if (ImGui::ColorEdit3("Colour", col))
        m_doc.apply("colour a comment",
                    {edit::DocEdit::set(edit::DocPointer(base + "/color"),
                                        edit::DocJson::array({std::round(col[0] * 100.0f) / 100.0f,
                                                              std::round(col[1] * 100.0f) / 100.0f,
                                                              std::round(col[2] * 100.0f) / 100.0f}))},
                    itemToken());
}

void Editor::inspectGraphLink(std::size_t index)
{
    const edit::DocJson& l = edit::graphLinks(m_doc)[index];
    ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f), "Link");
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete"))
        deleteGraphSelection();
    ImGui::Text("From %s", str(l, "from").c_str());
    ImGui::Text("To %s", str(l, "to").c_str());
}

} // namespace tg::editor
