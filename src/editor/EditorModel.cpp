// The model inspector: a .glb's node tree, materials and bounds, and its
// setup (colliders and attachment points), edited in its sidecar
// (tank_medium.model.json) with the same handles, undo and saving as a map.
// While it is open the map is parked, as when a prefab is edited.

#include "editor/Editor.h"

#include "core/Json.h"
#include "core/Log.h"
#include "edit/EntityFields.h"
#include "editor/Placeable.h"
#include "sim/Collision.h"

#include <imgui.h>

#include <glm/ext/matrix_transform.hpp>
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <functional>
#include <cmath>
#include <format>

namespace tg::editor
{

namespace
{

constexpr const char* COLLIDER_PREFIX = "collider:";
constexpr const char* POINT_PREFIX = "point:";

std::string ColliderKey(std::size_t index)
{
    return COLLIDER_PREFIX + std::to_string(index);
}

std::string PointKey(const std::string& name)
{
    return POINT_PREFIX + name;
}

std::optional<std::size_t> ColliderOf(const std::string& key)
{
    if (key.rfind(COLLIDER_PREFIX, 0) != 0)
    {
        return std::nullopt;
    }
    try
    {
        return static_cast<std::size_t>(std::stoul(key.substr(std::strlen(COLLIDER_PREFIX))));
    }
    catch (...)
    {
        return std::nullopt;
    }
}

std::optional<std::string> PointOf(const std::string& key)
{
    if (key.rfind(POINT_PREFIX, 0) != 0)
    {
        return std::nullopt;
    }
    return key.substr(std::strlen(POINT_PREFIX));
}

// A float as the file should have it.
edit::DocJson Num(float v)
{
    return edit::NumberJson(std::round(static_cast<double>(v) * 10000.0) / 10000.0);
}

edit::DocJson Vec(const glm::vec3& v)
{
    return edit::DocJson::array({Num(v.x), Num(v.y), Num(v.z)});
}

glm::vec3 VecOf(const edit::DocJson& j, glm::vec3 fallback = glm::vec3(0.0f))
{
    if (!j.is_array() || j.size() != 3)
    {
        return fallback;
    }
    for (int i = 0; i < 3; ++i)
    {
        if (!j[static_cast<std::size_t>(i)].is_number())
        {
            return fallback;
        }
    }
    return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()};
}

float FloatOf(const edit::DocJson& j, const char* key, float fallback)
{
    return j.is_object() && j.contains(key) && j[key].is_number() ? j[key].get<float>() : fallback;
}

// A collider as the sidecar writes it.
edit::DocJson ColliderJson(const sim::PlacedShape& c)
{
    edit::DocJson o = edit::DocJson::object();
    const bool cylinder = c.shape.type == sim::ShapeType::CYLINDER;
    o["type"] = c.shape.type == sim::ShapeType::BOX ? "box" : cylinder ? "cylinder" : "ramp";
    o["position"] = Vec(c.transform.position);
    if (c.transform.yawDegrees != 0.0f)
    {
        o["yaw"] = Num(c.transform.yawDegrees);
    }
    if (cylinder)
    {
        o["radius"] = Num(c.shape.size.x * 0.5f);
        o["height"] = Num(c.shape.size.y);
    }
    else
    {
        o["size"] = Vec(c.shape.size);
    }
    return o;
}

sim::CollisionShape CollisionOf(const sim::PlacedShape& c)
{
    return sim::CollisionShape::Make(edit::ToShapeKind(c.shape.type), c.transform.position, c.shape.size,
                                     glm::radians(c.transform.yawDegrees));
}

float SnapTo(float v, float step)
{
    return step > 0.0f ? std::round(v / step) * step : v;
}

float TurnBetween(float from, float to)
{
    float d = std::fmod(to - from, 360.0f);
    if (d > 180.0f)
    {
        d -= 360.0f;
    }
    if (d < -180.0f)
    {
        d += 360.0f;
    }
    return d;
}

bool BeginGrid(const char* id)
{
    if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp))
    {
        return false;
    }
    ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 96.0f);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
    return true;
}

void Row(const char* label, const char* help = nullptr)
{
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (help && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("%s", help);
    }
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
}

const ImVec4 SIDECAR_COLOR(1.0f, 0.6f, 0.2f, 1.0f);
const ImVec4 NODE_COLOR(0.55f, 0.7f, 0.95f, 1.0f);
const ImVec4 POINT_COLOR(0.4f, 0.95f, 0.6f, 1.0f);

const char* const POINT_HELP =
    "Named attachment points in the model's space. A chassis's turret pivot is its model's \"turret\" point, and its "
    "muzzle length runs from there to the \"muzzle\" point (the barrel tip at rest).";

} // namespace

// ---------------------------------------------------------------------------
// Opening and state
// ---------------------------------------------------------------------------

