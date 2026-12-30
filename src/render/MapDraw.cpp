#include "render/MapDraw.h"

#include "core/DataFiles.h"
#include "render/ModelData.h"

#include <glm/ext/matrix_transform.hpp>

#include <fstream>
#include <optional>
#include <iterator>

namespace tg::render
{

namespace
{

// A PNG from data/textures, or nothing (with why).
std::optional<ImageData> LoadTextureImage(const std::filesystem::path& dataDir, const std::string& name,
                                          std::string* why)
{
    const std::filesystem::path file = dataDir / "textures" / (name + ".png");
    NeedDataFile(file);
    std::ifstream in(file, std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (bytes.empty())
    {
        *why = "cannot read it";
        return std::nullopt;
    }
    ImageData image;
    if (!DecodePng(bytes.data(), bytes.size(), image, why))
    {
        return std::nullopt;
    }
    return image;
}

} // namespace

void MapLooks::Create(Renderer& renderer, const sim::MapMaterials& materials, const std::filesystem::path& dataDir,
                      std::vector<std::string>* warnings)
{
    m_looks.clear();
    m_fallback = materials.fallback;
    // Images read this time (each file once), for textures not uploaded yet.
    std::map<std::string, std::optional<ImageData>> images;
    const auto image = [&](const std::string& material, const std::string& name) -> const ImageData*
    {
        if (name.empty())
        {
            return nullptr;
        }
        auto it = images.find(name);
        if (it == images.end())
        {
            std::string why;
            it = images.emplace(name, LoadTextureImage(dataDir, name, &why)).first;
            if (!it->second && warnings)
            {
                warnings->push_back("material '" + material + "': texture '" + name + "': " + why);
            }
        }
        return it->second ? &*it->second : nullptr;
    };
    // A texture by key, made (once) by `make`, which returns its image or nothing.
    const auto texture = [&](const std::string& key, bool srgb, const auto& make)
    {
        if (const auto it = m_textures.find(key); it != m_textures.end())
        {
            return it->second;
        }
        TextureId id = INVALID_TEXTURE;
        if (const std::optional<ImageData> img = make())
        {
            id = renderer.CreateTexture(img->rgba.data(), img->width, img->height, srgb);
        }
        m_textures.emplace(key, id);
        return id;
    };
    const auto single = [&](const std::string& material, const std::string& name)
    {
        return [&, name]() -> std::optional<ImageData>
        {
            const ImageData* img = image(material, name);
            return img ? std::optional<ImageData>(*img) : std::nullopt;
        };
    };
    for (const auto& [name, def] : materials.materials)
    {
        ShapeLook look;
        look.color = glm::vec4(def.color, 1.0f);
        PbrMaterial pbr;
        pbr.metallic = def.metallic;
        pbr.roughness = def.roughness;
        if (def.Textured())
        {
            if (!def.albedo.empty())
            {
                pbr.baseColorTexture = texture("albedo:" + def.albedo, true, single(name, def.albedo));
            }
            if (!def.normal.empty())
            {
                pbr.normalTexture = texture("normal:" + def.normal, false, single(name, def.normal));
            }
            // Roughness (its red) and metallic (its red) into one image: G roughness, B metallic.
            if (!def.roughnessMap.empty() || !def.metallicMap.empty())
            {
                pbr.metallicRoughnessTexture =
                    texture("mr:" + def.roughnessMap + "+" + def.metallicMap, false,
                            [&]() -> std::optional<ImageData>
                            {
                                const ImageData* rough = image(name, def.roughnessMap);
                                const ImageData* metal = image(name, def.metallicMap);
                                if (rough && metal && (rough->width != metal->width || rough->height != metal->height))
                                {
                                    if (warnings)
                                    {
                                        warnings->push_back("material '" + name +
                                                            "': its roughness and metallic textures differ in size; "
                                                            "the metallic one is left out");
                                    }
                                    metal = nullptr;
                                }
                                const ImageData* size = rough ? rough : metal;
                                if (!size)
                                {
                                    return std::nullopt;
                                }
                                ImageData mr;
                                mr.width = size->width;
                                mr.height = size->height;
                                mr.rgba.assign(size->rgba.size(), 255);
                                for (std::size_t p = 0; p < mr.rgba.size(); p += 4)
                                {
                                    mr.rgba[p + 1] = rough ? rough->rgba[p] : 255;
                                    mr.rgba[p + 2] = metal ? metal->rgba[p] : 255;
                                }
                                return mr;
                            });
            }
            look.shading = def.faceMapped ? Material::LIT : Material::TILED;
            look.cell = def.tile;
        }
        else
        {
            look.shading = def.grid > 0.0f ? Material::GRID : Material::LIT;
            look.cell = def.grid;
        }
        if (const auto it = m_surfaces.find(name); it != m_surfaces.end())
        {
            renderer.UpdateMaterial(it->second, pbr);
            look.surface = it->second;
        }
        else
        {
            look.surface = renderer.CreateMaterial(pbr);
            m_surfaces.emplace(name, look.surface);
        }
        m_looks.emplace(name, look);
    }
}

const ShapeLook& MapLooks::Look(const std::string& material) const
{
    if (const auto it = m_looks.find(material); it != m_looks.end())
    {
        return it->second;
    }
    const auto it = m_looks.find(m_fallback);
    return it != m_looks.end() ? it->second : m_plain;
}

glm::vec3 TeamColor(int team)
{
    switch (team)
    {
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

glm::mat4 BoxMatrix(const sim::CollisionBox& box)
{
    glm::mat4 m = glm::translate(glm::mat4(1.0f), box.Center());
    m = glm::rotate(m, box.yaw, glm::vec3(0, 1, 0));
    return glm::scale(m, box.half * 2.0f);
}

void ShapeMeshes::Create(Renderer& renderer)
{
    cube = renderer.CreateMesh(MakeCube());
    wedge = renderer.CreateMesh(MakeWedge());
    cylinder = renderer.CreateMesh(MakeCylinder());
}

MeshId ShapeMeshes::ForKind(sim::ShapeKind kind) const
{
    return kind == sim::ShapeKind::RAMP ? wedge : kind == sim::ShapeKind::CYLINDER ? cylinder : cube;
}

void DrawShape(Renderer& renderer, const ShapeMeshes& meshes, const sim::CollisionShape& shape, const ShapeLook& look,
               const glm::vec4& tint)
{
    renderer.DrawMesh(meshes.ForKind(shape.kind), BoxMatrix(shape.GetBounds()), look.color * tint, look.shading,
                      look.cell, look.surface);
}

void DrawShape(Renderer& renderer, const ShapeMeshes& meshes, const sim::CollisionShape& shape, const glm::vec4& color)
{
    renderer.DrawMesh(meshes.ForKind(shape.kind), BoxMatrix(shape.GetBounds()), color, Material::UNLIT);
}

} // namespace tg::render
