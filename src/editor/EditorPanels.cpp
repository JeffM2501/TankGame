// The panels around the viewport: entities, Add, the inspector (built from
// the component schema), problems and the log.

#include "editor/Editor.h"

#include "edit/EntityFields.h"
#include "editor/Placeable.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <format>

namespace tg::editor
{

namespace
{

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c)
                   {
                       return static_cast<char>(std::tolower(c));
                   });
    return s;
}

bool Matches(const std::string& text, const char* filter)
{
    return filter[0] == '\0' || Lower(text).find(Lower(filter)) != std::string::npos;
}

// A two-column property grid, as the synapse editor lays out its inspector.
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

void Row(const char* label, const std::string& help = {})
{
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (!help.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("%s", help.c_str());
    }
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
}

float Number(const edit::DocJson& v, float fallback = 0.0f)
{
    return v.is_number() ? v.get<float>() : fallback;
}

// A float as the file should have it: no float noise.
edit::DocJson Tidy(float v)
{
    return edit::NumberJson(std::round(static_cast<double>(v) * 10000.0) / 10000.0);
}

std::string Text(const edit::DocJson& v)
{
    return v.is_string() ? v.get<std::string>() : std::string();
}

bool Combo(const char* id, const std::string& current, const std::vector<std::string>& options, std::string* chosen)
{
    bool changed = false;
    if (ImGui::BeginCombo(id, current.empty() ? "(none)" : current.c_str()))
    {
        bool listed = false;
        for (const std::string& o : options)
        {
            listed = listed || o == current;
            if (ImGui::Selectable(o.c_str(), o == current))
            {
                *chosen = o;
                changed = o != current;
            }
        }
        if (!listed && !current.empty())
        {
            ImGui::TextDisabled("%s (not found)", current.c_str());
        }
        ImGui::EndCombo();
    }
    return changed;
}

void PlaceableSource(const char* kind, const std::string& name)
{
    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
    {
        PlaceablePayload payload;
        std::snprintf(payload.kind, sizeof(payload.kind), "%s", kind);
        std::snprintf(payload.name, sizeof(payload.name), "%s", name.c_str());
        ImGui::SetDragDropPayload(PLACEABLE_PAYLOAD, &payload, sizeof(payload));
        ImGui::Text("Place %s", name.c_str());
        ImGui::EndDragDropSource();
    }
}

std::string CapitalisedWord(std::string s)
{
    if (!s.empty())
    {
        s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    }
    return s;
}

const ImVec4 TEAM_COLORS[] = {
    {0.95f, 0.35f, 0.32f, 1.0f}, {0.38f, 0.6f, 1.0f, 1.0f}, {0.4f, 0.85f, 0.4f, 1.0f}, {0.95f, 0.85f, 0.3f, 1.0f}};
const char* const TEAM_NAMES[] = {"Red", "Blue", "Green", "Yellow"};

} // namespace

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

std::optional<std::string> Editor::TextField(const char* label, const std::string& value, std::size_t maxLength)
{
    // While a field is being typed in it keeps its own copy of the text; the
    // document changes once, when the user presses Enter or leaves the field.
    const unsigned id = ImGui::GetID(label);
    std::string local;
    std::string* buffer = &local;
    if (m_textItem == id)
    {
        buffer = &m_textBuffer;
    }
    else
    {
        local = value;
    }
    buffer->resize(std::max(maxLength, buffer->size()) + 1, '\0');
    ImGui::InputText(label, buffer->data(), buffer->size());
    std::optional<std::string> done;
    if (ImGui::IsItemActivated())
    {
        m_textItem = id;
        m_textBuffer = buffer->c_str();
    }
    if (ImGui::IsItemDeactivatedAfterEdit())
    {
        done = std::string(buffer->c_str());
        if (done->size() > maxLength)
        {
            done->resize(maxLength);
        }
    }
    if (m_textItem == id && !ImGui::IsItemActive())
    {
        m_textItem = 0;
    }
    return done == value ? std::nullopt : done;
}

std::uint64_t Editor::ItemToken()
{
    const unsigned id = ImGui::GetItemID();
    if (ImGui::IsItemActivated() || m_tokenItem != id)
    {
        m_tokenItem = id;
        m_itemToken = m_nextToken++;
    }
    return m_itemToken;
}

// ---------------------------------------------------------------------------
// Entities
// ---------------------------------------------------------------------------

