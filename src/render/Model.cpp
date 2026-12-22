#include <cgltf.h> // implemented in sim/ModelCollision.cpp

#include "render/Model.h"

#include "sim/ModelCollision.h"

#include <glm/gtc/type_ptr.hpp>

#include <functional>
#include <memory>

namespace tg::render {

int Model::findNode(const std::string& name) const
{
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].name == name)
            return static_cast<int>(i);
    return -1;
}

namespace {

const cgltf_accessor* findAttribute(const cgltf_primitive& prim, cgltf_attribute_type type)
{
    for (cgltf_size i = 0; i < prim.attributes_count; ++i)
        if (prim.attributes[i].type == type)
            return prim.attributes[i].data;
    return nullptr;
}

bool readPrimitive(const cgltf_primitive& prim, MeshData& out, std::string* error)
{
    if (prim.type != cgltf_primitive_type_triangles) {
        *error = "only triangle primitives are supported";
        return false;
    }
    const cgltf_accessor* positions = findAttribute(prim, cgltf_attribute_type_position);
    const cgltf_accessor* normals = findAttribute(prim, cgltf_attribute_type_normal);
    if (!positions || !normals) {
        *error = "primitive needs POSITION and NORMAL";
        return false;
    }
    out.vertices.resize(positions->count);
    for (cgltf_size i = 0; i < positions->count; ++i) {
        cgltf_accessor_read_float(positions, i, &out.vertices[i].position.x, 3);
        cgltf_accessor_read_float(normals, i, &out.vertices[i].normal.x, 3);
    }
    if (prim.indices) {
        out.indices.resize(prim.indices->count);
        for (cgltf_size i = 0; i < prim.indices->count; ++i)
            out.indices[i] = static_cast<std::uint32_t>(cgltf_accessor_read_index(prim.indices, i));
    } else {
        out.indices.resize(positions->count);
        for (cgltf_size i = 0; i < positions->count; ++i)
            out.indices[i] = static_cast<std::uint32_t>(i);
    }
    return true;
}

std::optional<Model> build(Renderer& renderer, const cgltf_data* data, const std::string& path, std::string* error)
{
    Model model;
    model.nodes.resize(data->nodes_count);
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        const cgltf_node& src = data->nodes[i];
        ModelNode& node = model.nodes[i];
        node.name = src.name ? src.name : "";
        node.parent = src.parent ? static_cast<int>(src.parent - data->nodes) : -1;
        float local[16];
        cgltf_node_transform_local(&src, local);
        node.local = glm::make_mat4(local);
        if (!src.mesh || sim::isColliderNodeName(node.name))
            continue; // colliders are for the simulation, not drawn
        for (cgltf_size p = 0; p < src.mesh->primitives_count; ++p) {
            const cgltf_primitive& prim = src.mesh->primitives[p];
            MeshData mesh;
            if (!readPrimitive(prim, mesh, error)) {
                *error = path + ": node '" + node.name + "': " + *error;
                return std::nullopt;
            }
            ModelPart part;
            part.mesh = renderer.createMesh(mesh);
            if (prim.material && prim.material->has_pbr_metallic_roughness)
                part.color = glm::make_vec4(prim.material->pbr_metallic_roughness.base_color_factor);
            node.parts.push_back(part);
        }
    }
    return model;
}

} // namespace

std::optional<Model> loadModel(Renderer& renderer, const std::filesystem::path& file, std::string* error)
{
    const std::string path = file.string();
    cgltf_options options{};
    cgltf_data* data = nullptr;
    if (cgltf_parse_file(&options, path.c_str(), &data) != cgltf_result_success) {
        *error = "cannot parse " + path;
        return std::nullopt;
    }
    // Ensures `data` is freed on every return path.
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> guard(data, &cgltf_free);
    if (cgltf_load_buffers(&options, data, path.c_str()) != cgltf_result_success ||
        cgltf_validate(data) != cgltf_result_success) {
        *error = "invalid glTF buffers in " + path;
        return std::nullopt;
    }
    return build(renderer, data, path, error);
}

std::optional<Model> loadModel(Renderer& renderer, std::span<const std::uint8_t> glb, const std::string& label,
                               std::string* error)
{
    cgltf_options options{};
    options.type = cgltf_file_type_glb;
    cgltf_data* data = nullptr;
    if (cgltf_parse(&options, glb.data(), glb.size(), &data) != cgltf_result_success) {
        *error = "cannot parse " + label;
        return std::nullopt;
    }
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> guard(data, &cgltf_free);
    for (cgltf_size i = 0; i < data->buffers_count; ++i)
        if (data->buffers[i].uri != nullptr) {
            *error = label + ": refers to an outside buffer";
            return std::nullopt;
        }
    if (cgltf_load_buffers(&options, data, nullptr) != cgltf_result_success ||
        cgltf_validate(data) != cgltf_result_success) {
        *error = "invalid glTF buffers in " + label;
        return std::nullopt;
    }
    return build(renderer, data, label, error);
}

void drawModel(Renderer& renderer, const Model& model, const glm::mat4& root, std::span<const NodePose> poses,
               const glm::vec4& tint)
{
    std::vector<glm::mat4> world(model.nodes.size());
    std::vector<bool> done(model.nodes.size(), false);

    std::function<const glm::mat4&(int)> resolve = [&](int i) -> const glm::mat4& {
        if (!done[i]) {
            glm::mat4 local = model.nodes[i].local;
            for (const NodePose& pose : poses)
                if (pose.node == i)
                    local = local * pose.transform;
            const int parent = model.nodes[i].parent;
            world[i] = (parent >= 0 ? resolve(parent) : root) * local;
            done[i] = true;
        }
        return world[i];
    };

    for (std::size_t i = 0; i < model.nodes.size(); ++i) {
        const glm::mat4& m = resolve(static_cast<int>(i));
        for (const ModelPart& part : model.nodes[i].parts)
            renderer.drawMesh(part.mesh, m, part.color * tint);
    }
}

} // namespace tg::render