void Editor::OpenModel(const std::filesystem::path& glb)
{
    std::string error;
    auto info = edit::LoadModelInfo(glb, &error);
    if (!info)
    {
        SetStatus("Could not open the model: " + error, true);
        return;
    }
    auto drawn = render::LoadModel(m_renderer, glb, &error);
    if (!drawn)
    {
        SetStatus("Could not open the model: " + error, true);
        return;
    }
    // The sidecar is the document: the one beside it, or a new one there.
    const std::filesystem::path sidecar = sim::ModelSetupFile(glb);
    std::optional<edit::MapDocument> doc;
    std::error_code ec;
    if (std::filesystem::exists(sidecar, ec))
    {
        doc = edit::MapDocument::Load(sidecar, &error);
        if (!doc)
        {
            SetStatus("Could not open the model's setup: " + error, true);
            return;
        }
    }
    else
    {
        doc = edit::MapDocument::FromText("{\n  \"format\": 1\n}\n", &error);
        doc->SetPath(sidecar);
    }
    if (InModel() && !ConfirmDiscard())
    {
        return;
    }

    ModelView view;
    view.file = glb;
    view.model = std::move(*drawn);
    view.info = std::move(*info);
    // Its name as maps give it, when it is in the models folder.
    std::filesystem::path relative = std::filesystem::relative(glb, m_modelDir, ec);
    view.name = !ec && !relative.empty() && relative.native()[0] != '.' ? relative.replace_extension().generic_string()
                                                                        : glb.filename().string();
    // Which chassis use it (their turret pivot and muzzle come from its points).
    if (const auto chassis = LoadJsonFile(m_dataDir / "defs" / "chassis.json", nullptr);
        chassis && chassis->contains("chassis"))
    {
        for (const auto& [id, c] : chassis->at("chassis").items())
        {
            if (c.contains("model") && std::filesystem::equivalent(m_dataDir / c["model"].get<std::string>(), glb, ec))
            {
                view.chassis.push_back(id);
            }
        }
    }

    m_handleDrag.reset();
    m_placing.reset();
    if (!InModel())
    {
        m_parked.push_back({std::move(m_doc), m_selection, m_camera, m_editingPrefab});
    }
    m_doc = std::move(*doc);
    m_modelView = std::move(view);
    m_selection.clear();
    m_modelHover.reset();
    m_sceneRevision = ~0ull;
    m_checkedRevision = ~0ull;
    RebuildScene();
    FrameModel();
    TG_INFO("inspecting model {}", glb.string());
    SetStatus("Inspecting model " + m_modelView->name + ": its setup is saved to " + sidecar.filename().string());
}

void Editor::RefreshModelSetup()
{
    std::string error;
    const Json plain = Json::parse(m_doc.GetJson().dump());
    auto setup = sim::ParseModelSetup(plain, &error);
    if (setup)
    {
        m_modelView->setup = std::move(setup);
        m_sceneError.clear();
    }
    else
    {
        m_sceneError = error; // the last setup that loaded stays on show
    }
    m_checkedRevision = ~0ull;
}

void Editor::CheckModel()
{
    std::vector<edit::Problem> problems;
    const ModelView& v = *m_modelView;
    if (!m_sceneError.empty())
    {
        problems.push_back({true, "the setup does not load: " + m_sceneError, std::nullopt});
    }
    if (!SidecarHasColliders() && !v.info.nodeColliderError.empty())
    {
        problems.push_back({true, "the model's collider nodes: " + v.info.nodeColliderError, std::nullopt});
    }
    if (v.setup)
    {
        const bool turret = v.setup->FindPoint("turret") != nullptr;
        const bool muzzle = v.setup->FindPoint("muzzle") != nullptr;
        if (muzzle && !turret)
        {
            problems.push_back(
                {true, "a \"muzzle\" point needs a \"turret\" point (the muzzle length runs from it)", std::nullopt});
        }
        if (turret && muzzle)
        {
            const float length =
                glm::length(v.setup->FindPoint("muzzle")->position - v.setup->FindPoint("turret")->position);
            if (length <= 0.0f || length > 20.0f)
            {
                problems.push_back({true, "the muzzle must be 0-20 m from the turret point", std::nullopt});
            }
        }
        if (!v.chassis.empty() && turret != muzzle)
        {
            problems.push_back({false,
                                "a chassis uses this model: with only one of \"turret\" and \"muzzle\", the "
                                "muzzle length still comes from chassis.json",
                                std::nullopt});
        }
        for (std::size_t i = 0; v.setup->colliders && i < v.setup->colliders->size(); ++i)
        {
            const auto& c = (*v.setup->colliders)[i];
            if (v.info.hasBounds)
            {
                const auto b = edit::ShapeBounds(CollisionOf(c));
                const glm::vec3 margin(1.0f);
                if (glm::any(glm::lessThan(b.max, v.info.boundsMin - margin)) ||
                    glm::any(glm::greaterThan(b.min, v.info.boundsMax + margin)))
                {
                    problems.push_back({false, std::format("collider #{} is away from the model", i + 1), i});
                }
            }
        }
    }
    if (ShownColliders().empty() && v.chassis.empty()) // a tank collides by its chassis's hitbox
    {
        problems.push_back({false, "no colliders: tanks and shots pass through it", std::nullopt});
    }
    m_problems = std::move(problems);
}

const std::vector<sim::PlacedShape>& Editor::ShownColliders() const
{
    if (SidecarHasColliders())
    {
        return *m_modelView->setup->colliders;
    }
    return m_modelView->info.nodeColliders;
}

bool Editor::SidecarHasColliders() const
{
    return m_modelView && m_modelView->setup && m_modelView->setup->colliders.has_value();
}

std::vector<edit::DocEdit> Editor::AdoptNodeColliders() const
{
    if (m_doc.GetJson().contains("colliders"))
    {
        return {};
    }
    edit::DocJson list = edit::DocJson::array();
    for (const sim::PlacedShape& c : m_modelView->info.nodeColliders)
    {
        list.push_back(ColliderJson(c));
    }
    return {edit::DocEdit::Set(edit::DocPointer("/colliders"), list)};
}

std::optional<std::string> Editor::PrimaryModelItem() const
{
    if (m_selection.empty() || !m_modelView || !m_modelView->setup)
    {
        return std::nullopt;
    }
    const std::string& key = m_selection.back();
    if (const auto c = ColliderOf(key); c && SidecarHasColliders() && *c < m_modelView->setup->colliders->size())
    {
        return key;
    }
    if (const auto p = PointOf(key); p && m_modelView->setup->FindPoint(*p))
    {
        return key;
    }
    return std::nullopt;
}

