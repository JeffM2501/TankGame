// The viewport: the camera, picking, ImGuizmo's handles, placing from the
// Add panel (dragged in, or clicked then placed) and drawing the map.

#include "editor/Editor.h"

#include "core/Log.h"
#include "edit/EntityFields.h"
#include "editor/Placeable.h"
#include "sim/Collision.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <format>

namespace tg::editor
{

namespace
{

constexpr float CLICK_SLOP = 4.0f; // points the mouse may move and still be a click
const float GRID_STEPS[] = {0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f};

// A shape grown a little all round, to draw a highlight over it.
sim::CollisionShape Grown(sim::CollisionShape s, float by)
{
    s.half += glm::vec3(by);
    s.base.y -= by;
    return s;
}

// The sim's yaw in degrees of a matrix (0 faces +Z, 90 faces +X).
float YawOf(const glm::mat4& m)
{
    return glm::degrees(std::atan2(m[2][0], m[2][2]));
}

// The smallest turn from one yaw to another, -180..180 degrees.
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

float SnapTo(float v, float step)
{
    return step > 0.0f ? std::round(v / step) * step : v;
}

bool ToolButton(const char* label, bool on, const char* tip)
{
    if (on)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.55f, 0.15f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.92f, 0.62f, 0.22f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.08f, 0.08f, 1.0f));
    }
    const bool pressed = ImGui::Button(label);
    if (on)
    {
        ImGui::PopStyleColor(3);
    }
    if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("%s", tip);
    }
    return pressed;
}

} // namespace

glm::mat4 Editor::ViewProjection() const
{
    return m_camera.ViewProjection(glm::max(m_viewMax - m_viewMin, glm::vec2(1.0f)));
}

bool Editor::Snapping() const
{
    return m_snap != ImGui::GetIO().KeyCtrl; // Ctrl turns snapping over while held
}

// ---------------------------------------------------------------------------
// The panel
// ---------------------------------------------------------------------------

