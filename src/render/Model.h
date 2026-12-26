#pragma once

// glTF 2.0 models (read by render/ModelData) uploaded as renderer meshes,
// materials and textures. A model is a node hierarchy; each node can carry
// several meshes (one per glTF primitive) with their own material. Callers
// articulate named nodes (turret, barrel) by passing extra local transforms
// when drawing.

#include "render/Renderer.h"

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tg::render
{

struct ModelPart
{
    MeshId mesh = INVALID_MESH;
    MaterialId material = DEFAULT_MATERIAL;
};

struct ModelNode
{
    std::string name;
    int parent = -1;
    glm::mat4 local{1.0f};
    std::vector<ModelPart> parts;
};

struct Model
{
    std::vector<ModelNode> nodes;

    // Index of the first node with this name, or -1.
    [[nodiscard]] int FindNode(const std::string& name) const;
    // A node's transform at rest, in the model's space (its parents' applied).
    [[nodiscard]] glm::mat4 RestTransform(int node) const;
};

struct NodePose
{
    int node = -1;
    glm::mat4 transform{1.0f}; // applied after the node's own local transform
    bool hidden = false;       // the node's own meshes aren't drawn (its children still are)
    glm::vec2 uvOffset{0.0f};  // added to the node's own meshes' texture coordinates
};

std::optional<Model> LoadModel(Renderer& renderer, const std::filesystem::path& file, std::string* error);
// A .glb in memory (downloaded content): it must carry its own buffers and
// images, so no file is ever read on its behalf. `label` names it in errors.
std::optional<Model> LoadModel(Renderer& renderer, std::span<const std::uint8_t> glb, const std::string& label,
                               std::string* error);

// `tint` is a display colour multiplying every material's base colour; with
// teamMask > 0 its rgb is a team colour instead (Renderer::DrawMesh).
void DrawModel(Renderer& renderer, const Model& model, const glm::mat4& root, std::span<const NodePose> poses = {},
               const glm::vec4& tint = glm::vec4(1.0f), float teamMask = 0.0f);

} // namespace tg::render