void Editor::SelectAllModel()
{
    m_selection.clear();
    if (!m_modelView || !m_modelView->setup)
    {
        return;
    }
    if (SidecarHasColliders())
    {
        for (std::size_t i = 0; i < m_modelView->setup->colliders->size(); ++i)
        {
            m_selection.push_back(ColliderKey(i));
        }
    }
    for (const auto& p : m_modelView->setup->points)
    {
        m_selection.push_back(PointKey(p.name));
    }
}

void Editor::FrameModel()
{
    const edit::ModelInfo& info = m_modelView->info;
    glm::vec3 lo = info.hasBounds ? info.boundsMin : glm::vec3(-2.0f, 0.0f, -2.0f);
    glm::vec3 hi = info.hasBounds ? info.boundsMax : glm::vec3(2.0f, 2.0f, 2.0f);
    for (const sim::PlacedShape& c : ShownColliders())
    {
        const auto b = edit::ShapeBounds(CollisionOf(c));
        lo = glm::min(lo, b.min);
        hi = glm::max(hi, b.max);
    }
    m_camera.yaw = 0.7f;
    m_camera.pitch = 0.45f;
    m_camera.Frame(lo, hi);
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

void Editor::PlaceInModel(const Placeable& what, const glm::vec3& position)
{
    std::vector<edit::DocEdit> edits;
    std::string key;
    if (what.kind == "collider")
    {
        edits = AdoptNodeColliders(); // a first collider of its own keeps the .glb's alongside
        sim::PlacedShape c;
        c.shape.type = what.name == "ramp"       ? sim::ShapeType::RAMP
                       : what.name == "cylinder" ? sim::ShapeType::CYLINDER
                                                 : sim::ShapeType::BOX;
        c.shape.size = glm::vec3(1.0f);
        c.transform.position = position;
        edits.push_back(edit::DocEdit::Insert(edit::DocPointer("/colliders/-"), ColliderJson(c)));
        const std::size_t count = m_doc.GetJson().contains("colliders") ? m_doc.GetJson()["colliders"].size()
                                                                        : m_modelView->info.nodeColliders.size();
        key = ColliderKey(count);
    }
    else if (what.kind == "point")
    {
        std::string name = what.name;
        const edit::DocJson& points =
            m_doc.GetJson().contains("points") ? m_doc.GetJson()["points"] : edit::DocJson::object();
        for (int n = 2; points.contains(name); ++n)
        {
            name = std::format("{}_{}", what.name, n);
        }
        if (!m_doc.GetJson().contains("points"))
        {
            edits.push_back(edit::DocEdit::Set(edit::DocPointer("/points"), edit::DocJson::object()));
        }
        edits.push_back(edit::DocEdit::Set(edit::DocPointer("/points/" + name), Vec(position)));
        key = PointKey(name);
    }
    else
    {
        return;
    }
    if (m_doc.Apply("add " + (what.kind == "point" ? "point " + what.name : what.name + " collider"), edits))
    {
        m_selection = {key};
        SetStatus("Added " +
                  (what.kind == "point" ? "point " + key.substr(std::strlen(POINT_PREFIX)) : what.name + " collider"));
    }
}

void Editor::DeleteModelSelection()
{
    // Colliders from the highest index down, so the others keep theirs.
    std::vector<std::size_t> colliders;
    std::vector<std::string> points;
    for (const std::string& key : m_selection)
    {
        if (const auto c = ColliderOf(key); c && SidecarHasColliders() && *c < m_modelView->setup->colliders->size())
        {
            colliders.push_back(*c);
        }
        else if (const auto p = PointOf(key); p && m_modelView->setup && m_modelView->setup->FindPoint(*p))
        {
            points.push_back(*p);
        }
    }
    if (colliders.empty() && points.empty())
    {
        return;
    }
    std::sort(colliders.rbegin(), colliders.rend());
    std::vector<edit::DocEdit> edits;
    for (const std::size_t c : colliders)
    {
        edits.push_back(edit::DocEdit::Remove(edit::DocPointer("/colliders/" + std::to_string(c))));
    }
    for (const std::string& p : points)
    {
        edits.push_back(edit::DocEdit::Remove(edit::DocPointer("/points/" + p)));
    }
    const std::size_t n = colliders.size() + points.size();
    if (m_doc.Apply(n == 1 ? "delete" : std::format("delete {} items", n), edits))
    {
        m_selection.clear();
        SetStatus(n == 1 ? "Deleted" : std::format("Deleted {} items", n));
    }
}

void Editor::DuplicateModelSelection()
{
    if (!SidecarHasColliders())
    {
        return;
    }
    std::vector<edit::DocEdit> edits;
    std::vector<std::string> keys;
    std::size_t next = m_modelView->setup->colliders->size();
    const float step = std::max(std::min(m_grid, 1.0f), 0.25f);
    for (const std::string& key : m_selection)
    {
        const auto c = ColliderOf(key);
        if (!c || *c >= m_modelView->setup->colliders->size())
        {
            continue;
        }
        sim::PlacedShape copy = (*m_modelView->setup->colliders)[*c];
        copy.transform.position.x += step;
        edits.push_back(edit::DocEdit::Insert(edit::DocPointer("/colliders/-"), ColliderJson(copy)));
        keys.push_back(ColliderKey(next++));
    }
    if (!edits.empty() && m_doc.Apply(edits.size() == 1 ? "duplicate a collider" : "duplicate colliders", edits))
    {
        m_selection = keys;
        SetStatus("Duplicated");
    }
}

void Editor::ModelClickSelect(const std::optional<std::string>& item, bool ctrl, bool shift)
{
    if (!item)
    {
        if (!ctrl && !shift)
        {
            m_selection.clear();
        }
        return;
    }
    if (ctrl || shift)
    {
        const auto it = std::find(m_selection.begin(), m_selection.end(), *item);
        if (it != m_selection.end())
        {
            m_selection.erase(it);
        }
        else
        {
            m_selection.push_back(*item);
        }
        return;
    }
    m_selection = {*item};
}

// ---------------------------------------------------------------------------
// The viewport
// ---------------------------------------------------------------------------

std::optional<std::string> Editor::PickModelAt(glm::vec2 mouse) const
{
    const glm::vec2 size = glm::max(m_viewMax - m_viewMin, glm::vec2(1.0f));
    // Points first: a small target, picked on screen.
    if (m_modelView->setup)
    {
        const glm::mat4 vp = ViewProjection();
        std::optional<std::string> best;
        float bestDistance = 12.0f;
        for (const sim::ModelPoint& p : m_modelView->setup->points)
        {
            const glm::vec4 clip = vp * glm::vec4(p.position, 1.0f);
            if (clip.w <= 0.0f)
            {
                continue;
            }
            const glm::vec2 ndc = glm::vec2(clip) / clip.w;
            const glm::vec2 at = m_viewMin + glm::vec2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f) * size;
            const float d = glm::length(at - mouse);
            if (d < bestDistance)
            {
                bestDistance = d;
                best = PointKey(p.name);
            }
        }
        if (best)
        {
            return best;
        }
    }
    if (!SidecarHasColliders())
    {
        return std::nullopt; // the .glb's own colliders are shown, not edited
    }
    const edit::Ray ray = m_camera.GetRay(mouse - m_viewMin, size);
    const float far = 1000.0f;
    std::optional<std::string> best;
    float bestT = 2.0f;
    const auto& colliders = *m_modelView->setup->colliders;
    for (std::size_t i = 0; i < colliders.size(); ++i)
    {
        const auto hit = sim::SweepSphereShape(ray.origin, ray.origin + glm::normalize(ray.dir) * far, 0.0f,
                                               CollisionOf(colliders[i]));
        if (hit && hit->t > 0.0f && hit->t < bestT)
        {
            bestT = hit->t;
            best = ColliderKey(i);
        }
    }
    return best;
}

