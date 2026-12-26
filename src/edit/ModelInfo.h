#pragma once

// What the model inspector shows about a .glb: its node tree, materials and
// bounds, and the colliders its own nodes carry.

#include "sim/Map.h"

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace tg::edit
{

struct ModelNodeInfo
{
    std::string name;
    int parent = -1;
    std::vector<int> children;
    std::string mesh;      // the mesh's name, if it has one
    int primitives = 0;    // drawn parts
    bool collider = false; // a col_ node (never drawn)
};

struct ModelMaterialInfo
{
    std::string name;
    glm::vec4 color{1.0f}; // base colour
};

struct ModelInfo
{
    std::vector<ModelNodeInfo> nodes;
    std::vector<int> roots;
    std::vector<ModelMaterialInfo> materials;
    glm::vec3 boundsMin{0.0f}, boundsMax{0.0f}; // of what is drawn, in the model's space
    bool hasBounds = false;
    std::size_t triangles = 0;
    // The colliders the .glb's col_ nodes make, or why they don't load.
    std::vector<sim::PlacedShape> nodeColliders;
    std::string nodeColliderError;
};

std::optional<ModelInfo> LoadModelInfo(const std::filesystem::path& file, std::string* error = nullptr);

} // namespace tg::edit
