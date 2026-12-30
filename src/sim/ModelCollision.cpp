#include "sim/ModelCollision.h"

#include "core/DataFiles.h"
#include "sim/ModelSetup.h"

// The one cgltf implementation in the build: the simulation reads colliders
// and the renderer (linked with sim) reads meshes through the same library.
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec3.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <memory>

namespace tg::sim
{

namespace
{

bool Fail(std::string* error, const std::string& message)
{
    if (error)
    {
        *error = message;
    }
    return false;
}

// Exporters write floats with a little noise (0.49999997, 89.99999 degrees);
// rounding to 1/perUnit keeps authored values exact (1.6 is the float nearest
// 1.6) and the same on every platform.
float RoundTo(float value, float perUnit)
{
    return std::round(value * perUnit) / perUnit;
}

bool StartsWith(std::string_view s, std::string_view prefix)
{
    return s.substr(0, prefix.size()) == prefix;
}

} // namespace

bool IsColliderNodeName(std::string_view name)
{
    return StartsWith(name, "col_");
}

std::optional<std::vector<PlacedShape>> ParseModelColliders(const void* data, std::size_t size, std::string* error)
{
    cgltf_options options{};
    cgltf_data* gltf = nullptr;
    if (cgltf_parse(&options, data, size, &gltf) != cgltf_result_success)
    {
        Fail(error, "not a glTF model");
        return std::nullopt;
    }
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> guard(gltf, &cgltf_free);

    std::vector<PlacedShape> colliders;
    for (cgltf_size i = 0; i < gltf->nodes_count; ++i)
    {
        const cgltf_node& node = gltf->nodes[i];
        const std::string name = node.name ? node.name : "";
        if (!IsColliderNodeName(name))
        {
            continue;
        }
        const std::string label = "collider '" + name + "'";
        ShapeComponent shape;
        if (StartsWith(name, "col_box"))
        {
            shape.type = ShapeType::BOX;
        }
        else if (StartsWith(name, "col_ramp"))
        {
            shape.type = ShapeType::RAMP;
        }
        else if (StartsWith(name, "col_cyl"))
        {
            shape.type = ShapeType::CYLINDER;
        }
        else
        {
            Fail(error, label + ": unknown kind (col_box, col_ramp or col_cyl)");
            return std::nullopt;
        }
        if (colliders.size() >= MAX_MODEL_COLLIDERS)
        {
            Fail(error, "more than " + std::to_string(MAX_MODEL_COLLIDERS) + " colliders");
            return std::nullopt;
        }

        float m[16];
        cgltf_node_transform_world(&node, m); // column-major, in the model's space
        const glm::vec3 ax{m[0], m[1], m[2]}, ay{m[4], m[5], m[6]}, az{m[8], m[9], m[10]};
        const glm::vec3 size3{glm::length(ax), glm::length(ay), glm::length(az)};
        if (size3.x < 1e-4f || size3.y < 1e-4f || size3.z < 1e-4f)
        {
            Fail(error, label + ": zero scale");
            return std::nullopt;
        }
        const glm::vec3 x = ax / size3.x, y = ay / size3.y, z = az / size3.z;
        // Upright, unsheared, not mirrored: x = (c, 0, -s), y = (0, 1, 0), z = (s, 0, c).
        constexpr float TOLERANCE = 1e-3f;
        if (std::abs(x.y) > TOLERANCE || std::abs(y.y - 1.0f) > TOLERANCE || std::abs(z.x + x.z) > TOLERANCE ||
            std::abs(z.z - x.x) > TOLERANCE)
        {
            Fail(error, label + ": may only turn about the vertical axis (and scale without mirroring)");
            return std::nullopt;
        }
        if (shape.type == ShapeType::CYLINDER && std::abs(size3.x - size3.z) > TOLERANCE * std::max(size3.x, 1.0f))
        {
            Fail(error, label + ": a cylinder's X and Z scales must match");
            return std::nullopt;
        }

        constexpr float PER_METRE = 10000.0f; // 0.1 mm
        shape.size = {RoundTo(size3.x, PER_METRE), RoundTo(size3.y, PER_METRE), RoundTo(size3.z, PER_METRE)};
        if (shape.type == ShapeType::CYLINDER)
        {
            shape.size.z = shape.size.x;
        }
        PlacedShape placed;
        placed.shape = shape;
        // Position is the bottom centre; the node's origin is the primitive's centre.
        placed.transform.position = {RoundTo(m[12], PER_METRE), RoundTo(m[13] - 0.5f * size3.y, PER_METRE),
                                     RoundTo(m[14], PER_METRE)};
        float yaw = RoundTo(glm::degrees(std::atan2(-x.z, x.x)), 1000.0f); // 0.001 degrees
        if (yaw <= -180.0f)
        {
            yaw += 360.0f;
        }
        placed.transform.yawDegrees = yaw == 0.0f ? 0.0f : yaw; // no -0
        colliders.push_back(std::move(placed));
    }
    return colliders;
}

std::optional<std::vector<PlacedShape>> LoadModelColliders(const std::filesystem::path& file, std::string* error)
{
    auto setup = LoadModelSetup(file, error);
    if (!setup)
    {
        return std::nullopt;
    }
    if (setup->colliders)
    {
        return std::move(*setup->colliders);
    }
    NeedDataFile(file);
    std::ifstream in(file, std::ios::binary);
    if (!in)
    {
        Fail(error, "cannot open " + file.generic_string());
        return std::nullopt;
    }
    const std::vector<char> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    auto colliders = ParseModelColliders(bytes.data(), bytes.size(), error);
    if (!colliders && error)
    {
        *error = file.filename().string() + ": " + *error;
    }
    return colliders;
}

} // namespace tg::sim