std::optional<glm::vec3> Editor::ModelGroundPoint(glm::vec2 mouse) const
{
    const glm::vec2 size = glm::max(m_viewMax - m_viewMin, glm::vec2(1.0f));
    const edit::Ray ray = m_camera.GetRay(mouse - m_viewMin, size);
    const float far = 1000.0f;
    std::optional<glm::vec3> at;
    float bestT = 2.0f;
    std::vector<sim::CollisionShape> solids;
    if (m_modelView->info.hasBounds)
    { // what is drawn, as its box
        const glm::vec3 lo = m_modelView->info.boundsMin, hi = m_modelView->info.boundsMax;
        solids.push_back(sim::CollisionShape::Make(sim::ShapeKind::BOX,
                                                   {(lo.x + hi.x) * 0.5f, lo.y, (lo.z + hi.z) * 0.5f},
                                                   glm::max(hi - lo, glm::vec3(0.01f)), 0.0f));
    }
    for (const sim::PlacedShape& c : ShownColliders())
    {
        solids.push_back(CollisionOf(c));
    }
    for (const sim::CollisionShape& c : solids)
    {
        const auto hit = sim::SweepSphereShape(ray.origin, ray.origin + glm::normalize(ray.dir) * far, 0.0f, c);
        if (hit && hit->t > 0.0f && hit->t < bestT)
        {
            bestT = hit->t;
            at = ray.origin + glm::normalize(ray.dir) * (hit->t * far);
        }
    }
    if (!at && std::abs(ray.dir.y) > 1e-5f)
    {
        const float t = -ray.origin.y / ray.dir.y;
        if (t > 0.0f)
        {
            at = ray.origin + ray.dir * t;
        }
    }
    if (!at)
    {
        at = m_camera.target;
    }
    if (Snapping())
    {
        const float step = std::min(m_grid, 0.25f); // models are small: a fine grid
        *at = {SnapTo(at->x, step), SnapTo(at->y, step), SnapTo(at->z, step)};
    }
    return at;
}

std::optional<glm::mat4> Editor::ModelHandleMatrix() const
{
    const auto key = PrimaryModelItem();
    if (!key)
    {
        return std::nullopt;
    }
    if (const auto c = ColliderOf(*key))
    {
        const sim::PlacedShape& s = (*m_modelView->setup->colliders)[*c];
        return glm::rotate(glm::translate(glm::mat4(1.0f), s.transform.position), glm::radians(s.transform.yawDegrees),
                           glm::vec3(0, 1, 0));
    }
    return glm::translate(glm::mat4(1.0f), m_modelView->setup->FindPoint(*PointOf(*key))->position);
}

bool Editor::ModelItemResizable() const
{
    return PrimaryModelCollider().has_value();
}

std::optional<std::size_t> Editor::PrimaryModelCollider() const
{
    const auto key = PrimaryModelItem();
    return key ? ColliderOf(*key) : std::nullopt;
}

void Editor::StartModelDrag(HandleDrag& drag)
{
    const auto key = PrimaryModelItem();
    if (!key)
    {
        return;
    }
    drag.modelItem = *key;
    if (const auto c = ColliderOf(*key))
    {
        const sim::PlacedShape& s = (*m_modelView->setup->colliders)[*c];
        drag.startPosition = s.transform.position;
        drag.startYaw = s.transform.yawDegrees;
        drag.cylinder = s.shape.type == sim::ShapeType::CYLINDER;
        drag.startSize = s.shape.size;
    }
    else
    {
        drag.startPosition = m_modelView->setup->FindPoint(*PointOf(*key))->position;
    }
}

