#include "render/ModelData.h"

#include "render/SdlHandles.h"
#include "sim/ModelCollision.h"

#include <SDL3/SDL.h>
#include <cgltf.h> // implemented in sim/ModelCollision.cpp

#include <glm/geometric.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>

namespace tg::render
{

namespace
{

const cgltf_accessor* FindAttribute(const cgltf_primitive& prim, cgltf_attribute_type type, int index = 0)
{
    for (cgltf_size i = 0; i < prim.attributes_count; ++i)
    {
        if (prim.attributes[i].type == type && prim.attributes[i].index == index)
        {
            return prim.attributes[i].data;
        }
    }
    return nullptr;
}

bool ReadPrimitive(const cgltf_primitive& prim, MeshData& out, std::string* error)
{
    if (prim.type != cgltf_primitive_type_triangles)
    {
        *error = "only triangle primitives are supported";
        return false;
    }
    const cgltf_accessor* positions = FindAttribute(prim, cgltf_attribute_type_position);
    const cgltf_accessor* normals = FindAttribute(prim, cgltf_attribute_type_normal);
    if (!positions || !normals)
    {
        *error = "primitive needs POSITION and NORMAL";
        return false;
    }
    const cgltf_accessor* uvs = FindAttribute(prim, cgltf_attribute_type_texcoord);
    const cgltf_accessor* tangents = FindAttribute(prim, cgltf_attribute_type_tangent);
    out.vertices.resize(positions->count);
    for (cgltf_size i = 0; i < positions->count; ++i)
    {
        Vertex& v = out.vertices[i];
        cgltf_accessor_read_float(positions, i, &v.position.x, 3);
        cgltf_accessor_read_float(normals, i, &v.normal.x, 3);
        if (uvs && i < uvs->count)
        {
            cgltf_accessor_read_float(uvs, i, &v.uv.x, 2);
        }
        if (tangents && i < tangents->count)
        {
            cgltf_accessor_read_float(tangents, i, &v.tangent.x, 4);
        }
    }
    if (prim.indices)
    {
        out.indices.resize(prim.indices->count);
        for (cgltf_size i = 0; i < prim.indices->count; ++i)
        {
            out.indices[i] = static_cast<std::uint32_t>(cgltf_accessor_read_index(prim.indices, i));
        }
    }
    else
    {
        out.indices.resize(positions->count);
        for (cgltf_size i = 0; i < positions->count; ++i)
        {
            out.indices[i] = static_cast<std::uint32_t>(i);
        }
    }
    for (const std::uint32_t i : out.indices)
    {
        if (i >= out.vertices.size())
        {
            *error = "an index is out of range";
            return false;
        }
    }
    if (uvs && !tangents)
    {
        GenerateTangents(out);
    }
    return true;
}

} // namespace

bool DecodePng(const std::uint8_t* bytes, std::size_t size, ImageData& out, std::string* why)
{
#ifdef __EMSCRIPTEN__
    // The web package's pictures are JPEGs where those are smaller (tools/package.py), which this newer SDL reads.
    const SurfaceHandle loaded(SDL_LoadSurface_IO(SDL_IOFromConstMem(bytes, size), true));
#else
    static constexpr std::uint8_t SIGNATURE[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (size < sizeof(SIGNATURE) || std::memcmp(bytes, SIGNATURE, sizeof(SIGNATURE)) != 0)
    {
        *why = "not a PNG (only PNG images are supported)";
        return false;
    }
    const SurfaceHandle loaded(SDL_LoadPNG_IO(SDL_IOFromConstMem(bytes, size), true));
#endif
    if (!loaded)
    {
        *why = std::string("cannot decode: ") + SDL_GetError();
        return false;
    }
    const SurfaceHandle rgba(SDL_ConvertSurface(loaded.get(), SDL_PIXELFORMAT_RGBA32));
    if (!rgba)
    {
        *why = std::string("cannot convert: ") + SDL_GetError();
        return false;
    }
    out.width = rgba->w;
    out.height = rgba->h;
    out.rgba.resize(static_cast<std::size_t>(rgba->w) * static_cast<std::size_t>(rgba->h) * 4);
    const std::size_t row = static_cast<std::size_t>(rgba->w) * 4;
    for (int y = 0; y < rgba->h; ++y)
    {
        std::memcpy(out.rgba.data() + static_cast<std::size_t>(y) * row,
                    static_cast<const std::uint8_t*>(rgba->pixels) + static_cast<std::size_t>(y) * rgba->pitch, row);
    }
    return true;
}

namespace
{

// `dir`: where outside image files are found; empty (downloaded content) refuses them.
void ReadImages(const cgltf_data* data, const std::filesystem::path& dir, bool allowFiles, ModelData& model)
{
    model.images.resize(data->images_count);
    for (cgltf_size i = 0; i < data->images_count; ++i)
    {
        const cgltf_image& image = data->images[i];
        const std::string name =
            "image " + std::to_string(i) + (image.name ? " '" + std::string(image.name) + "'" : "");
        std::string why;
        bool ok = false;
        if (image.buffer_view)
        {
            const auto* bytes = static_cast<const std::uint8_t*>(cgltf_buffer_view_data(image.buffer_view));
            ok = bytes && DecodePng(bytes, image.buffer_view->size, model.images[i], &why);
            if (!bytes)
            {
                why = "its buffer is missing";
            }
        }
        else if (image.uri && std::strncmp(image.uri, "data:", 5) == 0)
        {
            why = "data URIs are not supported (embed it in a .glb)";
        }
        else if (image.uri && allowFiles)
        {
            std::ifstream in(dir / image.uri, std::ios::binary);
            if (!in)
            {
                why = std::string("cannot read ") + image.uri;
            }
            else
            {
                const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
                ok = DecodePng(bytes.data(), bytes.size(), model.images[i], &why);
            }
        }
        else
        {
            why = image.uri ? "refers to an outside file" : "has no data";
        }
        if (!ok)
        {
            model.images[i] = {};
            model.warnings.push_back(name + ": " + why + "; its material uses its factors");
        }
    }
}

// The image a texture slot uses, if it decoded and uses the first UV set.
int ImageOf(const cgltf_data* data, const cgltf_texture_view& view, const ModelData& model, const std::string& material,
            std::vector<std::string>& warnings)
{
    if (!view.texture || !view.texture->image)
    {
        return -1;
    }
    const auto index = static_cast<int>(view.texture->image - data->images);
    if (view.texcoord != 0)
    {
        warnings.push_back("material '" + material + "': a texture uses UV set " + std::to_string(view.texcoord) +
                           " (only the first is supported)");
        return -1;
    }
    return model.images[static_cast<std::size_t>(index)].rgba.empty() ? -1 : index;
}

void ReadMaterials(const cgltf_data* data, ModelData& model)
{
    model.materials.resize(data->materials_count);
    for (cgltf_size i = 0; i < data->materials_count; ++i)
    {
        const cgltf_material& src = data->materials[i];
        MaterialData& m = model.materials[i];
        m.name = src.name ? src.name : "material " + std::to_string(i);
        if (src.has_pbr_metallic_roughness)
        {
            const cgltf_pbr_metallic_roughness& pbr = src.pbr_metallic_roughness;
            m.baseColor = glm::make_vec4(pbr.base_color_factor);
            m.metallic = pbr.metallic_factor;
            m.roughness = pbr.roughness_factor;
            m.baseColorImage = ImageOf(data, pbr.base_color_texture, model, m.name, model.warnings);
            m.metallicRoughnessImage = ImageOf(data, pbr.metallic_roughness_texture, model, m.name, model.warnings);
        }
        m.emissive = glm::make_vec3(src.emissive_factor);
        if (src.has_emissive_strength)
        {
            m.emissive *= src.emissive_strength.emissive_strength;
        }
        m.normalImage = ImageOf(data, src.normal_texture, model, m.name, model.warnings);
        m.normalScale = src.normal_texture.scale;
        m.occlusionImage = ImageOf(data, src.occlusion_texture, model, m.name, model.warnings);
        m.occlusionStrength = src.occlusion_texture.texture ? src.occlusion_texture.scale : 1.0f;
        m.emissiveImage = ImageOf(data, src.emissive_texture, model, m.name, model.warnings);
    }
}

std::optional<ModelData> Build(const cgltf_data* data, const std::string& path, const std::filesystem::path& dir,
                               bool allowFiles, std::string* error)
{
    ModelData model;
    ReadImages(data, dir, allowFiles, model);
    ReadMaterials(data, model);
    model.nodes.resize(data->nodes_count);
    for (cgltf_size i = 0; i < data->nodes_count; ++i)
    {
        const cgltf_node& src = data->nodes[i];
        NodeData& node = model.nodes[i];
        node.name = src.name ? src.name : "";
        node.parent = src.parent ? static_cast<int>(src.parent - data->nodes) : -1;
        float local[16];
        cgltf_node_transform_local(&src, local);
        node.local = glm::make_mat4(local);
        if (!src.mesh || sim::IsColliderNodeName(node.name))
        {
            continue; // colliders are for the simulation, not drawn
        }
        for (cgltf_size p = 0; p < src.mesh->primitives_count; ++p)
        {
            const cgltf_primitive& prim = src.mesh->primitives[p];
            PrimitiveData out;
            if (!ReadPrimitive(prim, out.mesh, error))
            {
                *error = path + ": node '" + node.name + "': " + *error;
                return std::nullopt;
            }
            out.material = prim.material ? static_cast<int>(prim.material - data->materials) : -1;
            node.primitives.push_back(std::move(out));
        }
    }
    return model;
}

} // namespace

void GenerateTangents(MeshData& mesh)
{
    std::vector<glm::vec3> tan(mesh.vertices.size(), glm::vec3(0.0f)), bitan(mesh.vertices.size(), glm::vec3(0.0f));
    for (std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
    {
        const std::uint32_t i0 = mesh.indices[t], i1 = mesh.indices[t + 1], i2 = mesh.indices[t + 2];
        const Vertex &a = mesh.vertices[i0], &b = mesh.vertices[i1], &c = mesh.vertices[i2];
        const glm::vec3 e1 = b.position - a.position, e2 = c.position - a.position;
        const glm::vec2 d1 = b.uv - a.uv, d2 = c.uv - a.uv;
        const float det = d1.x * d2.y - d2.x * d1.y;
        if (std::abs(det) < 1e-12f)
        {
            continue; // no UV area: leaves the fallback below
        }
        const float r = 1.0f / det;
        const glm::vec3 sdir = (e1 * d2.y - e2 * d1.y) * r;
        const glm::vec3 tdir = (e2 * d1.x - e1 * d2.x) * r;
        for (const std::uint32_t i : {i0, i1, i2})
        {
            tan[i] += sdir;
            bitan[i] += tdir;
        }
    }
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i)
    {
        Vertex& v = mesh.vertices[i];
        const glm::vec3 n = glm::length(v.normal) > 0.0f ? glm::normalize(v.normal) : glm::vec3(0, 1, 0);
        glm::vec3 t = tan[i] - n * glm::dot(n, tan[i]); // Gram-Schmidt
        if (glm::dot(t, t) < 1e-12f)
        {
            // Any vector perpendicular to the normal.
            t = std::abs(n.x) < 0.9f ? glm::cross(n, glm::vec3(1, 0, 0)) : glm::cross(n, glm::vec3(0, 1, 0));
        }
        t = glm::normalize(t);
        const float w = glm::dot(glm::cross(n, t), bitan[i]) < 0.0f ? -1.0f : 1.0f;
        v.tangent = glm::vec4(t, w);
    }
}

std::optional<ModelData> ReadModel(const std::filesystem::path& file, std::string* error)
{
    const std::string path = file.string();
    cgltf_options options{};
    cgltf_data* data = nullptr;
    if (cgltf_parse_file(&options, path.c_str(), &data) != cgltf_result_success)
    {
        *error = "cannot parse " + path;
        return std::nullopt;
    }
    // Ensures `data` is freed on every return path.
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> guard(data, &cgltf_free);
    if (cgltf_load_buffers(&options, data, path.c_str()) != cgltf_result_success ||
        cgltf_validate(data) != cgltf_result_success)
    {
        *error = "invalid glTF buffers in " + path;
        return std::nullopt;
    }
    return Build(data, path, file.parent_path(), true, error);
}

std::optional<ModelData> ReadModel(std::span<const std::uint8_t> glb, const std::string& label, std::string* error)
{
    cgltf_options options{};
    options.type = cgltf_file_type_glb;
    cgltf_data* data = nullptr;
    if (cgltf_parse(&options, glb.data(), glb.size(), &data) != cgltf_result_success)
    {
        *error = "cannot parse " + label;
        return std::nullopt;
    }
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> guard(data, &cgltf_free);
    for (cgltf_size i = 0; i < data->buffers_count; ++i)
    {
        if (data->buffers[i].uri != nullptr)
        {
            *error = label + ": refers to an outside buffer";
            return std::nullopt;
        }
    }
    if (cgltf_load_buffers(&options, data, nullptr) != cgltf_result_success ||
        cgltf_validate(data) != cgltf_result_success)
    {
        *error = "invalid glTF buffers in " + label;
        return std::nullopt;
    }
    return Build(data, label, {}, false, error);
}

} // namespace tg::render