void Editor::DrawViewport()
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const bool open = ImGui::Begin("Viewport", nullptr,
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                       ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoCollapse);
    ImGui::PopStyleVar();
    if (!open)
    {
        ImGui::End();
        m_viewHovered = false;
        return;
    }
    if (InGraph())
    { // the viewport is the node-graph canvas
        const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
        ImGui::GetWindowDrawList()->AddRectFilled(wp, ImVec2(wp.x + ws.x, wp.y + ws.y),
                                                  ImGui::GetColorU32(ImGuiCol_WindowBg, 1.0f));
        DrawGraphToolbar();
        DrawGraphCanvas();
        ImGui::End();
        return;
    }
    DrawViewportToolbar();

    // The rest of the window is the 3D view, drawn under ImGui into this
    // rectangle. It is not an ImGui item: ImGuizmo will not take a click while
    // any item is hovered, so the view reads the mouse itself.
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 size(std::max(avail.x, 8.0f), std::max(avail.y, 8.0f));
    ImGui::Dummy(size);
    m_viewMin = {pos.x, pos.y};
    m_viewMax = {pos.x + size.x, pos.y + size.y};
    const glm::vec2 mouse{ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y};
    const ImRect rect(pos, ImVec2(pos.x + size.x, pos.y + size.y));
    const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                         rect.Contains(ImGui::GetIO().MousePos) && !ImGui::IsAnyItemHovered();

    // Dragged in from the Add panel: a preview where it would land, placed on release.
    m_dragging.reset();
    if (ImGui::BeginDragDropTargetCustom(rect, ImGui::GetID("##view")))
    {
        if (const ImGuiPayload* payload =
                ImGui::AcceptDragDropPayload(PLACEABLE_PAYLOAD, ImGuiDragDropFlags_AcceptBeforeDelivery |
                                                                    ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
        {
            if (payload->DataSize == sizeof(PlaceablePayload))
            {
                const auto* p = static_cast<const PlaceablePayload*>(payload->Data);
                m_dragging = Placeable{p->kind, p->name};
                m_ghostAt = GroundPoint(mouse);
                if (payload->IsDelivery() && m_ghostAt)
                {
                    Place(*m_dragging, *m_ghostAt);
                }
            }
        }
        ImGui::EndDragDropTarget();
    }

    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImGuizmo::SetDrawlist(draw);
    ImGuizmo::SetRect(pos.x, pos.y, size.x, size.y);
    ImGuizmo::SetGizmoSizeClipSpace(0.16f);
    DrawHandles();
    ViewportInput(mouse, hovered);
    if (InModel())
    {
        DrawModelLabels(draw);
    }

    // What is going on, over the view.
    const float pad = 8.0f;
    std::string hint;
    if (m_placing)
    {
        hint = "Click to place " + m_placing->name + "   Shift+click: place more   Esc: stop";
    }
    else if (m_dragging)
    {
        hint = "Release to place " + m_dragging->name;
    }
    else
    {
        hint = "RMB drag: orbit (+WASD QE fly)   MMB drag: pan   Wheel: zoom   F: frame   Q W E R: tools";
    }
    draw->AddText(ImVec2(pos.x + pad, pos.y + pad), IM_COL32(255, 255, 255, 170), hint.c_str());
    if (!m_sceneError.empty() || !m_status.empty())
    {
        const bool bad = !m_sceneError.empty() || m_statusBad;
        const std::string text =
            !m_sceneError.empty() ? "Not loading (showing the last version that did): " + m_sceneError : m_status;
        const float y = pos.y + size.y - ImGui::GetTextLineHeight() - pad;
        const ImVec2 extent = ImGui::CalcTextSize(text.c_str());
        draw->AddRectFilled(ImVec2(pos.x + pad - 4, y - 2), ImVec2(pos.x + pad + extent.x + 4, y + extent.y + 2),
                            IM_COL32(20, 20, 22, 190), 3.0f);
        draw->AddText(ImVec2(pos.x + pad, y), bad ? IM_COL32(255, 120, 105, 255) : IM_COL32(220, 225, 230, 255),
                      text.c_str());
    }
    ImGui::End();
}

void Editor::DrawViewportToolbar()
{
    ImGui::SetCursorPos(ImVec2(6.0f, ImGui::GetCursorPosY() + 4.0f));
    ImGui::BeginGroup();
    if (!m_parked.empty())
    {
        const std::string back =
            "< Back to " + (m_parked.back().editingPrefab.empty()
                                ? (m_parked.back().doc.Path().empty() ? std::string("the map")
                                                                      : m_parked.back().doc.Path().filename().string())
                                : m_parked.back().editingPrefab);
        if (ImGui::Button(back.c_str()))
        {
            BackToMap();
        }
        ImGui::SameLine();
    }
    if (ToolButton("Select", m_tool == Tool::SELECT, "Select only, no handles (Q)"))
    {
        m_tool = Tool::SELECT;
    }
    ImGui::SameLine();
    if (ToolButton("Move", m_tool == Tool::MOVE, "Move handles (W)"))
    {
        m_tool = Tool::MOVE;
    }
    ImGui::SameLine();
    if (ToolButton("Turn", m_tool == Tool::TURN, "Turn about the vertical (E)"))
    {
        m_tool = Tool::TURN;
    }
    ImGui::SameLine();
    if (ToolButton("Resize", m_tool == Tool::RESIZE, "Resize a shape or trigger (R)"))
    {
        m_tool = Tool::RESIZE;
    }
    ImGui::SameLine(0.0f, 18.0f);
    ImGui::Checkbox("Snap", &m_snap);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("Snap to the grid and to angle steps (G; hold Ctrl to turn it over)");
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70.0f);
    if (ImGui::BeginCombo("##grid", std::format("{} m", edit::FormatNumber(m_grid)).c_str()))
    {
        for (const float step : GRID_STEPS)
        {
            if (ImGui::Selectable(std::format("{} m", edit::FormatNumber(step)).c_str(), step == m_grid))
            {
                m_grid = step;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(60.0f);
    if (ImGui::BeginCombo("##angle", std::format("{}°", edit::FormatNumber(m_angleStep)).c_str()))
    {
        for (const float step : {5.0f, 15.0f, 45.0f, 90.0f})
        {
            if (ImGui::Selectable(std::format("{}°", edit::FormatNumber(step)).c_str(), step == m_angleStep))
            {
                m_angleStep = step;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine(0.0f, 18.0f);
    if (ImGui::Button("Frame"))
    {
        FrameSelection();
    }
    ImGui::SameLine();
    if (ImGui::Button(InModel() ? "Whole model" : "Whole map"))
    {
        FrameMap();
    }
    if (InModel())
    {
        ImGui::SameLine(0.0f, 18.0f);
        ImGui::Checkbox("X-ray", &m_modelXray);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Draw the model see-through, so colliders and points inside it show");
        }
        ImGui::EndGroup();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f);
        return; // a model is not played
    }
    ImGui::SameLine(0.0f, 18.0f);
    ImGui::Checkbox("Fog", &m_fog);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("Show the game's distance fog (off, the whole map stays clear to edit)");
    }
    ImGui::SameLine();
    ImGui::Checkbox("Effects", &m_postEffects);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("Show the game's bloom, ambient occlusion and edge smoothing (off, the map is sharp from afar)");
    }
    ImGui::SameLine(0.0f, 18.0f);
    const bool playing = m_playTest && m_playTest->ServerRunning();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.42f, 0.22f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.55f, 0.29f, 1.0f));
    if (ImGui::Button(playing ? "Reload" : "Play"))
    {
        StartPlayTest();
    }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip(playing ? "Save: the play-test room reloads (F5)" : "Save and play on a local server (F5)");
    }
    if (playing)
    {
        ImGui::SameLine();
        if (ImGui::Button("Stop"))
        {
            StopPlayTest();
        }
    }
    ImGui::EndGroup();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f);
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