void Editor::ApplyModelDrag(const glm::mat4& matrix)
{
    HandleDrag& d = *m_handleDrag;
    if (d.modelItem.empty())
    {
        return;
    }
    const bool snap = Snapping();
    const float step = std::min(m_grid, 0.25f);
    std::vector<edit::DocEdit> edits;
    std::string label;
    const auto c = ColliderOf(d.modelItem);
    const std::string base = c ? "/colliders/" + std::to_string(*c) : "/points/" + *PointOf(d.modelItem);

    if (m_tool == Tool::MOVE || !c)
    {
        glm::vec3 p = d.startPosition + (glm::vec3(matrix[3]) - glm::vec3(d.start[3]));
        if (snap)
        {
            for (int a = 0; a < 3; ++a)
            {
                if (std::abs(p[a] - d.startPosition[a]) > 1e-6f)
                {
                    p[a] = SnapTo(p[a], step);
                }
            }
        }
        edits.push_back(edit::DocEdit::Set(edit::DocPointer(c ? base + "/position" : base), Vec(p)));
        label = "move";
    }
    else if (m_tool == Tool::TURN)
    {
        float yaw = d.startYaw + TurnBetween(glm::degrees(std::atan2(d.start[2][0], d.start[2][2])),
                                             glm::degrees(std::atan2(matrix[2][0], matrix[2][2])));
        if (snap && m_angleSnap)
        {
            yaw = SnapTo(yaw, m_angleStep);
        }
        yaw = std::fmod(yaw, 360.0f);
        edits.push_back(edit::DocEdit::Set(edit::DocPointer(base + "/yaw"), Num(yaw)));
        label = "turn";
    }
    else
    {
        const glm::vec3 scale{glm::length(glm::vec3(matrix[0])), glm::length(glm::vec3(matrix[1])),
                              glm::length(glm::vec3(matrix[2]))};
        // Only the sides being dragged snap; the others keep their sizes.
        const auto size = [&](int axis)
        {
            const float v = d.startSize[axis] * scale[axis];
            if (std::abs(scale[axis] - 1.0f) < 1e-4f)
            {
                return d.startSize[axis];
            }
            return std::max(0.05f, snap ? SnapTo(v, step) : v);
        };
        if (d.cylinder)
        {
            edits.push_back(edit::DocEdit::Set(edit::DocPointer(base + "/radius"), Num(size(0) * 0.5f)));
            edits.push_back(edit::DocEdit::Set(edit::DocPointer(base + "/height"), Num(size(1))));
        }
        else
        {
            edits.push_back(edit::DocEdit::Set(edit::DocPointer(base + "/size"), Vec({size(0), size(1), size(2)})));
        }
        label = "resize";
    }
    m_doc.Apply(label, edits, d.token);
}

void Editor::DrawModelScene()
{
    const ModelView& v = *m_modelView;
    // A small grid under the model, and the model as the game draws it.
    const glm::vec3 extent = v.info.hasBounds ? v.info.boundsMax - v.info.boundsMin : glm::vec3(4.0f);
    const float floor = std::max({extent.x, extent.z, 4.0f}) * 3.0f;
    m_renderer.DrawMesh(m_ground, glm::scale(glm::translate(glm::mat4(1.0f), {0, -0.01f, 0}), {floor, 1, floor}),
                        {0.40f, 0.43f, 0.38f, 1.0f}, render::Material::GRID, 1.0f);
    render::DrawModel(m_renderer, v.model, glm::mat4(1.0f), {}, glm::vec4(1.0f, 1.0f, 1.0f, m_modelXray ? 0.4f : 1.0f));

    // Colliders: the sidecar's (orange, editable) or the .glb's nodes' (blue, shown only).
    const bool own = SidecarHasColliders();
    const auto& colliders = ShownColliders();
    for (std::size_t i = 0; i < colliders.size(); ++i)
    {
        const std::string key = ColliderKey(i);
        const bool selected = own && std::find(m_selection.begin(), m_selection.end(), key) != m_selection.end();
        const bool hovered = own && m_modelHover == key;
        glm::vec4 color = own ? glm::vec4(1.0f, 0.55f, 0.15f, 0.28f) : glm::vec4(0.45f, 0.65f, 1.0f, 0.24f);
        if (selected)
        {
            color = glm::vec4(1.0f, 0.78f, 0.25f, 0.5f);
        }
        else if (hovered)
        {
            color.a += 0.14f;
        }
        render::DrawShape(m_renderer, m_shapes, CollisionOf(colliders[i]), color);
    }
    // Points: small cubes (labelled over the view).
    if (v.setup)
    {
        for (const sim::ModelPoint& p : v.setup->points)
        {
            const std::string key = PointKey(p.name);
            const bool selected = std::find(m_selection.begin(), m_selection.end(), key) != m_selection.end();
            const float s = selected || m_modelHover == key ? 0.16f : 0.11f;
            m_renderer.DrawMesh(
                m_shapes.cube,
                glm::scale(glm::translate(glm::mat4(1.0f), p.position - glm::vec3(0, s * 0.5f, 0)), glm::vec3(s)),
                selected ? glm::vec4(1.0f, 0.85f, 0.3f, 1.0f) : glm::vec4(0.35f, 0.95f, 0.55f, 1.0f),
                render::Material::UNLIT);
        }
    }
    // What is about to be placed.
    const std::optional<Placeable> ghost = m_dragging ? m_dragging : m_placing;
    if (ghost && m_ghostAt)
    {
        if (ghost->kind == "collider")
        {
            sim::PlacedShape c;
            c.shape.type = ghost->name == "ramp"       ? sim::ShapeType::RAMP
                           : ghost->name == "cylinder" ? sim::ShapeType::CYLINDER
                                                       : sim::ShapeType::BOX;
            c.transform.position = *m_ghostAt;
            render::DrawShape(m_renderer, m_shapes, CollisionOf(c), {1.0f, 0.6f, 0.2f, 0.35f});
        }
        else
        {
            m_renderer.DrawMesh(m_shapes.cube,
                                glm::scale(glm::translate(glm::mat4(1.0f), *m_ghostAt), glm::vec3(0.14f)),
                                {0.35f, 0.95f, 0.55f, 0.6f}, render::Material::UNLIT);
        }
    }
}

