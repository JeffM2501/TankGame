#include "edit/ModelInfo.h"

#include "sim/ModelCollision.h"

#include <cgltf.h>

#include <glm/mat4x4.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <fstream>
#include <iterator>
#include <memory>

namespace tg::edit
{

std::optional<ModelInfo> LoadModelInfo(const std::filesystem::path& file, std::string* error)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
    {
        if (error)
        {
            *error = "cannot open " + file.string();
        }
        return std::nullopt;
    }
    const std::vector<char> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    cgltf_options options{};
    cgltf_data* gltf = nullptr;
    if (cgltf_parse(&options, bytes.data(), bytes.size(), &gltf) != cgltf_result_success)
    {
        if (error)
        {
            *error = file.filename().string() + ": not a glTF model";
        }
        return std::nullopt;
    }
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> guard(gltf, &cgltf_free);

    ModelInfo info;
    info.nodes.resize(gltf->nodes_count);
    for (cgltf_size i = 0; i < gltf->nodes_count; ++i)
    {
        const cgltf_node& node = gltf->nodes[i];
        ModelNodeInfo& n = info.nodes[i];
        n.name = node.name ? node.name : "(node " + std::to_string(i) + ")";
        n.parent = node.parent ? static_cast<int>(node.parent - gltf->nodes) : -1;
        for (cgltf_size c = 0; c < node.children_count; ++c)
        {
            n.children.push_back(static_cast<int>(node.children[c] - gltf->nodes));
        }
        n.collider = sim::IsColliderNodeName(node.name ? node.name : "");
        if (n.parent < 0)
        {
            info.roots.push_back(static_cast<int>(i));
        }
        if (!node.mesh)
        {
            continue;
        }
        n.mesh = node.mesh->name ? node.mesh->name : "";
        n.primitives = static_cast<int>(node.mesh->primitives_count);
        if (n.collider)
        {
            continue;
        }
        // Bounds: each primitive's position min/max (glTF requires them), through the node's transform.
        float world[16];
        cgltf_node_transform_world(&node, world);
        const glm::mat4 m = glm::make_mat4(world);
        for (cgltf_size p = 0; p < node.mesh->primitives_count; ++p)
        {
            const cgltf_primitive& prim = node.mesh->primitives[p];
            if (prim.indices)
            {
                info.triangles += prim.indices->count / 3;
            }
            for (cgltf_size a = 0; a < prim.attributes_count; ++a)
            {
                const cgltf_accessor* acc = prim.attributes[a].data;
                if (prim.attributes[a].type != cgltf_attribute_type_position || !acc || !acc->has_min || !acc->has_max)
                {
                    continue;
                }
                if (!prim.indices)
                {
                    info.triangles += acc->count / 3;
                }
                for (int corner = 0; corner < 8; ++corner)
                {
                    const glm::vec3 local{(corner & 1) ? acc->max[0] : acc->min[0],
                                          (corner & 2) ? acc->max[1] : acc->min[1],
                                          (corner & 4) ? acc->max[2] : acc->min[2]};
                    const glm::vec3 w = glm::vec3(m * glm::vec4(local, 1.0f));
                    info.boundsMin = info.hasBounds ? glm::min(info.boundsMin, w) : w;
                    info.boundsMax = info.hasBounds ? glm::max(info.boundsMax, w) : w;
                    info.hasBounds = true;
                }
            }
        }
    }
    for (cgltf_size i = 0; i < gltf->materials_count; ++i)
    {
        const cgltf_material& mat = gltf->materials[i];
        ModelMaterialInfo m;
        m.name = mat.name ? mat.name : "(material " + std::to_string(i) + ")";
        if (mat.has_pbr_metallic_roughness)
        {
            m.color = glm::make_vec4(mat.pbr_metallic_roughness.base_color_factor);
        }
        info.materials.push_back(std::move(m));
    }
    std::string why;
    if (auto colliders = sim::ParseModelColliders(bytes.data(), bytes.size(), &why))
    {
        info.nodeColliders = std::move(*colliders);
    }
    else
    {
        info.nodeColliderError = why;
    }
    return info;
}

} // namespace tg::edit