void Editor::DrawOutliner()
{
    if (!ImGui::Begin("Entities"))
    {
        ImGui::End();
        return;
    }
    if (InModel())
    {
        DrawModelOutliner();
        ImGui::End();
        return;
    }
    if (InGraph())
    {
        DrawGraphOutliner();
        ImGui::End();
        return;
    }
    static char filter[128] = {};
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##filter", "Filter", filter, sizeof(filter));
    const edit::DocJson& entities = m_doc.Entities();
    std::vector<std::size_t> shown;
    std::vector<edit::EntityInfo> infos;
    for (std::size_t i = 0; i < entities.size(); ++i)
    {
        edit::EntityInfo info = edit::DescribeEntity(entities[i]);
        if (!Matches(info.name + " " + info.summary, filter))
        {
            continue;
        }
        shown.push_back(i);
        infos.push_back(std::move(info));
    }
    ImGui::TextDisabled("%zu of %zu", shown.size(), entities.size());
    ImGui::BeginChild("##list", ImVec2(0, 0), ImGuiChildFlags_None);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown.size()));
    std::optional<std::size_t> contextMenuFor;
    while (clipper.Step())
    {
        for (int r = clipper.DisplayStart; r < clipper.DisplayEnd; ++r)
        {
            const std::size_t i = shown[static_cast<std::size_t>(r)];
            const edit::EntityInfo& info = infos[static_cast<std::size_t>(r)];
            ImGui::PushID(static_cast<int>(i));
            const std::string name = info.name.empty() ? "(unnamed)" : info.name;
            if (ImGui::Selectable(name.c_str(), IsSelected(info.id), ImGuiSelectableFlags_AllowDoubleClick))
            {
                const ImGuiIO& io = ImGui::GetIO();
                ClickSelect(i, io.KeyCtrl, io.KeyShift);
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    FrameSelection();
                }
            }
            if (ImGui::BeginPopupContextItem())
            {
                if (!IsSelected(info.id))
                {
                    SelectOnly(i);
                }
                contextMenuFor = i;
                if (ImGui::MenuItem("Frame", "F"))
                {
                    FrameSelection();
                }
                if (ImGui::MenuItem("Duplicate", "Ctrl+D"))
                {
                    DuplicateSelection();
                }
                if (ImGui::MenuItem("Delete", "Del"))
                {
                    DeleteSelection();
                }
                if (m_editingPrefab.empty() && ImGui::MenuItem("Make prefab from selection..."))
                {
                    m_openMakePrefab = true;
                }
                if (entities[i].contains("prefab") && entities[i]["prefab"].is_object() &&
                    ImGui::MenuItem("Edit prefab"))
                {
                    EditPrefab(entities[i]["prefab"].value("name", ""));
                }
                if (entities[i].contains("model") && entities[i]["model"].is_object() &&
                    ImGui::MenuItem("Inspect model"))
                {
                    OpenModel(sim::ModelFile(m_modelDir, entities[i]["model"].value("name", "")));
                }
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%s", info.summary.c_str());
            ImGui::PopID();
        }
    }
    (void)contextMenuFor;
    ImGui::EndChild();
    ImGui::End();
}

// ---------------------------------------------------------------------------
// Add
// ---------------------------------------------------------------------------

void Editor::DrawAddPanel()
{
    if (!ImGui::Begin("Add"))
    {
        ImGui::End();
        return;
    }
    if (InModel())
    {
        DrawModelAddPanel();
        ImGui::End();
        return;
    }
    if (InGraph())
    {
        DrawGraphAddPanel();
        ImGui::End();
        return;
    }
    static char filter[128] = {};
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##filter", "Filter", filter, sizeof(filter));
    ImGui::TextDisabled("Drag into the viewport, or click then click there.");
    ImGui::BeginChild("##assets");
    const auto item = [&](const char* kind, const std::string& name, const std::string& shownName)
    {
        const Placeable what{kind, name};
        const bool on = m_placing && *m_placing == what;
        ImGui::PushID(kind);
        ImGui::PushID(name.c_str());
        if (ImGui::Selectable(shownName.c_str(), on))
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
        PlaceableSource(kind, name);
        ImGui::PopID();
        ImGui::PopID();
    };
    if (ImGui::CollapsingHeader("Entities", ImGuiTreeNodeFlags_DefaultOpen))
    {
        for (const std::string& kind : edit::NEW_ENTITY_KINDS)
        {
            if (Matches(kind, filter))
            {
                item("entity", kind, kind);
            }
        }
    }
    if (ImGui::CollapsingHeader("Prefabs", ImGuiTreeNodeFlags_DefaultOpen))
    {
        for (const std::string& name : m_prefabNames)
        {
            if (!Matches(name, filter))
            {
                continue;
            }
            item("prefab", name, name);
            if (ImGui::BeginPopupContextItem(name.c_str()))
            {
                if (ImGui::MenuItem("Edit prefab"))
                {
                    EditPrefab(name);
                }
                ImGui::EndPopup();
            }
        }
        if (m_prefabNames.empty())
        {
            ImGui::TextDisabled("None in %s", m_prefabDir.string().c_str());
        }
    }
    if (ImGui::CollapsingHeader("Models", ImGuiTreeNodeFlags_DefaultOpen))
    {
        for (const std::string& name : m_modelNames)
        {
            if (!Matches(name, filter))
            {
                continue;
            }
            item("model", name, name);
            if (ImGui::BeginPopupContextItem(name.c_str()))
            {
                if (ImGui::MenuItem("Inspect model"))
                {
                    OpenModel(sim::ModelFile(m_modelDir, name));
                }
                ImGui::EndPopup();
            }
        }
        if (m_modelNames.empty())
        {
            ImGui::TextDisabled("None in %s", m_modelDir.string().c_str());
        }
    }
    ImGui::EndChild();
    ImGui::End();
}