std::optional<std::size_t> Editor::PickAt(glm::vec2 mouse) const
{
    if (InModel())
    {
        return std::nullopt; // the model inspector picks with PickModelAt
    }
    const glm::vec2 size = glm::max(m_viewMax - m_viewMin, glm::vec2(1.0f));
    const edit::Ray ray = m_camera.GetRay(mouse - m_viewMin, size);
    if (const auto hit = m_scene.Pick(ray.origin, ray.dir))
    {
        return hit->source;
    }
    return std::nullopt;
}

std::optional<glm::vec3> Editor::GroundPoint(glm::vec2 mouse) const
{
    if (InModel())
    {
        return ModelGroundPoint(mouse);
    }
    const glm::vec2 size = glm::max(m_viewMax - m_viewMin, glm::vec2(1.0f));
    const edit::Ray ray = m_camera.GetRay(mouse - m_viewMin, size);
    std::optional<glm::vec3> at;
    if (const auto hit = m_scene.Pick(ray.origin, ray.dir))
    {
        at = ray.origin + ray.dir * hit->distance; // on top of what is under the mouse
    }
    if ((!at || at->y < 0.0f) && std::abs(ray.dir.y) > 1e-5f)
    {
        const float t = -ray.origin.y / ray.dir.y;
        if (t > 0.0f)
        {
            at = ray.origin + ray.dir * t;
        }
    }
    if (!at) // looking at the sky: in front of the camera
    {
        at = glm::vec3(m_camera.target.x, 0.0f, m_camera.target.z);
    }
    if (Snapping())
    {
        at->x = SnapTo(at->x, m_grid);
        at->z = SnapTo(at->z, m_grid);
    }
    at->y = std::max(0.0f, std::round(at->y * 100.0f) / 100.0f);
    return at;
}

void Editor::ViewportInput(glm::vec2 mouse, bool hovered)
{
    const ImGuiIO& io = ImGui::GetIO();
    m_viewHovered = hovered;
    const glm::vec2 size = glm::max(m_viewMax - m_viewMin, glm::vec2(1.0f));

    // The camera: a drag that starts in the view keeps going wherever the mouse goes.
    if (hovered && m_cameraDrag == CameraDrag::NONE && !m_handleDrag)
    {
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        {
            m_cameraDrag = CameraDrag::FLY; // orbit, and WASD QE fly while it is held
        }
        else if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
        {
            m_cameraDrag = CameraDrag::PAN;
        }
        else if (io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            m_cameraDrag = CameraDrag::ORBIT;
        }
        if (m_cameraDrag != CameraDrag::NONE)
        {
            ImGui::SetWindowFocus(); // keys go to the view (not a text field)
        }
    }
    if (m_cameraDrag != CameraDrag::NONE)
    {
        const glm::vec2 delta{io.MouseDelta.x, io.MouseDelta.y};
        const bool held = m_cameraDrag == CameraDrag::FLY   ? ImGui::IsMouseDown(ImGuiMouseButton_Right)
                          : m_cameraDrag == CameraDrag::PAN ? ImGui::IsMouseDown(ImGuiMouseButton_Middle)
                                                            : ImGui::IsMouseDown(ImGuiMouseButton_Left);
        if (!held)
        {
            m_cameraDrag = CameraDrag::NONE;
        }
        else if (m_cameraDrag == CameraDrag::PAN)
        {
            m_camera.Pan(delta, size.y);
        }
        else
        {
            m_camera.Orbit(delta);
        }
    }
    if (hovered && io.MouseWheel != 0.0f)
    {
        m_camera.Zoom(io.MouseWheel);
    }

    // Left clicks select (or place); a press on a handle belongs to the handle.
    const bool overHandle = m_handlesHot || ImGuizmo::IsOver() || ImGuizmo::IsUsing();
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt && !overHandle)
    {
        m_clickPending = true;
        m_clickStart = mouse;
        ImGui::SetWindowFocus();
    }
    if (m_clickPending && glm::length(mouse - m_clickStart) > CLICK_SLOP)
    {
        m_clickPending = false; // a drag, not a click
    }
    if (m_clickPending && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
    {
        m_clickPending = false;
        if (m_placing)
        {
            if (const auto at = GroundPoint(mouse))
            {
                const Placeable what = *m_placing;
                Place(what, *at);
                if (!io.KeyShift)
                {
                    m_placing.reset();
                }
            }
        }
        else if (InModel())
        {
            ModelClickSelect(PickModelAt(mouse), io.KeyCtrl, io.KeyShift);
        }
        else
        {
            ClickSelect(PickAt(mouse), io.KeyCtrl, io.KeyShift);
        }
    }

    // What is under the mouse.
    m_hover.reset();
    m_modelHover.reset();
    if (!m_placing && hovered && m_cameraDrag == CameraDrag::NONE && !overHandle)
    {
        if (InModel())
        {
            m_modelHover = PickModelAt(mouse);
        }
        else
        {
            m_hover = PickAt(mouse);
        }
    }
    if (m_placing && hovered)
    {
        m_ghostAt = GroundPoint(mouse);
    }
    else if (!m_dragging)
    {
        m_ghostAt.reset();
    }
}

