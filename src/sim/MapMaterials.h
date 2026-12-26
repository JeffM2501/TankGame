#pragma once

// How map shapes look (defs/materials.json): each material a shape can name
// ("wall", "box", ...), and the special ones: "ground" for the ground and
// "target" for shooting targets. A shape whose material isn't listed takes
// the fallback's look. Materials only change how things are drawn.
//
// A material is a colour, with a grid of lines every `grid` metres (0: none),
// or textures from data/textures (PNG, named without ".png"). Textures either
// repeat every `tile` metres across the shape in world space ("tile"), or
// stretch once across each face ("face").

#include "core/Json.h"

#include <glm/vec3.hpp>

#include <filesystem>
#include <map>
#include <string>

namespace tg::sim {

struct MapMaterialDef {
    glm::vec3 color{1.0f}; // display (sRGB) colour; multiplies the albedo texture
    float grid = 0.0f;     // metres between grid lines; 0: none (ignored with textures)
    float metallic = 0.0f; // multiply the metallic and roughness textures
    float roughness = 1.0f;
    // Texture names under data/textures, without ".png"; empty: none.
    std::string albedo, normal, roughnessMap, metallicMap;
    bool faceMapped = false; // textures stretch across each face, not tiled in world space
    float tile = 2.0f;       // metres one repeat of a tiled texture covers

    [[nodiscard]] bool textured() const
    {
        return !albedo.empty() || !normal.empty() || !roughnessMap.empty() || !metallicMap.empty();
    }
};

struct MapMaterials {
    std::map<std::string, MapMaterialDef> materials; // includes "ground" and "target"
    std::string fallback;                            // what unknown names look like

    // The material by name, or the fallback's.
    [[nodiscard]] const MapMaterialDef& find(const std::string& name) const;
};

// Reads defs/materials.json's contents; textures must exist under
// dataDir/textures. Throws std::runtime_error, with `current` saying where.
MapMaterials parseMapMaterials(const Json& json, const std::filesystem::path& dataDir, std::string& current);

// defs/materials.json's text for these materials: a comment explaining the
// fields, then each material with only the fields that differ from the defaults.
std::string writeMapMaterials(const MapMaterials& materials);

} // namespace tg::sim
