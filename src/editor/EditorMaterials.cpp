// The Materials panel: defs/materials.json, edited with the viewport drawing
// shapes in the materials as they change, and saved back to the file.

#include "editor/Editor.h"

#include "core/Log.h"
#include "edit/MapEdits.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>

namespace tg::editor
{

namespace
{

constexpr const char* MATERIALS_FILE = "defs/materials.json";
// Materials the game needs: they can't be deleted or renamed (the fallback can be changed).
bool IsBuiltIn(const std::string& name)
{
    return name == "ground" || name == "target";
}

void MaterialRow(const char* label, const char* help = nullptr)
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

// A combo of names with "(none)" first; true when the choice changed.
bool NameCombo(const char* id, std::string& value, const std::vector<std::string>& names, bool allowNone)
{
    bool changed = false;
    if (ImGui::BeginCombo(id, value.empty() ? "(none)" : value.c_str(), ImGuiComboFlags_HeightLarge))
    {
        if (allowNone && ImGui::Selectable("(none)", value.empty()) && !value.empty())
        {
            value.clear();
            changed = true;
        }
        bool listed = value.empty();
        for (const std::string& n : names)
        {
            listed = listed || n == value;
            if (ImGui::Selectable(n.c_str(), n == value) && n != value)
            {
                value = n;
                changed = true;
            }
        }
        if (!listed)
        {
            ImGui::TextDisabled("%s (not found)", value.c_str());
        }
        ImGui::EndCombo();
    }
    return changed;
}

bool ValidMaterialName(const std::string& name)
{
    if (name.empty() || name.size() > 48)
    {
        return false;
    }
    return std::all_of(name.begin(), name.end(),
                       [](char c)
                       {
                           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                                  c == '_' || c == '-';
                       });
}

} // namespace

void Editor::ReloadTextures()
{
    m_textureNames.clear();
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(m_dataDir / "textures", ec))
    {
        if (entry.is_regular_file(ec) && entry.path().extension() == ".png")
        {
            m_textureNames.push_back(entry.path().stem().string());
        }
    }
    std::sort(m_textureNames.begin(), m_textureNames.end());
    m_looks.ReloadTextures();
    if (!m_materials.materials.empty())
    {
        MaterialsChanged();
    }
}

void Editor::LoadMaterials()
{
    m_materialsDirty = false;
    m_materialsError.clear();
    std::string current = "materials";
    try
    {
        std::string why;
        const auto json = LoadJsonFile(m_dataDir / MATERIALS_FILE, &why);
        if (!json)
        {
            throw std::runtime_error(why);
        }
        m_materials = sim::ParseMapMaterials(*json, m_dataDir, current);
    }
    catch (const std::exception& e)
    {
        m_materials = {};
        m_materialsError = current + ": " + e.what();
        TG_WARN("{}: {} (shapes are drawn in one colour)", MATERIALS_FILE, m_materialsError);
    }
    if (!m_materials.materials.contains(m_material))
    {
        m_material = m_materials.materials.empty() ? std::string() : m_materials.materials.begin()->first;
    }
    MaterialsChanged();
}

void Editor::MaterialsChanged()
{
    std::vector<std::string> warnings;
    m_looks.Create(m_renderer, m_materials, m_dataDir, &warnings);
    for (const std::string& w : warnings)
    {
        TG_WARN("materials: {}", w);
    }
}

bool Editor::SaveMaterials()
{
    const std::string text = sim::WriteMapMaterials(m_materials);
    // What the game will read back, checked before the file is touched.
    try
    {
        std::string current;
        sim::ParseMapMaterials(Json::parse(text, nullptr, true, true), m_dataDir, current);
    }
    catch (const std::exception& e)
    {
        m_materialsError = std::string("not saved: ") + e.what();
        TG_ERROR("{}: {}", MATERIALS_FILE, m_materialsError);
        return false;
    }
    const std::filesystem::path file = m_dataDir / MATERIALS_FILE;
    const std::filesystem::path temp = file.string() + ".tmp";
    {
        std::ofstream out(temp); // text mode: the repository's line endings
        out << text;
        if (!out)
        {
            TG_ERROR("cannot write {}", temp.string());
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, file, ec);
    if (ec)
    {
        TG_ERROR("cannot replace {}: {}", file.string(), ec.message());
        return false;
    }
    m_materialsDirty = false;
    m_materialsError.clear();
    TG_INFO("saved {}", file.string());
    return true;
}

bool Editor::ConfirmDiscardMaterials()
{
    if (!m_materialsDirty)
    {
        return true;
    }
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Save"},
        {0, 2, "Don't save"},
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"},
    };
    const SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING,
                                 m_window,
                                 "Unsaved changes",
                                 "Save the changes to the materials (data/defs/materials.json)?",
                                 3,
                                 buttons,
                                 nullptr};
    int choice = 0;
    if (!SDL_ShowMessageBox(&box, &choice))
    {
        return false;
    }
    if (choice == 2)
    {
        return true;
    }
    return choice == 1 && SaveMaterials();
}

