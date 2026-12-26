#pragma once

// A glTF 2.0 model read into memory, before anything reaches the GPU: nodes,
// their meshes (positions, normals, UVs and tangents) and the metallic-
// roughness materials with their images decoded to RGBA. render/Model uploads
// it; tests read it without a GPU.
//
// Images: PNG, embedded in the .glb or (for files on disk) beside it. Any
// other kind, or one that won't decode, is dropped with a warning and the
// material falls back to its factors.

#include "render/Renderer.h"

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tg::render {

struct ImageData {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba; // width * height * 4, rows top to bottom
};

// PNG bytes -> RGBA. False (with why) if it isn't a PNG or won't decode.
bool decodePng(const std::uint8_t* bytes, std::size_t size, ImageData& out, std::string* why);

// glTF's metallic-roughness material. Image indices are into ModelData::images
// (-1: none). Colour factors are linear, as glTF defines them.
struct MaterialData {
    std::string name;
    glm::vec4 baseColor{1.0f};
    float metallic = 1.0f;
    float roughness = 1.0f;
    glm::vec3 emissive{0.0f};
    float normalScale = 1.0f;
    float occlusionStrength = 1.0f;
    int baseColorImage = -1;
    int metallicRoughnessImage = -1; // G roughness, B metallic
    int normalImage = -1;
    int occlusionImage = -1; // R
    int emissiveImage = -1;
};

struct PrimitiveData {
    MeshData mesh;
    int material = -1; // into ModelData::materials; -1: glTF's default material
};

struct NodeData {
    std::string name;
    int parent = -1;
    glm::mat4 local{1.0f};
    std::vector<PrimitiveData> primitives; // none for collider nodes (col_*)
};

struct ModelData {
    std::vector<NodeData> nodes;
    std::vector<MaterialData> materials;
    std::vector<ImageData> images;
    std::vector<std::string> warnings; // images dropped, and why
};

std::optional<ModelData> readModel(const std::filesystem::path& file, std::string* error);
// A .glb in memory (downloaded content): it must carry its own buffers and
// images, so no file is ever read on its behalf. `label` names it in errors.
std::optional<ModelData> readModel(std::span<const std::uint8_t> glb, const std::string& label, std::string* error);

} // namespace tg::render