void Editor::DrawModelLabels(ImDrawList* draw)
{
    if (!m_modelView->setup)
    {
        return;
    }
    const glm::vec2 size = glm::max(m_viewMax - m_viewMin, glm::vec2(1.0f));
    const glm::mat4 vp = ViewProjection();
    for (const sim::ModelPoint& p : m_modelView->setup->points)
    {
        const glm::vec4 clip = vp * glm::vec4(p.position, 1.0f);
        if (clip.w <= 0.0f)
        {
            continue;
        }
        const glm::vec2 ndc = glm::vec2(clip) / clip.w;
        const glm::vec2 at = m_viewMin + glm::vec2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f) * size;
        draw->AddText(ImVec2(at.x + 8.0f, at.y - 8.0f), IM_COL32(120, 255, 160, 230), p.name.c_str());
    }
}

// ---------------------------------------------------------------------------
// The panels
// ---------------------------------------------------------------------------

void Editor::DrawModelOutliner()
{
    const ModelView& v = *m_modelView;
    ImGui::TextColored(NODE_COLOR, "%s", v.name.c_str());
    ImGui::TextDisabled("%s", v.file.filename().string().c_str());
    ImGui::BeginChild("##modeltree");
    if (ImGui::CollapsingHeader("Colliders", ImGuiTreeNodeFlags_DefaultOpen))
    {
        if (SidecarHasColliders())
        {
            const auto& colliders = *v.setup->colliders;
            for (std::size_t i = 0; i < colliders.size(); ++i)
            {
                const std::string key = ColliderKey(i);
                const sim::ShapeType t = colliders[i].shape.type;
                const std::string label = std::format("{} {}##{}",
                                                      t == sim::ShapeType::BOX    ? "box"
                                                      : t == sim::ShapeType::RAMP ? "ramp"
                                                                                  : "cylinder",
                                                      i + 1, key);
                const bool selected = std::find(m_selection.begin(), m_selection.end(), key) != m_selection.end();
                ImGui::PushStyleColor(ImGuiCol_Text, SIDECAR_COLOR);
                if (ImGui::Selectable(label.c_str(), selected))
                {
                    ModelClickSelect(key, ImGui::GetIO().KeyCtrl, ImGui::GetIO().KeyShift);
                }
                ImGui::PopStyleColor();
            }
            if (colliders.empty())
            {
                ImGui::TextDisabled("None (the setup lists none)");
            }
        }
        else
        {
            ImGui::TextDisabled("%zu from the .glb's col_ nodes", v.info.nodeColliders.size());
            ImGui::TextDisabled("Add one to give the setup its own.");
        }
    }
    if (ImGui::CollapsingHeader("Points", ImGuiTreeNodeFlags_DefaultOpen))
    {
        if (v.setup)
        {
            for (const sim::ModelPoint& p : v.setup->points)
            {
                const std::string key = PointKey(p.name);
                const bool selected = std::find(m_selection.begin(), m_selection.end(), key) != m_selection.end();
                ImGui::PushStyleColor(ImGuiCol_Text, POINT_COLOR);
                if (ImGui::Selectable((p.name + "##" + key).c_str(), selected))
                {
                    ModelClickSelect(key, ImGui::GetIO().KeyCtrl, ImGui::GetIO().KeyShift);
                }
                ImGui::PopStyleColor();
            }
        }
        if (!v.setup || v.setup->points.empty())
        {
            ImGui::TextDisabled("None");
        }
    }
    if (ImGui::CollapsingHeader("Nodes"))
    {
        const std::function<void(int)> node = [&](int index)
        {
            const edit::ModelNodeInfo& n = v.info.nodes[static_cast<std::size_t>(index)];
            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
            if (n.children.empty())
            {
                flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
            }
            if (n.collider)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
            }
            const bool open = ImGui::TreeNodeEx(reinterpret_cast<void*>(static_cast<std::intptr_t>(index)), flags,
                                                "%s%s", n.name.c_str(), n.collider ? "  (collider)" : "");
            if (n.collider)
            {
                ImGui::PopStyleColor();
            }
            if (ImGui::IsItemHovered() && (!n.mesh.empty() || n.primitives > 0))
            {
                ImGui::SetTooltip("mesh %s, %d part%s", n.mesh.empty() ? "(unnamed)" : n.mesh.c_str(), n.primitives,
                                  n.primitives == 1 ? "" : "s");
            }
            if (open && !n.children.empty())
            {
                for (const int child : n.children)
                {
                    node(child);
                }
                ImGui::TreePop();
            }
        };
        for (const int root : v.info.roots)
        {
            node(root);
        }
    }
    ImGui::EndChild();
}