void Editor::FlyCamera(float dt)
{
    if (m_cameraDrag != CameraDrag::FLY || ImGui::GetIO().WantTextInput)
    {
        return;
    }
    glm::vec3 move{0.0f};
    if (ImGui::IsKeyDown(ImGuiKey_W))
    {
        move.z += 1.0f;
    }
    if (ImGui::IsKeyDown(ImGuiKey_S))
    {
        move.z -= 1.0f;
    }
    if (ImGui::IsKeyDown(ImGuiKey_D))
    {
        move.x += 1.0f;
    }
    if (ImGui::IsKeyDown(ImGuiKey_A))
    {
        move.x -= 1.0f;
    }
    if (ImGui::IsKeyDown(ImGuiKey_E))
    {
        move.y += 1.0f;
    }
    if (ImGui::IsKeyDown(ImGuiKey_Q))
    {
        move.y -= 1.0f;
    }
    if (move == glm::vec3(0.0f))
    {
        return;
    }
    float speed = std::max(10.0f, m_camera.distance * 0.8f);
    if (ImGui::GetIO().KeyShift)
    {
        speed *= 3.0f;
    }
    m_camera.Fly(move * speed * dt);
}

// ---------------------------------------------------------------------------
// Handles
// ---------------------------------------------------------------------------

std::optional<glm::mat4> Editor::HandleMatrix() const
{
    if (InGraph())
    {
        return std::nullopt;
    }
    if (InModel())
    {
        return ModelHandleMatrix();
    }
    const auto indices = SelectedIndices();
    const auto primary = PrimaryIndex();
    if (indices.empty() || !primary)
    {
        return std::nullopt;
    }
    if (indices.size() == 1 || m_tool == Tool::RESIZE)
    {
        const edit::Placement p = edit::PlacementOf(m_doc, *primary);
        return glm::rotate(glm::translate(glm::mat4(1.0f), p.position), glm::radians(p.yaw), glm::vec3(0, 1, 0));
    }
    glm::vec3 middle{0.0f};
    for (const std::size_t i : indices)
    {
        middle += edit::PlacementOf(m_doc, i).position;
    }
    return glm::translate(glm::mat4(1.0f), middle / static_cast<float>(indices.size()));
}