std::vector<std::string> Editor::MaterialNames() const
{
    std::vector<std::string> names;
    for (const auto& [name, m] : m_materials.materials)
    {
        if (name != "ground")
        {
            names.push_back(name);
        }
    }
    return names;
}

std::size_t Editor::MaterialUses(const std::string& material) const
{
    if (InGraph() || InModel())
    {
        return 0;
    }
    const edit::DocJson& j = m_doc.GetJson();
    if (!j.contains("entities") || !j["entities"].is_array())
    {
        return 0;
    }
    std::size_t count = 0;
    for (const edit::DocJson& e : j["entities"])
    {
        if (!e.is_object() || !e.contains("shape") || !e["shape"].is_object())
        {
            continue;
        }
        const edit::DocJson& shape = e["shape"];
        const std::string name = shape.contains("material") && shape["material"].is_string()
                                     ? shape["material"].get<std::string>()
                                     : std::string("box");
        count += name == material;
    }
    return count;
}

void Editor::DrawMaterialsPanel()
{
    if (!m_showMaterials)
    {
        return;
    }
    // Beside the inspector the first time (an older saved layout has no place for it).
    if (const ImGuiWindow* inspector = ImGui::FindWindowByName("Inspector"); inspector && inspector->DockId)
    {
        ImGui::SetNextWindowDockID(inspector->DockId, ImGuiCond_FirstUseEver);
    }
    if (!ImGui::Begin("Materials", &m_showMaterials))
    {
        ImGui::End();
        return;
    }

    ImGui::BeginDisabled(!m_materialsDirty);
    if (ImGui::Button("Save"))
    {
        SaveMaterials();
    }
    ImGui::SameLine();
    if (ImGui::Button("Revert"))
    {
        LoadMaterials();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Reload textures"))
    {
        ReloadTextures();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("Reads data/textures again: new files, and images changed since (also Ctrl+R).");
    }
    if (m_materialsDirty)
    {
        ImGui::SameLine();
        ImGui::TextColored({1.0f, 0.75f, 0.3f, 1.0f}, "unsaved");
    }
    ImGui::PushTextWrapPos(0.0f);
    if (!m_materialsError.empty())
    {
        ImGui::TextColored({1.0f, 0.45f, 0.4f, 1.0f}, "%s", m_materialsError.c_str());
    }
    ImGui::TextDisabled("data/defs/materials.json. It is part of the game rules: players need the same file.");
    ImGui::PopTextWrapPos();
    if (m_materials.materials.empty())
    {
        if (ImGui::Button("Read the file again"))
        {
            LoadMaterials();
        }
        ImGui::End();
        return;
    }
    ImGui::Separator();

    // The list.
    const float listHeight = ImGui::GetTextLineHeightWithSpacing() *
                             std::min<float>(9.0f, static_cast<float>(m_materials.materials.size()) + 0.5f);
    if (ImGui::BeginChild("##materials", {0.0f, listHeight}, ImGuiChildFlags_Borders))
    {
        for (const auto& [name, m] : m_materials.materials)
        {
            ImGui::PushID(name.c_str());
            ImGui::ColorButton("##c", {m.color.x, m.color.y, m.color.z, 1.0f},
                               ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder,
                               {ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()});
            ImGui::SameLine();
            std::string label = name;
            if (name == m_materials.fallback)
            {
                label += "  (fallback)";
            }
            if (m.Textured())
            {
                label += "  [textures]";
            }
            if (ImGui::Selectable(label.c_str(), name == m_material))
            {
                m_material = name;
            }
            if (const std::size_t uses = MaterialUses(name); uses > 0)
            {
                ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize("000").x);
                ImGui::TextDisabled("%zu", uses);
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("The number on the right: shapes in this map with that material.");
    }

    // Add, duplicate, rename, delete.
    const auto openNamePopup = [&](const char* popup, const std::string& start)
    {
        std::snprintf(m_materialName, sizeof(m_materialName), "%s", start.c_str());
        m_renameInMap = true;
        ImGui::OpenPopup(popup);
    };
    if (ImGui::Button("Add"))
    {
        openNamePopup("Add material", "");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(m_material.empty());
    if (ImGui::Button("Duplicate"))
    {
        openNamePopup("Duplicate material", m_material + "_copy");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(IsBuiltIn(m_material));
    if (ImGui::Button("Rename"))
    {
        openNamePopup("Rename material", m_material);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(m_material == m_materials.fallback);
    if (ImGui::Button("Delete"))
    {
        m_materials.materials.erase(m_material);
        m_material = m_materials.fallback;
        m_materialsDirty = true;
        MaterialsChanged();
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Shapes that name a deleted material look like the fallback. "
                          "ground, target and the fallback can't be deleted.");
    }

    for (const char* popup : {"Add material", "Duplicate material", "Rename material"})
    {
        if (!ImGui::BeginPopup(popup))
        {
            continue;
        }
        const bool rename = popup[0] == 'R';
        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }
        const bool entered =
            ImGui::InputText("Name", m_materialName, sizeof(m_materialName), ImGuiInputTextFlags_EnterReturnsTrue);
        const std::string name = m_materialName;
        const bool taken = m_materials.materials.contains(name) && !(rename && name == m_material);
        const bool ok = ValidMaterialName(name) && !taken;
        if (!ValidMaterialName(name))
        {
            ImGui::TextDisabled("Letters, digits, _ and -");
        }
        else if (taken)
        {
            ImGui::TextDisabled("There is a material called that already");
        }
        const std::size_t uses = rename ? MaterialUses(m_material) : 0;
        if (uses > 0)
        {
            ImGui::Checkbox(std::format("Also rename it on this map's {} shape{}", uses, uses == 1 ? "" : "s").c_str(),
                            &m_renameInMap);
        }
        ImGui::BeginDisabled(!ok);
        if ((ImGui::Button("OK") || entered) && ok)
        {
            if (name != m_material || !rename)
            {
                sim::MapMaterialDef def = popup[0] == 'A' ? sim::MapMaterialDef{} : m_materials.materials[m_material];
                if (popup[0] == 'A')
                {
                    def.grid = 1.0f;
                }
                if (rename)
                {
                    m_materials.materials.erase(m_material);
                    if (m_materials.fallback == m_material)
                    {
                        m_materials.fallback = name;
                    }
                    if (uses > 0 && m_renameInMap)
                    {
                        // One undoable map edit for every shape that used the old name.
                        std::vector<edit::DocEdit> all;
                        std::string error;
                        const edit::DocJson& entities = m_doc.GetJson()["entities"];
                        for (std::size_t i = 0; i < entities.size(); ++i)
                        {
                            const edit::DocJson& e = entities[i];
                            if (!e.is_object() || !e.contains("shape") || !e["shape"].is_object())
                            {
                                continue;
                            }
                            const edit::DocJson& shape = e["shape"];
                            const std::string was = shape.contains("material") && shape["material"].is_string()
                                                        ? shape["material"].get<std::string>()
                                                        : std::string("box");
                            if (was != m_material)
                            {
                                continue;
                            }
                            if (const edit::Edits one =
                                    edit::SetComponentField(m_doc, i, "shape", "material", edit::DocJson(name), &error))
                            {
                                all.insert(all.end(), one->begin(), one->end());
                            }
                        }
                        ApplyEdits("rename a material", all, error);
                    }
                }
                m_materials.materials[name] = def;
                m_material = name;
                m_materialsDirty = true;
                MaterialsChanged();
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel"))
        {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    ImGui::Separator();
    if (ImGui::BeginTable("##fallback", 2, ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
        MaterialRow("Fallback", "What a shape looks like when its material isn't listed.");
        std::string fallback = m_materials.fallback;
        if (NameCombo("##fallback", fallback, MaterialNames(), false))
        {
            m_materials.fallback = fallback;
            m_materialsDirty = true;
            MaterialsChanged();
        }
        ImGui::EndTable();
    }

    // The selected material.
    if (const auto it = m_materials.materials.find(m_material); it != m_materials.materials.end())
    {
        ImGui::SeparatorText(m_material.c_str());
        if (m_material == "ground")
        {
            ImGui::TextDisabled("The ground under the map.");
        }
        else if (m_material == "target")
        {
            ImGui::TextDisabled("Shooting targets (darker as they're damaged).");
        }
        DrawMaterialFields(it->second);
    }
    ImGui::End();
}

void Editor::DrawMaterialFields(sim::MapMaterialDef& m)
{
    bool changed = false;
    if (!ImGui::BeginTable("##material", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp))
    {
        return;
    }
    ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 96.0f);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

    MaterialRow("Colour", "Multiplies the albedo texture; with no textures, it is the colour.");
    changed |= ImGui::ColorEdit3("##color", &m.color.x, ImGuiColorEditFlags_Float);
    MaterialRow("Metallic", "0 not metal, 1 metal. Multiplies the metallic texture.");
    changed |= ImGui::SliderFloat("##metallic", &m.metallic, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    MaterialRow("Roughness", "0 mirror-smooth, 1 fully rough. Multiplies the roughness texture.");
    changed |= ImGui::SliderFloat("##roughness", &m.roughness, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);

    const bool textured = m.Textured();
    ImGui::BeginDisabled(textured);
    MaterialRow("Grid (m)", "Metres between grid lines on a plain colour; 0: none. Not drawn with textures.");
    changed |= ImGui::DragFloat("##grid", &m.grid, 0.05f, 0.0f, 100.0f, m.grid > 0.0f ? "%.2f" : "none",
                                ImGuiSliderFlags_AlwaysClamp);
    ImGui::EndDisabled();

    // Textures: a whole set by prefix ("wall_brick" for wall_brick_albedo...), or each one.
    std::vector<std::string> sets;
    for (const std::string& t : m_textureNames)
    {
        if (t.size() > 7 && t.ends_with("_albedo"))
        {
            sets.push_back(t.substr(0, t.size() - 7));
        }
    }
    MaterialRow("Texture set", "Fills the four textures below from files named <set>_albedo, _normal, _roughness "
                               "and _metallic in data/textures.");
    std::string set;
    for (const std::string& s : sets)
    {
        if (m.albedo == s + "_albedo")
        {
            set = s;
        }
    }
    if (NameCombo("##set", set, sets, true))
    {
        const auto pick = [&](const char* suffix)
        {
            const std::string name = set + suffix;
            return !set.empty() && std::binary_search(m_textureNames.begin(), m_textureNames.end(), name)
                       ? name
                       : std::string();
        };
        m.albedo = pick("_albedo");
        m.normal = pick("_normal");
        m.roughnessMap = pick("_roughness");
        m.metallicMap = pick("_metallic");
        changed = true;
    }
    const std::pair<const char*, std::string*> slots[] = {{"Albedo", &m.albedo},
                                                          {"Normal", &m.normal},
                                                          {"Roughness map", &m.roughnessMap},
                                                          {"Metallic map", &m.metallicMap}};
    for (const auto& [label, value] : slots)
    {
        ImGui::PushID(label);
        MaterialRow(label);
        changed |= NameCombo("##t", *value, m_textureNames, true);
        ImGui::PopID();
    }
    if (m_textureNames.empty())
    {
        MaterialRow("");
        ImGui::TextDisabled("No PNGs in data/textures.");
    }

    ImGui::BeginDisabled(!m.Textured());
    MaterialRow("Mapping", "Tile: the textures repeat in world space, so walls and floors of any size look right.\n"
                           "Face: stretched once across each face of the shape (crates).");
    int mapping = m.faceMapped ? 1 : 0;
    bool picked = ImGui::RadioButton("Tile", &mapping, 0);
    ImGui::SameLine();
    picked |= ImGui::RadioButton("Face", &mapping, 1);
    if (picked)
    {
        m.faceMapped = mapping == 1;
        changed = true;
    }
    ImGui::BeginDisabled(m.faceMapped);
    MaterialRow("Tile (m)", "Metres one repeat of the textures covers.");
    changed |= ImGui::DragFloat("##tile", &m.tile, 0.05f, 0.1f, 100.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::EndTable();

    if (changed)
    {
        m_materialsDirty = true;
        MaterialsChanged();
    }
}

} // namespace tg::editor