void Editor::DrawModelAddPanel()
{
    ImGui::TextDisabled("Drag into the viewport, or click then click there.");
    const auto item = [&](const char* kind, const char* name, const char* shown, const char* tip)
    {
        const Placeable what{kind, name};
        const bool on = m_placing && *m_placing == what;
        ImGui::PushID(kind);
        ImGui::PushID(name);
        if (ImGui::Selectable(shown, on))
        {
            if (on)
            {
                m_placing.reset();
            }
            else
            {
                m_placing = what;
            }
        }
        if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("%s", tip);
        }
        if (ImGui::BeginDragDropSource())
        {
            PlaceablePayload payload;
            std::snprintf(payload.kind, sizeof(payload.kind), "%s", kind);
            std::snprintf(payload.name, sizeof(payload.name), "%s", name);
            ImGui::SetDragDropPayload(PLACEABLE_PAYLOAD, &payload, sizeof(payload));
            ImGui::Text("Add %s", shown);
            ImGui::EndDragDropSource();
        }
        ImGui::PopID();
        ImGui::PopID();
    };
    if (ImGui::CollapsingHeader("Colliders", ImGuiTreeNodeFlags_DefaultOpen))
    {
        item("collider", "box", "box", nullptr);
        item("collider", "ramp", "ramp", "Rises from -z to +z, as map ramps do");
        item("collider", "cylinder", "cylinder", nullptr);
    }
    if (ImGui::CollapsingHeader("Points", ImGuiTreeNodeFlags_DefaultOpen))
    {
        item("point", "turret", "turret", "A chassis's turret pivot");
        item("point", "muzzle", "muzzle",
             "A chassis's barrel tip at rest (the muzzle length runs from the turret point)");
        item("point", "point", "point (any name)", "An attachment point; rename it in the inspector");
    }
}

void Editor::InspectModel()
{
    const ModelView& v = *m_modelView;
    if (const auto key = PrimaryModelItem())
    {
        if (const auto c = ColliderOf(*key))
        {
            InspectCollider(*c);
        }
        else
        {
            InspectPoint(*PointOf(*key));
        }
        return;
    }
    ImGui::SeparatorText("Model");
    if (BeginGrid("##model"))
    {
        Row("File");
        ImGui::TextUnformatted(v.file.filename().string().c_str());
        Row("Setup", "Colliders and points are kept here, beside the .glb (which is never rewritten).");
        std::error_code ec;
        ImGui::TextUnformatted(m_doc.Path().filename().string().c_str());
        if (!std::filesystem::exists(m_doc.Path(), ec))
        {
            ImGui::SameLine();
            ImGui::TextDisabled("(not saved yet)");
        }
        if (v.info.hasBounds)
        {
            const glm::vec3 size = v.info.boundsMax - v.info.boundsMin;
            Row("Size", "What is drawn: width (x), height (y), length (z)");
            ImGui::Text("%.2f x %.2f x %.2f m", size.x, size.y, size.z);
            Row("Bounds");
            ImGui::Text("(%.2f, %.2f, %.2f) to (%.2f, %.2f, %.2f)", v.info.boundsMin.x, v.info.boundsMin.y,
                        v.info.boundsMin.z, v.info.boundsMax.x, v.info.boundsMax.y, v.info.boundsMax.z);
        }
        Row("Triangles");
        ImGui::Text("%zu", v.info.triangles);
        Row("Nodes");
        ImGui::Text("%zu", v.info.nodes.size());
        if (!v.chassis.empty())
        {
            Row("Chassis", POINT_HELP);
            std::string list;
            for (const std::string& c : v.chassis)
            {
                list += (list.empty() ? "" : ", ") + c;
            }
            ImGui::TextUnformatted(list.c_str());
        }
        ImGui::EndTable();
    }

    ImGui::SeparatorText("Collision");
    if (SidecarHasColliders())
    {
        ImGui::TextColored(SIDECAR_COLOR, "%zu collider%s from the setup", v.setup->colliders->size(),
                           v.setup->colliders->size() == 1 ? "" : "s");
        ImGui::TextDisabled("They replace the .glb's collider nodes (%zu).", v.info.nodeColliders.size());
        if (ImGui::Button("Use the .glb's colliders again"))
        {
            if (m_doc.Apply("use the .glb's colliders", {edit::DocEdit::Remove(edit::DocPointer("/colliders"))}))
            {
                m_selection.clear();
            }
        }
    }
    else
    {
        ImGui::TextColored(NODE_COLOR, "%zu collider%s from the .glb's col_ nodes", v.info.nodeColliders.size(),
                           v.info.nodeColliders.size() == 1 ? "" : "s");
        if (!v.info.nodeColliderError.empty())
        {
            ImGui::TextColored(ImVec4(1.0f, 0.48f, 0.42f, 1.0f), "%s", v.info.nodeColliderError.c_str());
        }
        if (ImGui::Button("Edit them in the setup"))
        {
            m_doc.Apply("copy the .glb's colliders into the setup", AdoptNodeColliders());
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Copies them into the sidecar, where they can be moved, resized and added to");
        }
    }

    ImGui::SeparatorText("Points");
    ImGui::TextWrapped("%s", POINT_HELP);
    if (v.setup && !v.setup->points.empty() && ImGui::BeginTable("##points", 2, ImGuiTableFlags_RowBg))
    {
        for (const sim::ModelPoint& p : v.setup->points)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(POINT_COLOR, "%s", p.name.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%.3f, %.3f, %.3f", p.position.x, p.position.y, p.position.z);
        }
        ImGui::EndTable();
    }
    if (v.setup)
    {
        const auto* turret = v.setup->FindPoint("turret");
        const auto* muzzle = v.setup->FindPoint("muzzle");
        if (turret && muzzle)
        {
            ImGui::Text("Muzzle length: %.3f m", glm::length(muzzle->position - turret->position));
        }
    }

    if (!v.info.materials.empty())
    {
        ImGui::SeparatorText("Materials");
        for (const edit::ModelMaterialInfo& m : v.info.materials)
        {
            ImGui::ColorButton(("##" + m.name).c_str(), ImVec4(m.color.r, m.color.g, m.color.b, m.color.a),
                               ImGuiColorEditFlags_NoTooltip, ImVec2(14, 14));
            ImGui::SameLine();
            ImGui::TextUnformatted(m.name.c_str());
        }
    }
}

