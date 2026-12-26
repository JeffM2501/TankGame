#pragma once

// Drawing a map's pieces the same way in the game and the editor: how each
// material looks (defs/materials.json), team colours, and a mesh per
// collision shape kind.

#include "render/Renderer.h"
#include "sim/Collision.h"
#include "sim/MapMaterials.h"

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace tg::render
{

// How a map material is drawn: Renderer::DrawMesh's arguments for it.
struct ShapeLook
{
    glm::vec4 color{1.0f};             // display colour
    Material shading = Material::GRID; // Grid, Lit (textures across each face) or Tiled
    float cell = 1.0f;                 // grid cell or tile size (m)
    MaterialId surface = DEFAULT_MATERIAL;
};

// The looks of a set of map materials, their textures uploaded.
class MapLooks
{
public:
    // Builds each material's look, loading its textures from dataDir/textures.
    // A texture that won't load is left out; `warnings` says which. Again
    // (the editor, as materials are edited): textures already uploaded and
    // each name's renderer material are reused.
    void Create(Renderer& renderer, const sim::MapMaterials& materials, const std::filesystem::path& dataDir,
                std::vector<std::string>* warnings = nullptr);
    // Forgets the uploaded textures, so the next create reads the files again.
    void ReloadTextures()
    {
        m_textures.clear();
    }
    // The material's look, or the fallback's ("ground" and "target" are materials too).
    [[nodiscard]] const ShapeLook& Look(const std::string& material) const;

private:
    std::map<std::string, ShapeLook> m_looks;
    std::string m_fallback;
    std::map<std::string, TextureId> m_textures;    // by "kind:name"; INVALID_TEXTURE: it didn't load
    std::map<std::string, MaterialId> m_surfaces;   // each material name's renderer material
    ShapeLook m_plain{{0.66f, 0.55f, 0.40f, 1.0f}}; // before create
};
// Team colours in sim::TeamName order (red, blue, green, yellow); grey for anything else.
glm::vec3 TeamColor(int team);
// The unit cube (or wedge, or cylinder) stretched onto a box.
glm::mat4 BoxMatrix(const sim::CollisionBox& box);

// One mesh per collision shape kind.
struct ShapeMeshes
{
    MeshId cube = INVALID_MESH;
    MeshId wedge = INVALID_MESH;
    MeshId cylinder = INVALID_MESH;

    void Create(Renderer& renderer);
    [[nodiscard]] MeshId ForKind(sim::ShapeKind kind) const;
};

// Draws a shape as the game draws map solids, in its material's look; `tint`
// multiplies its colour (alpha < 1 draws it see-through).
void DrawShape(Renderer& renderer, const ShapeMeshes& meshes, const sim::CollisionShape& shape, const ShapeLook& look,
               const glm::vec4& tint = glm::vec4(1.0f));
// Draws a shape in a flat, unlit colour (markers, volumes, colliders).
void DrawShape(Renderer& renderer, const ShapeMeshes& meshes, const sim::CollisionShape& shape, const glm::vec4& color);

} // namespace tg::render