void Editor::DrawHandles()
{
    m_handlesHot = false;
    const auto matrix = m_handleDrag ? std::optional<glm::mat4>(m_gizmoMatrix) : HandleMatrix();
    if (m_tool == Tool::SELECT || m_placing || m_dragging || !matrix || m_cameraDrag != CameraDrag::NONE)
    {
        m_handleDrag.reset();
        return;
    }
    ImGuizmo::OPERATION operation = ImGuizmo::TRANSLATE;
    ImGuizmo::MODE mode = ImGuizmo::WORLD;
    const bool point = InModel() && !ModelItemResizable(); // points only move
    if (point)
    {
        // translate, whatever the tool
    }
    else if (m_tool == Tool::TURN)
    {
        operation = ImGuizmo::ROTATE_Y;
    }
    else if (m_tool == Tool::RESIZE && InModel())
    {
        const auto& c = (*m_modelView->setup->colliders)[*PrimaryModelCollider()];
        operation = c.shape.type == sim::ShapeType::CYLINDER
                        ? static_cast<ImGuizmo::OPERATION>(ImGuizmo::SCALE_X | ImGuizmo::SCALE_Y)
                        : ImGuizmo::SCALE;
        mode = ImGuizmo::LOCAL;
    }
    else if (m_tool == Tool::RESIZE)
    {
        const auto primary = PrimaryIndex();
        const edit::DocJson& e = m_doc.Entities()[*primary];
        const bool sized =
            (e.contains("shape") && e["shape"].is_object()) || (e.contains("trigger") && e["trigger"].is_object());
        if (!sized)
        {
            return; // nothing to resize
        }
        const bool cylinder =
            e.contains("shape") && e["shape"].is_object() && e["shape"].value("type", "box") == "cylinder";
        operation =
            cylinder ? static_cast<ImGuizmo::OPERATION>(ImGuizmo::SCALE_X | ImGuizmo::SCALE_Y) : ImGuizmo::SCALE;
        mode = ImGuizmo::LOCAL;
    }
    if (!m_handleDrag)
    {
        m_gizmoMatrix = *matrix;
    }

    // ImGuizmo works in OpenGL's clip space; our renderer's projection is 0..1 deep, which
    // puts things in the same places on screen, but give it the matrix it expects.
    const glm::vec2 size = glm::max(m_viewMax - m_viewMin, glm::vec2(1.0f));
    const glm::mat4 view = m_camera.View();
    const glm::mat4 projection = glm::perspectiveRH_NO(m_camera.fovY, size.x / size.y, edit::OrbitCamera::NEAR_PLANE,
                                                       edit::OrbitCamera::FAR_PLANE);
    const glm::mat4 before = m_gizmoMatrix;
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::Manipulate(glm::value_ptr(view), glm::value_ptr(projection), operation, mode,
                         glm::value_ptr(m_gizmoMatrix));
    m_handlesHot = ImGuizmo::IsOver() || ImGuizmo::IsUsing();

    if (ImGuizmo::IsUsing())
    {
        if (!m_handleDrag)
        {
            StartHandleDrag(before);
        }
        ApplyHandleDrag(m_gizmoMatrix);
    }
    else if (m_handleDrag)
    {
        const std::string label = m_doc.UndoLabel();
        m_handleDrag.reset();
        m_checkedRevision = ~0ull;
        SetStatus(label.empty() ? std::string()
                                : std::string(1, static_cast<char>(std::toupper(label[0]))) + label.substr(1));
    }
}

void Editor::StartHandleDrag(const glm::mat4& matrix)
{
    HandleDrag drag;
    drag.token = m_nextToken++;
    drag.start = matrix;
    if (InModel())
    {
        StartModelDrag(drag);
        m_handleDrag = std::move(drag);
        return;
    }
    for (const std::size_t i : SelectedIndices())
    {
        drag.placements.push_back(edit::PlacementOf(m_doc, i));
    }
    if (m_tool == Tool::RESIZE)
    {
        const edit::DocJson& e = m_doc.Entities()[*PrimaryIndex()];
        drag.component = e.contains("shape") && e["shape"].is_object() ? "shape" : "trigger";
        const Json comp = Json::parse(e[drag.component].dump());
        drag.cylinder = drag.component == "shape" && comp.value("type", "box") == "cylinder";
        drag.startSize = drag.cylinder
                             ? glm::vec3(JsonGetOr(comp, "radius", 2.0f), JsonGetOr(comp, "height", 2.0f), 0.0f)
                             : JsonGetOr(comp, "size", glm::vec3(1.0f));
    }
    m_handleDrag = std::move(drag);
}

