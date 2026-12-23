#pragma once

// Drawing a map's pieces the same way in the game and the editor: material
// and team colours, and a mesh per collision shape kind.

#include "render/Renderer.h"
#include "sim/Collision.h"

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <string>

namespace tg::render {

// A map material's colour ("wall", "metal", "hazard", "target"; anything else is crate brown).
glm::vec4 materialColor(const std::string& material);
// Team colours in sim::teamName order (red, blue, green, yellow); grey for anything else.
glm::vec3 teamColor(int team);
// The unit cube (or wedge, or cylinder) stretched onto a box.
glm::mat4 boxMatrix(const sim::CollisionBox& box);

// One mesh per collision shape kind.
struct ShapeMeshes {
    MeshId cube = kInvalidMesh;
    MeshId wedge = kInvalidMesh;
    MeshId cylinder = kInvalidMesh;

    void create(Renderer& renderer);
    [[nodiscard]] MeshId forKind(sim::ShapeKind kind) const;
};

// Draws a shape as the game draws map solids (the grid material, finer on
// anything but walls), or in a flat colour if `grid` is false.
void drawShape(Renderer& renderer, const ShapeMeshes& meshes, const sim::CollisionShape& shape, const glm::vec4& color,
               const std::string& material, bool grid = true);

} // namespace tg::render