void Editor::InspectCollider(std::size_t index)
{
    const std::string base = "/colliders/" + std::to_string(index);
    const edit::DocJson c = m_doc.GetJson()["colliders"][index];
    const std::string type = c.value("type", "box");
    ImGui::TextColored(SIDECAR_COLOR, "Collider %zu", index + 1);
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete"))
    {
        DeleteModelSelection();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Duplicate"))
    {
        DuplicateModelSelection();
    }
    if (!BeginGrid("##collider"))
    {
        return;
    }
    Row("Type");
    static const char* const TYPES[] = {"box", "ramp", "cylinder"};
    int t = type == "ramp" ? 1 : type == "cylinder" ? 2 : 0;
    if (ImGui::Combo("##type", &t, TYPES, 3) && TYPES[t] != type)
    {
        // Kept the same size across: a cylinder's diameter is the box's wider side.
        sim::PlacedShape s = (*m_modelView->setup->colliders)[index];
        s.shape.type = t == 1 ? sim::ShapeType::RAMP : t == 2 ? sim::ShapeType::CYLINDER : sim::ShapeType::BOX;
        if (t == 2)
        {
            s.shape.size.x = s.shape.size.z = std::max(s.shape.size.x, s.shape.size.z);
        }
        m_doc.Apply("change a collider's type", {edit::DocEdit::Set(edit::DocPointer(base), ColliderJson(s))});
    }
    Row("Position", "The bottom centre, in the model's space (metres)");
    glm::vec3 p = VecOf(c.value("position", edit::DocJson()));
    if (ImGui::DragFloat3("##position", &p.x, 0.01f, -10000.0f, 10000.0f, "%.3f"))
    {
        m_doc.Apply("move", {edit::DocEdit::Set(edit::DocPointer(base + "/position"), Vec(p))}, ItemToken());
    }
    Row("Yaw", "Degrees about the vertical");
    float yaw = FloatOf(c, "yaw", 0.0f);
    if (ImGui::DragFloat("##yaw", &yaw, 0.5f, -3600.0f, 3600.0f, "%.1f°"))
    {
        m_doc.Apply("turn", {edit::DocEdit::Set(edit::DocPointer(base + "/yaw"), Num(yaw))}, ItemToken());
    }
    if (type == "cylinder")
    {
        Row("Radius");
        float r = FloatOf(c, "radius", 0.5f);
        if (ImGui::DragFloat("##radius", &r, 0.01f, 0.01f, 5000.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp))
        {
            m_doc.Apply("resize", {edit::DocEdit::Set(edit::DocPointer(base + "/radius"), Num(r))}, ItemToken());
        }
        Row("Height");
        float h = FloatOf(c, "height", 1.0f);
        if (ImGui::DragFloat("##height", &h, 0.01f, 0.01f, 10000.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp))
        {
            m_doc.Apply("resize", {edit::DocEdit::Set(edit::DocPointer(base + "/height"), Num(h))}, ItemToken());
        }
    }
    else
    {
        Row("Size (w, h, d)");
        glm::vec3 s = VecOf(c.value("size", edit::DocJson()), glm::vec3(1.0f));
        if (ImGui::DragFloat3("##size", &s.x, 0.01f, 0.01f, 10000.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp))
        {
            m_doc.Apply("resize", {edit::DocEdit::Set(edit::DocPointer(base + "/size"), Vec(s))}, ItemToken());
        }
    }
    ImGui::EndTable();
}

void Editor::InspectPoint(const std::string& name)
{
    const std::string base = "/points/" + name;
    ImGui::TextColored(POINT_COLOR, "Point %s", name.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete"))
    {
        DeleteModelSelection();
    }
    if (name == "turret")
    {
        ImGui::TextDisabled("A chassis's turret pivot.");
    }
    else if (name == "muzzle")
    {
        ImGui::TextDisabled("A chassis's barrel tip at rest.");
    }
    if (!BeginGrid("##point"))
    {
        return;
    }
    Row("Name", "Letters, digits, _ and -. \"turret\" and \"muzzle\" set a chassis's turret pivot and muzzle.");
    if (const auto renamed = TextField("##name", name, 32))
    {
        if (!sim::IsValidPointName(*renamed))
        {
            SetStatus("A point's name is letters, digits, _ and -, up to 32", true);
        }
        else if (m_doc.GetJson()["points"].contains(*renamed))
        {
            SetStatus("There is already a point called " + *renamed, true);
        }
        else if (m_doc.Apply("rename a point", {edit::DocEdit::Set(edit::DocPointer("/points/" + *renamed),
                                                                   m_doc.GetJson()["points"][name]),
                                                edit::DocEdit::Remove(edit::DocPointer(base))}))
        {
            m_selection = {PointKey(*renamed)};
            ImGui::EndTable();
            return;
        }
    }
    Row("Position", "In the model's space (metres)");
    glm::vec3 p = VecOf(m_doc.GetJson()["points"][name]);
    if (ImGui::DragFloat3("##position", &p.x, 0.01f, -10000.0f, 10000.0f, "%.3f"))
    {
        m_doc.Apply("move", {edit::DocEdit::Set(edit::DocPointer(base), Vec(p))}, ItemToken());
    }
    ImGui::EndTable();
}

} // namespace tg::editor