// ---------------------------------------------------------------------------
// The inspector
// ---------------------------------------------------------------------------

void Editor::DrawInspector()
{
    if (!ImGui::Begin("Inspector"))
    {
        ImGui::End();
        return;
    }
    if (InGraph())
    {
        InspectGraph();
    }
    else if (InModel())
    {
        InspectModel();
    }
    else if (const auto primary = PrimaryIndex())
    {
        InspectEntity(*primary);
    }
    else
    {
        InspectMap();
    }
    ImGui::End();
}

void Editor::InspectMap()
{
    std::string error;
    if (IsPrefabDocument())
    {
        ImGui::SeparatorText("Prefab");
        ImGui::TextWrapped("Entities here are placed relative to an instance's position. Save, then go back to "
                           "the map to see every instance change.");
        if (BeginGrid("##prefab"))
        {
            Row("Name");
            if (const auto name = TextField("##name", Text(m_doc.GetJson().value("name", edit::DocJson())), 256))
            {
                ApplyEdits("rename the prefab",
                           std::vector<edit::DocEdit>{edit::DocEdit::Set(edit::DocPointer("/name"), *name)}, "");
            }
            ImGui::EndTable();
        }
        return;
    }
    ImGui::SeparatorText("Map");
    const edit::DocJson& root = m_doc.GetJson();
    const edit::DocJson header = root.value("header", edit::DocJson::object());
    if (BeginGrid("##header"))
    {
        for (const sim::FieldSpec& f : sim::HeaderSchema())
        {
            ImGui::PushID(f.key.c_str());
            if (f.key == "size")
            {
                Row("Size (x, z)", "The playable area in metres, centred on the origin.");
                const edit::DocJson size = root.value("size", edit::DocJson::array({200, 200}));
                float v[2] = {size.is_array() && size.size() == 2 ? Number(size[0], 200) : 200.0f,
                              size.is_array() && size.size() == 2 ? Number(size[1], 200) : 200.0f};
                const float before[2] = {v[0], v[1]};
                if (ImGui::DragFloat2("##size", v, 1.0f, 1.0f, 200000.0f, "%.0f m"))
                {
                    const std::uint64_t token = ItemToken();
                    for (int part = 0; part < 2; ++part)
                    {
                        if (v[part] != before[part])
                        {
                            ApplyEdits("change the map's size",
                                       edit::SetHeaderField(m_doc, "size", part,
                                                            edit::FormatNumber(std::round(v[part])), &error),
                                       error, token);
                        }
                    }
                }
            }
            else
            {
                Row(f.label.c_str(), f.help);
                const std::string current = header.is_object() ? Text(header.value(f.key, edit::DocJson())) : "";
                if (const auto value = TextField("##v", current, f.key == "name" ? 256 : 4096))
                {
                    ApplyEdits("change the map's " + f.key, edit::SetHeaderField(m_doc, f.key, 0, *value, &error),
                               error);
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::SeparatorText("Script");
    if (m_doc.Path().empty())
    {
        ImGui::TextDisabled("Save the map to give it a script.");
    }
    else
    {
        const std::string name = "maps/" + m_doc.Path().stem().string();
        std::error_code ec;
        const bool exists = std::filesystem::exists(script::ScriptPath(m_dataDir, name), ec);
        ImGui::TextUnformatted(name.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton(exists ? "Edit" : "Create"))
        {
            OpenScript(script::ScriptPath(m_dataDir, name), name);
        }
        ImGui::TextDisabled(exists ? "Runs in every room that plays this map."
                                   : "None yet: runs in every room that plays this map.");
    }

    ImGui::SeparatorText("Teams");
    ImGui::TextDisabled("Spawn points and flags per team. Rooms choose the mode and how many teams play.");
    if (m_scene.Valid() && ImGui::BeginTable("##teams", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH))
    {
        ImGui::TableSetupColumn("Team");
        ImGui::TableSetupColumn("Spawns");
        ImGui::TableSetupColumn("Flags");
        ImGui::TableHeadersRow();
        const edit::TeamCounts counts = edit::CountTeams(m_scene.GetMap());
        for (int t = 0; t < 4; ++t)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(TEAM_COLORS[t], "%s", TEAM_NAMES[t]);
            ImGui::TableNextColumn();
            ImGui::Text("%d", counts.spawns[t]);
            ImGui::TableNextColumn();
            ImGui::Text("%d", counts.flags[t]);
        }
        ImGui::EndTable();
    }
}

void Editor::InspectEntity(std::size_t index)
{
    std::string error;
    const edit::DocJson& e = m_doc.Entities()[index];
    const edit::EntityInfo info = edit::DescribeEntity(e);
    const auto indices = SelectedIndices();
    ImGui::Text("%s", info.name.empty() ? "(unnamed)" : info.name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", info.summary.c_str());
    if (indices.size() > 1)
    {
        ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.35f, 1.0f),
                           "%zu selected: the handles move them all, the fields "
                           "below are this one's.",
                           indices.size());
    }
    if (ImGui::Button("Duplicate"))
    {
        DuplicateSelection();
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete"))
    {
        DeleteSelection();
        return;
    }
    ImGui::SameLine();
    if (ImGui::Button("Frame"))
    {
        FrameSelection();
    }
    if (m_editingPrefab.empty())
    {
        ImGui::SameLine();
        if (ImGui::Button("Make prefab..."))
        {
            m_openMakePrefab = true;
        }
    }

    if (ImGui::CollapsingHeader("Entity", ImGuiTreeNodeFlags_DefaultOpen) && BeginGrid("##entity"))
    {
        Row("Name");
        if (const auto name = TextField("##name", info.name, 256))
        {
            ApplyEdits("rename an entity", edit::FieldEdits(m_doc, index, edit::Field::NAME, *name, &error), error);
        }
        edit::Placement placement = edit::PlacementOf(m_doc, index);
        Row("Position", "Metres. The bottom centre of shapes; y is height above the ground.");
        float position[3] = {placement.position.x, placement.position.y, placement.position.z};
        if (ImGui::DragFloat3("##position", position, 0.1f, -100000.0f, 100000.0f, "%.2f"))
        {
            placement.position = {position[0], position[1], position[2]};
            ApplyEdits("move", edit::SetPlacements(m_doc, {placement}, &error), error, ItemToken());
        }
        Row("Yaw", "Degrees about the vertical; 0 faces +z, 90 faces +x.");
        float yaw = placement.yaw;
        if (ImGui::DragFloat("##yaw", &yaw, 1.0f, -3600.0f, 3600.0f, "%.1f°"))
        {
            placement.yaw = yaw;
            ApplyEdits("turn", edit::SetPlacements(m_doc, {placement}, &error), error, ItemToken());
        }
        Row("Id");
        ImGui::TextDisabled("%s", info.id.c_str());
        ImGui::EndTable();
    }

    if (e.contains("prefab") && e["prefab"].is_object())
    {
        if (ImGui::CollapsingHeader("Prefab instance", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::TextDisabled("Its pieces come from the prefab file; edit the prefab to change every instance.");
            if (BeginGrid("##prefab"))
            {
                Row("Prefab");
                std::string chosen;
                if (Combo("##prefabname", e["prefab"].value("name", ""), m_prefabNames, &chosen))
                {
                    ApplyEdits("change the prefab", edit::SetPrefabName(m_doc, index, chosen, &error), error);
                }
                ImGui::EndTable();
            }
            if (ImGui::Button("Edit prefab"))
            {
                EditPrefab(e["prefab"].value("name", ""));
            }
            if (e["prefab"].contains("overrides"))
            {
                ImGui::SameLine();
                if (ImGui::Button("Clear overrides"))
                {
                    ApplyEdits("clear overrides", edit::ClearOverrides(m_doc, index, &error), error);
                }
            }
        }
        return;
    }

    for (const sim::ComponentSpec& c : sim::ComponentSchema())
    {
        if (e.contains(c.key) && e[c.key].is_object())
        {
            InspectComponent(index, c);
        }
    }

    const auto addable = edit::AddableComponents(m_doc, index);
    if (!addable.empty())
    {
        ImGui::Spacing();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##add", "Add a component..."))
        {
            for (const std::string& key : addable)
            {
                const sim::ComponentSpec* spec = sim::FindComponent(key);
                if (ImGui::Selectable(spec ? spec->label.c_str() : key.c_str()))
                {
                    ApplyEdits("add " + key, edit::AddComponent(m_doc, index, key, &error), error);
                }
                if (spec && !spec->help.empty() && ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("%s", spec->help.c_str());
                }
            }
            ImGui::EndCombo();
        }
    }
}

void Editor::InspectComponent(std::size_t index, const sim::ComponentSpec& spec)
{
    std::string error;
    ImGui::PushID(spec.key.c_str());
    bool keep = true;
    const bool open = ImGui::CollapsingHeader(spec.label.c_str(), &keep, ImGuiTreeNodeFlags_DefaultOpen);
    if (!keep)
    {
        ApplyEdits("remove " + spec.key, edit::RemoveComponent(m_doc, index, spec.key, &error), error);
        ImGui::PopID();
        return;
    }
    if (!open)
    {
        ImGui::PopID();
        return;
    }
    // Read again: the entity is the same, but an edit above may have changed it.
    const edit::DocJson comp = m_doc.Entities()[index][spec.key];
    const Json plain = Json::parse(comp.dump());
    if (!spec.help.empty())
    {
        ImGui::TextDisabled("%s", spec.help.c_str());
    }
    if (!BeginGrid("##fields"))
    {
        ImGui::PopID();
        return;
    }
    const std::string what = "change " + Lower(spec.label);
    for (const sim::FieldSpec& f : spec.fields)
    {
        if (!sim::FieldApplies(f, plain))
        {
            continue;
        }
        ImGui::PushID(f.key.c_str());
        const edit::DocJson value = comp.contains(f.key) ? comp[f.key] : edit::DocJson::parse(f.fallback.dump());
        const float lo = std::isfinite(f.min) ? static_cast<float>(f.min) + (f.minExclusive ? 0.01f : 0.0f) : -1e5f;
        const float hi = std::isfinite(f.max) ? static_cast<float>(f.max) : 1e5f;
        const auto set = [&](const edit::DocJson& v, std::uint64_t token)
        {
            ApplyEdits(what, edit::SetComponentField(m_doc, index, spec.key, f.key, v, &error), error, token);
        };
        if (f.type != sim::FieldType::KEYS && f.type != sim::FieldType::MOVERS)
        {
            Row(f.label.c_str(), f.help);
        }
        switch (f.type)
        {
        case sim::FieldType::NUMBER:
        {
            float v = Number(value);
            if (ImGui::DragFloat("##v", &v, 0.1f, lo, hi, "%.2f", ImGuiSliderFlags_AlwaysClamp))
            {
                set(Tidy(v), ItemToken());
            }
            break;
        }
        case sim::FieldType::INTEGER:
        {
            int v = value.is_number() ? value.get<int>() : 0;
            if (f.key == "team")
            {
                // Teams by name, not number; -1 (triggers) is any team.
                const auto label = [](int t)
                {
                    return t < 0 ? std::string("Any team") : t < 4 ? std::string(TEAM_NAMES[t]) : std::to_string(t);
                };
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::BeginCombo("##v", label(v).c_str()))
                {
                    for (int t = static_cast<int>(lo); t <= static_cast<int>(hi); ++t)
                    {
                        if (ImGui::Selectable(label(t).c_str(), t == v) && t != v)
                        {
                            set(edit::DocJson(t), 0);
                        }
                    }
                    ImGui::EndCombo();
                }
                break;
            }
            if (ImGui::DragInt("##v", &v, 0.1f, static_cast<int>(lo), static_cast<int>(hi), "%d",
                               ImGuiSliderFlags_AlwaysClamp))
            {
                set(edit::DocJson(v), ItemToken());
            }
            break;
        }
        case sim::FieldType::VEC2:
        case sim::FieldType::VEC3:
        {
            const int n = f.type == sim::FieldType::VEC2 ? 2 : 3;
            float v[3] = {};
            for (int i = 0; i < n; ++i)
            {
                v[i] = value.is_array() && value.size() == static_cast<std::size_t>(n) ? Number(value[i]) : 0.0f;
            }
            const bool changed = n == 2
                                     ? ImGui::DragFloat2("##v", v, 0.1f, lo, hi, "%.2f", ImGuiSliderFlags_AlwaysClamp)
                                     : ImGui::DragFloat3("##v", v, 0.1f, lo, hi, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            if (changed)
            {
                edit::DocJson out = edit::DocJson::array();
                for (int i = 0; i < n; ++i)
                {
                    out.push_back(Tidy(v[i]));
                }
                set(out, ItemToken());
            }
            break;
        }
        case sim::FieldType::TEXT:
            if (const auto t = TextField("##v", Text(value), 256))
            {
                set(edit::DocJson(*t), 0);
            }
            break;
        case sim::FieldType::BOOL:
        {
            bool v = value.is_boolean() && value.get<bool>();
            if (ImGui::Checkbox("##v", &v))
            {
                set(edit::DocJson(v), 0);
            }
            break;
        }
        case sim::FieldType::CHOICE:
        case sim::FieldType::MODEL:
        case sim::FieldType::MATERIAL:
        case sim::FieldType::PREFAB:
        {
            const std::vector<std::string> materials =
                f.type == sim::FieldType::MATERIAL ? MaterialNames() : std::vector<std::string>();
            const std::vector<std::string>& options = f.type == sim::FieldType::CHOICE     ? f.choices
                                                      : f.type == sim::FieldType::MODEL    ? m_modelNames
                                                      : f.type == sim::FieldType::MATERIAL ? materials
                                                                                           : m_prefabNames;
            std::string chosen;
            if (Combo("##v", Text(value), options, &chosen))
            {
                set(edit::DocJson(chosen), 0);
            }
            break;
        }
        case sim::FieldType::KEYS:
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(f.label.c_str());
            if (!f.help.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::SetTooltip("%s", f.help.c_str());
            }
            ImGui::TableNextColumn();
            if (ImGui::BeginTable("##keys", 6, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_RowBg))
            {
                for (const char* h : {"time", "x", "y", "z", "yaw"})
                {
                    ImGui::TableSetupColumn(h);
                }
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 18.0f);
                ImGui::TableHeadersRow();
                const std::size_t count = value.is_array() ? value.size() : 0;
                for (std::size_t k = 0; k < count; ++k)
                {
                    const edit::DocJson& key = value[k];
                    const edit::DocJson pos = key.is_object() ? key.value("position", edit::DocJson::array({0, 0, 0}))
                                                              : edit::DocJson::array({0, 0, 0});
                    float parts[5] = {key.is_object() ? Number(key.value("time", edit::DocJson(0))) : 0.0f,
                                      pos.is_array() && pos.size() == 3 ? Number(pos[0]) : 0.0f,
                                      pos.is_array() && pos.size() == 3 ? Number(pos[1]) : 0.0f,
                                      pos.is_array() && pos.size() == 3 ? Number(pos[2]) : 0.0f,
                                      key.is_object() ? Number(key.value("yaw", edit::DocJson(0))) : 0.0f};
                    static const char* const PARTS[] = {"time", "x", "y", "z", "yaw"};
                    ImGui::PushID(static_cast<int>(k));
                    ImGui::TableNextRow();
                    ImGui::BeginDisabled(k == 0); // the rest pose: move the entity instead
                    for (int p = 0; p < 5; ++p)
                    {
                        ImGui::TableNextColumn();
                        ImGui::PushID(p);
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        if (ImGui::DragFloat("##k", &parts[p], p == 0 ? 0.05f : 0.1f, 0.0f, 0.0f, "%.2f"))
                        {
                            ApplyEdits(
                                "change a key",
                                edit::SetMoverKey(m_doc, index, k, PARTS[p], edit::FormatNumber(parts[p]), &error),
                                error, ItemToken());
                        }
                        ImGui::PopID();
                    }
                    ImGui::TableNextColumn();
                    if (k > 0 && ImGui::SmallButton("x"))
                    {
                        ApplyEdits("remove a key", edit::RemoveMoverKey(m_doc, index, k, &error), error);
                    }
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            if (ImGui::SmallButton("Add a key"))
            {
                ApplyEdits("add a key", edit::AddMoverKey(m_doc, index, &error), error);
            }
            break;
        }
        case sim::FieldType::MOVERS:
        {
            Row(f.label.c_str(), f.help);
            const auto movers = edit::TriggeredMovers(m_doc);
            std::vector<std::string> listed;
            if (value.is_array())
            {
                for (const edit::DocJson& id : value)
                {
                    if (id.is_string())
                    {
                        listed.push_back(id.get<std::string>());
                    }
                }
            }
            for (const std::string& id : listed)
            {
                ImGui::PushID(id.c_str());
                auto it = std::find_if(movers.begin(), movers.end(),
                                       [&](const auto& m)
                                       {
                                           return m.first == id;
                                       });
                if (ImGui::SmallButton("x"))
                {
                    ApplyEdits("stop starting a mover", edit::RemoveTriggerMover(m_doc, index, id, &error), error);
                }
                ImGui::SameLine();
                ImGui::TextUnformatted(it != movers.end() ? it->second.c_str()
                                                          : (id + " (not a triggered mover)").c_str());
                ImGui::PopID();
            }
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##addmover", "Start a triggered mover..."))
            {
                for (const auto& [id, name] : movers)
                {
                    if (std::find(listed.begin(), listed.end(), id) == listed.end() &&
                        ImGui::Selectable((name + "##" + id).c_str()))
                    {
                        ApplyEdits("start a mover", edit::AddTriggerMover(m_doc, index, id, &error), error);
                    }
                }
                if (movers.empty())
                {
                    ImGui::TextDisabled("No triggered movers in the map");
                }
                ImGui::EndCombo();
            }
            break;
        }
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
    ImGui::PopID();
}

// ---------------------------------------------------------------------------
// Problems, the log, making a prefab
// ---------------------------------------------------------------------------

void Editor::DrawProblems()
{
    const std::string title = m_problems.empty() ? std::string("Problems###Problems")
                                                 : std::format("Problems ({})###Problems", m_problems.size());
    if (!ImGui::Begin(title.c_str()))
    {
        ImGui::End();
        return;
    }
    if (m_problems.empty())
    {
        ImGui::TextColored(ImVec4(0.48f, 0.89f, 0.58f, 1.0f),
                           InGraph()   ? "No problems: the game would load this script."
                           : InModel() ? "No problems: the game would load this setup."
                                       : "No problems: mapc would accept this.");
    }
    for (std::size_t i = 0; i < m_problems.size(); ++i)
    {
        const edit::Problem& p = m_problems[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::PushStyleColor(ImGuiCol_Text,
                              p.error ? ImVec4(1.0f, 0.48f, 0.42f, 1.0f) : ImVec4(0.91f, 0.76f, 0.35f, 1.0f));
        const bool clicked = ImGui::Selectable(std::format("{}  {}", p.error ? "error" : "warning", p.text).c_str());
        if (clicked && InGraph())
        {
            const edit::DocJson& nodes = edit::GraphNodes(edit::GraphRef(m_doc, p.function));
            const bool node = p.source && *p.source < nodes.size() && nodes[*p.source].contains("id");
            // The status bar and the list follow what is shown: nothing of this one is used after.
            if (const edit::Problem problem = p; !problem.import.empty())
            {
                OpenImport(problem.import, problem.function);
                ImGui::PopStyleColor();
                ImGui::PopID();
                break;
            }
            ShowGraphNode(p.function, node ? nodes[*p.source]["id"].get<std::string>() : std::string());
            ImGui::PopStyleColor();
            ImGui::PopID();
            break;
        }
        if (clicked && p.source && InModel())
        {
            m_selection = {"collider:" + std::to_string(*p.source)};
            FrameSelection();
        }
        else if (clicked && p.source && *p.source < m_doc.EntityCount())
        {
            SelectOnly(*p.source);
            FrameSelection();
        }
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ImGui::End();
}

void Editor::DrawLog()
{
    if (!ImGui::Begin("Log"))
    {
        ImGui::End();
        return;
    }
    // Which lines: the editor's own, and the play-test server's and client's.
    static const char* const SOURCES[] = {"editor", "server", "client"};
    for (int s = 0; s < 3; ++s)
    {
        if (s > 0)
        {
            ImGui::SameLine();
        }
        ImGui::Checkbox(CapitalisedWord(SOURCES[s]).c_str(), &m_logShows[s]);
    }
    ImGui::Separator();
    ImGui::BeginChild("##lines", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    if (m_log)
    {
        std::uint64_t serial = 0;
        const auto all = m_log->Lines(&serial);
        std::vector<const LogLine*> lines;
        lines.reserve(all.size());
        for (const LogLine& l : all)
        {
            for (int s = 0; s < 3; ++s)
            {
                if (m_logShows[s] && l.source == SOURCES[s])
                {
                    lines.push_back(&l);
                }
            }
        }
        const bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 2.0f;
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(lines.size()));
        while (clipper.Step())
        {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            {
                const LogLine& l = *lines[static_cast<std::size_t>(i)];
                const ImVec4 color = l.level == "error"     ? ImVec4(1.0f, 0.48f, 0.42f, 1.0f)
                                     : l.level == "warn"    ? ImVec4(0.91f, 0.76f, 0.35f, 1.0f)
                                     : l.source != "editor" ? ImVec4(0.62f, 0.74f, 0.86f, 1.0f)
                                                            : ImVec4(0.78f, 0.8f, 0.83f, 1.0f);
                ImGui::TextColored(color, "%s", l.text.c_str());
            }
        }
        if (atBottom)
        {
            ImGui::SetScrollHereY(1.0f);
        }
    }
    ImGui::EndChild();
    ImGui::End();
}

void Editor::DrawPlayTestPanel()
{
    if (!ImGui::Begin("Play-test"))
    {
        ImGui::End();
        return;
    }
    const bool running = m_playTest && m_playTest->ServerRunning();
    ImGui::TextWrapped("Saves the map and plays it on a local server (no sign-in), with the game client joined. "
                       "While it runs, every save reloads the room.");
    if (BeginGrid("##play"))
    {
        static const char* const MODES[] = {"ffa", "tdm", "ctf"};
        static const char* const MODE_NAMES[] = {"Free for all", "Team deathmatch", "Capture the flag"};
        int mode = 0;
        for (int i = 0; i < 3; ++i)
        {
            if (m_playSettings.mode == MODES[i])
            {
                mode = i;
            }
        }
        Row("Mode");
        if (ImGui::Combo("##mode", &mode, MODE_NAMES, 3))
        {
            m_playSettings.mode = MODES[mode];
        }
        Row("Teams");
        ImGui::BeginDisabled(m_playSettings.mode == "ffa");
        ImGui::SliderInt("##teams", &m_playSettings.teams, 2, 4);
        ImGui::EndDisabled();
        Row("Bots");
        ImGui::SliderInt("##bots", &m_playSettings.bots, 0, 15);
        Row("Bot skill");
        static const char* const SKILLS[] = {"training", "easy", "normal", "hard"};
        int skill = 2;
        for (int i = 0; i < 4; ++i)
        {
            if (m_playSettings.botSkill == SKILLS[i])
            {
                skill = i;
            }
        }
        if (ImGui::Combo("##skill", &skill, SKILLS, 4))
        {
            m_playSettings.botSkill = SKILLS[skill];
        }
        Row("Your name", "Blank: your user name.");
        if (const auto name = TextField("##name", m_playSettings.playerName, 31))
        {
            m_playSettings.playerName = *name;
        }
        Row("Port", "The local server's UDP port.");
        ImGui::InputInt("##port", &m_playSettings.port, 0);
        m_playSettings.port = std::clamp(m_playSettings.port, 1024, 65534); // the debugger takes the next
        ImGui::EndTable();
    }
    if (ImGui::Button(running ? "Save and reload (F5)" : "Play (F5)"))
    {
        StartPlayTest();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!running);
    if (ImGui::Button("Stop (Shift+F5)"))
    {
        StopPlayTest();
    }
    ImGui::EndDisabled();
    if (running)
    {
        ImGui::TextDisabled("Changing the mode, teams, bots or port takes effect on Stop, then Play.");
    }
    if (m_playTest && !m_playTest->GetState().empty())
    {
        ImGui::TextColored(m_playTest->StateBad() ? ImVec4(1.0f, 0.48f, 0.42f, 1.0f)
                                                  : ImVec4(0.48f, 0.89f, 0.58f, 1.0f),
                           "%s", m_playTest->GetState().c_str());
    }
    ImGui::End();
}

void Editor::DrawMakePrefabPopup()
{
    if (m_openMakePrefab)
    {
        m_openMakePrefab = false;
        m_prefabName[0] = '\0';
        ImGui::OpenPopup("Make prefab");
    }
    if (!ImGui::BeginPopupModal("Make prefab", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        return;
    }
    ImGui::Text("Make a prefab from the %zu selected entities.", SelectedIndices().size());
    ImGui::TextDisabled("It is written to %s, and one instance takes their place.", m_prefabDir.string().c_str());
    if (ImGui::IsWindowAppearing())
    {
        ImGui::SetKeyboardFocusHere();
    }
    const bool enter = ImGui::InputTextWithHint("##name", "name, e.g. bunkers/small", m_prefabName,
                                                sizeof(m_prefabName), ImGuiInputTextFlags_EnterReturnsTrue);
    const bool valid = sim::IsValidPrefabName(m_prefabName);
    if (m_prefabName[0] != '\0' && !valid)
    {
        ImGui::TextColored(ImVec4(1.0f, 0.48f, 0.42f, 1.0f), "Letters, digits, _ and -, with / between folders");
    }
    ImGui::BeginDisabled(!valid);
    if (ImGui::Button("Make") || (enter && valid))
    {
        MakePrefab(m_prefabName);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

} // namespace tg::editor
