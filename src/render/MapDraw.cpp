#include "render/MapDraw.h"

#include <glm/ext/matrix_transform.hpp>

namespace tg::render {

glm::vec4 materialColor(const std::string& material)
{
    if (material == "wall")
        return {0.58f, 0.58f, 0.62f, 1.0f};
    if (material == "target")
        return {0.80f, 0.24f, 0.18f, 1.0f};
    if (material == "metal") // doors and moving parts
        return {0.40f, 0.46f, 0.53f, 1.0f};
    if (material == "hazard") // lift pads
        return {0.85f, 0.66f, 0.14f, 1.0f};
    return {0.66f, 0.55f, 0.40f, 1.0f};
}

glm::vec3 teamColor(int team)
{
    switch (team) {
    case 0:
        return {0.92f, 0.33f, 0.26f};
    case 1:
        return {0.30f, 0.56f, 0.95f};
    case 2:
        return {0.36f, 0.80f, 0.38f};
    case 3:
        return {0.95f, 0.80f, 0.26f};
    default:
        return {0.85f, 0.85f, 0.85f};
    }
}

glm::mat4 boxMatrix(const sim::CollisionBox& box)
{
    glm::mat4 m = glm::translate(glm::mat4(1.0f), box.center());
    m = glm::rotate(m, box.yaw, glm::vec3(0, 1, 0));
    return glm::scale(m, box.half * 2.0f);
}

void ShapeMeshes::create(Renderer& renderer)
{
    cube = renderer.createMesh(makeCube());
    wedge = renderer.createMesh(makeWedge());
    cylinder = renderer.createMesh(makeCylinder());
}

MeshId ShapeMeshes::forKind(sim::ShapeKind kind) const
{
    return kind == sim::ShapeKind::Ramp ? wedge : kind == sim::ShapeKind::Cylinder ? cylinder : cube;
}

void drawShape(Renderer& renderer, const ShapeMeshes& meshes, const sim::CollisionShape& shape, const glm::vec4& color,
               const std::string& material, bool grid)
{
    renderer.drawMesh(meshes.forKind(shape.kind), boxMatrix(shape.bounds()), color,
                      grid ? Material::Grid : Material::Unlit, material == "wall" ? 2.0f : 1.0f);
}

} // namespace tg::render