void Editor::ApplyHandleDrag(const glm::mat4& matrix)
{
    if (InModel())
    {
        return ApplyModelDrag(matrix);
    }
    HandleDrag& d = *m_handleDrag;
    if (d.placements.empty())
    {
        return;
    }
    const bool snap = Snapping();
    std::string error;

    if (m_tool == Tool::RESIZE)
    {
        const auto primary = PrimaryIndex();
        if (!primary)
        {
            return;
        }
        const glm::vec3 scale{glm::length(glm::vec3(matrix[0])), glm::length(glm::vec3(matrix[1])),
                              glm::length(glm::vec3(matrix[2]))};
        const float step = snap ? std::min(m_grid, 1.0f) : 0.0f;
        const auto tidy = [&](float v)
        {
            v = std::max(std::max(step, 0.1f), snap ? SnapTo(v, step) : v);
            return edit::NumberJson(std::round(static_cast<double>(v) * 1000.0) / 1000.0);
        };
        if (d.cylinder)
        {
            ApplyEdits(
                "resize",
                edit::SetComponentField(m_doc, *primary, "shape", "radius", tidy(d.startSize.x * scale.x), &error),
                error, d.token);
            ApplyEdits(
                "resize",
                edit::SetComponentField(m_doc, *primary, "shape", "height", tidy(d.startSize.y * scale.y), &error),
                error, d.token);
        }
        else
        {
            edit::DocJson size = edit::DocJson::array();
            for (int a = 0; a < 3; ++a)
            {
                size.push_back(tidy(d.startSize[a] * scale[a]));
            }
            ApplyEdits("resize", edit::SetComponentField(m_doc, *primary, d.component, "size", size, &error), error,
                       d.token);
        }
        return;
    }

    std::vector<edit::Placement> placements = d.placements;
    const edit::Placement& primary = d.placements.back(); // the last selected is the primary
    if (m_tool == Tool::MOVE)
    {
        glm::vec3 delta = glm::vec3(matrix[3]) - glm::vec3(d.start[3]);
        if (snap) // the primary entity lands on the grid, the others keep their places around it
        {
            for (int a = 0; a < 3; ++a)
            {
                if (std::abs(delta[a]) > 1e-6f)
                {
                    delta[a] = SnapTo(primary.position[a] + delta[a], m_grid) - primary.position[a];
                }
            }
        }
        for (edit::Placement& p : placements)
        {
            p.position += delta;
        }
        ApplyEdits("move", edit::SetPlacements(m_doc, placements, &error), error, d.token);
        return;
    }
    // Turn: about the vertical through the handles.
    float turn = TurnBetween(YawOf(d.start), YawOf(matrix));
    if (snap && m_angleSnap)
    {
        turn = SnapTo(primary.yaw + turn, m_angleStep) - primary.yaw;
    }
    const glm::vec3 pivot(d.start[3]);
    for (edit::Placement& p : placements)
    {
        p.yaw += turn;
        if (placements.size() > 1)
        {
            p.position = pivot + sim::RotateY(p.position - pivot, glm::radians(turn));
        }
    }
    ApplyEdits("turn", edit::SetPlacements(m_doc, placements, &error), error, d.token);
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

const render::Model& Editor::GetModel(const std::string& name)
{
    if (const auto it = m_models.find(name); it != m_models.end())
    {
        return it->second;
    }
    std::string error;
    auto loaded = render::LoadModel(m_renderer, sim::ModelFile(m_modelDir, name), &error);
    if (!loaded)
    {
        TG_WARN("model '{}': {}", name, error);
    }
    return m_models.emplace(name, loaded ? std::move(*loaded) : render::Model{}).first->second;
}

const render::Model& Editor::KitModel(const std::string& name)
{
    if (const auto it = m_kitModels.find(name); it != m_kitModels.end())
    {
        return it->second;
    }
    std::string error;
    auto loaded = render::LoadModel(m_renderer, sim::ModelFile(m_dataDir / "models", name), &error);
    if (!loaded)
    {
        TG_WARN("model '{}': {}", name, error);
    }
    return m_kitModels.emplace(name, loaded ? std::move(*loaded) : render::Model{}).first->second;
}

void Editor::DrawScene()
{
    if (InGraph())
    {
        return; // the canvas covers the view
    }
    if (InModel())
    {
        return DrawModelScene();
    }
    const bool prefab = IsPrefabDocument();
    const glm::vec2 size = m_scene.Valid() && !prefab ? m_scene.GetMap().size : glm::vec2(prefab ? 60.0f : 200.0f);
    // The ground: the playable area, and a darker margin round it.
    // In the ground material's look; as a grid, its lines follow the editing grid.
    const render::ShapeLook& ground = m_looks.Look("ground");
    const bool gridded = ground.shading == render::Material::GRID;
    m_renderer.DrawMesh(
        m_ground, glm::scale(glm::translate(glm::mat4(1.0f), {0, -0.05f, 0}), {size.x * 4.0f, 1, size.y * 4.0f}),
        glm::vec4(glm::vec3(ground.color) * 0.65f, 1.0f), ground.shading, gridded ? 4.0f : ground.cell, ground.surface);
    m_renderer.DrawMesh(m_ground, glm::scale(glm::mat4(1.0f), {size.x, 1, size.y}), ground.color, ground.shading,
                        gridded ? std::max(m_grid, 1.0f) * 4.0f : ground.cell, ground.surface);
    if (!prefab)
    {
        const glm::vec4 edge{0.95f, 0.95f, 0.95f, 0.45f};
        for (const auto& [base, extent] : {std::pair{glm::vec3(0, 0, size.y * 0.5f), glm::vec3(size.x, 0.2f, 0.3f)},
                                           std::pair{glm::vec3(0, 0, -size.y * 0.5f), glm::vec3(size.x, 0.2f, 0.3f)},
                                           std::pair{glm::vec3(size.x * 0.5f, 0, 0), glm::vec3(0.3f, 0.2f, size.y)},
                                           std::pair{glm::vec3(-size.x * 0.5f, 0, 0), glm::vec3(0.3f, 0.2f, size.y)}})
        {
            render::DrawShape(m_renderer, m_shapes, sim::CollisionShape::Make(sim::ShapeKind::BOX, base, extent, 0.0f),
                              edge);
        }
    }
    else
    { // a prefab's origin: where an instance's position puts it
        render::DrawShape(m_renderer, m_shapes,
                          sim::CollisionShape::Make(sim::ShapeKind::CYLINDER, {0, 0, 0}, {1.0f, 0.05f, 1.0f}, 0.0f),
                          {1.0f, 0.85f, 0.3f, 0.6f});
    }

    if (m_scene.Valid())
    {
        for (const sim::MapEntity& e : m_scene.GetMap().entities)
        {
            DrawMapEntity(e, glm::vec3(0.0f), 1.0f);
        }
        const auto indices = SelectedIndices();
        if (m_hover && std::find(indices.begin(), indices.end(), *m_hover) == indices.end())
        {
            DrawHighlight(*m_hover, {1.0f, 1.0f, 1.0f, 0.16f});
        }
        const auto primary = PrimaryIndex();
        for (const std::size_t i : indices)
        {
            DrawHighlight(i, i == primary ? glm::vec4(1.0f, 0.72f, 0.2f, 0.38f) : glm::vec4(1.0f, 0.85f, 0.45f, 0.24f));
        }
    }
    const std::optional<Placeable> ghost = m_dragging ? m_dragging : m_placing;
    if (ghost && m_ghostAt)
    {
        DrawGhost(*ghost, *m_ghostAt);
    }
}

void Editor::DrawGhost(const Placeable& what, const glm::vec3& at)
{
    // Built once at the origin, the way it will load, and drawn see-through where it would go.
    if (!m_ghost || !(m_ghost->what == what))
    {
        std::optional<edit::DocJson> entity;
        if (what.kind == "entity")
        {
            entity = edit::NewEntity(m_doc, what.name, glm::vec3(0.0f));
        }
        else if (what.kind == "prefab")
        {
            entity = edit::NewPrefabEntity(m_doc, what.name, glm::vec3(0.0f));
        }
        else
        {
            entity = edit::NewModelEntity(m_doc, what.name, glm::vec3(0.0f));
        }
        edit::DocJson json = edit::DocJson::object();
        json["format"] = sim::Map::FORMAT_VERSION;
        json["size"] = edit::DocJson::array({1000, 1000});
        json["entities"] = edit::DocJson::array();
        if (entity)
        {
            json["entities"].push_back(*entity);
        }
        std::string error;
        m_ghost = Ghost{what, BuildScene(json, &error)};
    }
    bool drawn = false;
    if (m_ghost->scene.Valid())
    {
        for (const sim::MapEntity& e : m_ghost->scene.GetMap().entities)
        {
            DrawMapEntity(e, at, 0.5f);
            drawn = true;
        }
    }
    if (!drawn)
    {
        render::DrawShape(m_renderer, m_shapes,
                          sim::CollisionShape::Make(sim::ShapeKind::BOX, at, glm::vec3(edit::Scene::MARKER_SIZE), 0.0f),
                          {0.45f, 0.75f, 1.0f, 0.45f});
    }
    // A post down to the ground, so the spot is clear.
    render::DrawShape(m_renderer, m_shapes,
                      sim::CollisionShape::Make(sim::ShapeKind::BOX, glm::vec3(at.x, 0.0f, at.z),
                                                glm::vec3(0.08f, std::max(at.y, 0.0f) + 6.0f, 0.08f), 0.0f),
                      {0.45f, 0.75f, 1.0f, 0.7f});
}

void Editor::DrawMapEntity(const sim::MapEntity& e, const glm::vec3& offset, float alpha)
{
    const float yaw = glm::radians(e.transform.yawDegrees);
    const glm::vec3 p = e.transform.position + offset;
    const auto faded = [&](glm::vec4 c)
    {
        c.a *= alpha;
        return c;
    };
    bool drawn = false;
    if (e.shape)
    {
        const auto shape = sim::CollisionShape::Make(edit::ToShapeKind(e.shape->type), p, e.shape->size, yaw);
        render::DrawShape(m_renderer, m_shapes, shape, m_looks.Look(e.target ? "target" : e.shape->material),
                          glm::vec4(1.0f, 1.0f, 1.0f, alpha));
        drawn = true;
    }
    if (e.model)
    {
        const glm::mat4 root = glm::rotate(glm::translate(glm::mat4(1.0f), p), yaw, glm::vec3(0, 1, 0));
        render::DrawModel(m_renderer, GetModel(e.model->name), root, {}, glm::vec4(e.model->tint, alpha));
        drawn = true;
    }
    if (e.spawn)
    {
        const glm::vec3 team = render::TeamColor(e.spawn->team);
        const float r = e.spawn->radius;
        m_renderer.DrawMesh(
            m_shapes.cylinder,
            glm::scale(glm::translate(glm::mat4(1.0f), p + glm::vec3(0, 0.03f, 0)), {2 * r, 0.04f, 2 * r}),
            glm::vec4(team, 0.16f * alpha), render::Material::UNLIT);
        m_renderer.DrawMesh(m_shapes.cylinder,
                            glm::scale(glm::translate(glm::mat4(1.0f), p + glm::vec3(0, 0.75f, 0)), {1.2f, 1.5f, 1.2f}),
                            glm::vec4(team, alpha));
        drawn = true;
    }
    bool pickupModel = false;
    if (e.pickup)
    {
        // Its model, standing where the game's would at the bottom of its bob; else a cube.
        const auto visual = m_visuals.pickups.find(e.pickup->type == sim::PickupType::ARMOR ? "armor" : "ammo");
        const render::Model* look = visual != m_visuals.pickups.end() ? &KitModel(visual->second.model) : nullptr;
        if (look && !look->nodes.empty())
        {
            const glm::mat4 root =
                glm::rotate(glm::translate(glm::mat4(1.0f), p + glm::vec3(0, 0.2f, 0)), yaw, glm::vec3(0, 1, 0));
            render::DrawModel(m_renderer, *look, glm::scale(root, glm::vec3(visual->second.scale)), {},
                              glm::vec4(1.0f, 1.0f, 1.0f, alpha));
            drawn = pickupModel = true;
        }
    }
    if (e.pickup && !pickupModel)
    {
        const glm::vec4 color = e.pickup->type == sim::PickupType::ARMOR ? glm::vec4(0.35f, 0.75f, 1.0f, 1.0f)
                                                                         : glm::vec4(0.95f, 0.80f, 0.30f, 1.0f);
        m_renderer.DrawMesh(
            m_shapes.cube,
            glm::rotate(glm::translate(glm::mat4(1.0f), p + glm::vec3(0, 0.6f, 0)), yaw + 0.785f, glm::vec3(0, 1, 0)) *
                glm::scale(glm::mat4(1.0f), glm::vec3(0.8f)),
            faded(color));
        drawn = true;
    }
    if (e.flag)
    {
        const glm::vec3 team = render::TeamColor(e.flag->team);
        m_renderer.DrawMesh(
            m_shapes.cylinder,
            glm::scale(glm::translate(glm::mat4(1.0f), p + glm::vec3(0, 0.04f, 0)), {5.0f, 0.06f, 5.0f}),
            glm::vec4(team, 0.35f * alpha), render::Material::UNLIT);
        // The game's flag model in its team's colour, standing still; else a pole and cloth.
        const render::Model* look = m_visuals.flag.model.empty() ? nullptr : &KitModel(m_visuals.flag.model);
        if (look && !look->nodes.empty())
        {
            const glm::mat4 root = glm::rotate(glm::translate(glm::mat4(1.0f), p), yaw, glm::vec3(0, 1, 0));
            render::DrawModel(m_renderer, *look, glm::scale(root, glm::vec3(m_visuals.flag.scale)), {},
                              glm::vec4(team, alpha), 1.0f);
        }
        else
        {
            m_renderer.DrawMesh(
                m_shapes.cube,
                glm::scale(glm::translate(glm::mat4(1.0f), p + glm::vec3(0, 1.5f, 0)), {0.12f, 3.0f, 0.12f}),
                faded({0.75f, 0.75f, 0.78f, 1.0f}));
            m_renderer.DrawMesh(
                m_shapes.cube,
                glm::scale(glm::translate(glm::mat4(1.0f), p + glm::vec3(0.8f, 2.5f, 0)), {1.5f, 0.9f, 0.06f}),
                glm::vec4(team, alpha));
        }
        drawn = true;
    }
    if (e.trigger)
    {
        render::DrawShape(m_renderer, m_shapes, sim::CollisionShape::Make(sim::ShapeKind::BOX, p, e.trigger->size, yaw),
                          {1.0f, 0.55f, 0.15f, 0.16f * alpha});
        drawn = true;
    }
    if (!drawn) // nothing to show: a marker to click
    {
        render::DrawShape(m_renderer, m_shapes,
                          sim::CollisionShape::Make(sim::ShapeKind::BOX, p, glm::vec3(edit::Scene::MARKER_SIZE), yaw),
                          {0.8f, 0.8f, 0.85f, 0.4f * alpha});
    }
}

void Editor::DrawHighlight(std::size_t source, const glm::vec4& color)
{
    for (const edit::PickVolume& v : m_scene.Volumes())
    {
        if (m_scene.Sources()[v.entity] == source)
        {
            render::DrawShape(m_renderer, m_shapes, Grown(v.shape, 0.06f), color);
        }
    }
}

} // namespace tg::editor
