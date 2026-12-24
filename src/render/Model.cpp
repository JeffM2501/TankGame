#include "render/Model.h"

#include "core/Log.h"
#include "render/ModelData.h"

#include <functional>
#include <map>
#include <utility>

namespace tg::render {

int Model::findNode(const std::string& name) const
{
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].name == name)
            return static_cast<int>(i);
    return -1;
}

namespace {

Model upload(Renderer& renderer, const ModelData& data, const std::string& label)
{
    for (const std::string& warning : data.warnings)
        TG_WARN("{}: {}", label, warning);
    // Each image once per colour space it's used in (base colour and emissive are sRGB).
    std::map<std::pair<int, bool>, TextureId> textures;
    const auto texture = [&](int image, bool srgb) {
        if (image < 0)
            return kInvalidTexture;
        const auto [it, added] = textures.try_emplace({image, srgb}, kInvalidTexture);
        if (added) {
            const ImageData& img = data.images[static_cast<std::size_t>(image)];
            it->second = renderer.createTexture(img.rgba.data(), img.width, img.height, srgb);
        }
        return it->second;
    };
    std::vector<MaterialId> materials;
    for (const MaterialData& m : data.materials) {
        PbrMaterial pbr;
        pbr.baseColor = m.baseColor;
        pbr.metallic = m.metallic;
        pbr.roughness = m.roughness;
        pbr.normalScale = m.normalScale;
        pbr.occlusionStrength = m.occlusionStrength;
        pbr.emissive = m.emissive;
        pbr.baseColorTexture = texture(m.baseColorImage, true);
        pbr.metallicRoughnessTexture = texture(m.metallicRoughnessImage, false);
        pbr.normalTexture = texture(m.normalImage, false);
        pbr.occlusionTexture = texture(m.occlusionImage, false);
        pbr.emissiveTexture = texture(m.emissiveImage, true);
        materials.push_back(renderer.createMaterial(pbr));
    }
    Model model;
    model.nodes.resize(data.nodes.size());
    for (std::size_t i = 0; i < data.nodes.size(); ++i) {
        const NodeData& src = data.nodes[i];
        ModelNode& node = model.nodes[i];
        node.name = src.name;
        node.parent = src.parent;
        node.local = src.local;
        for (const PrimitiveData& prim : src.primitives) {
            ModelPart part;
            part.mesh = renderer.createMesh(prim.mesh);
            if (prim.material >= 0)
                part.material = materials[static_cast<std::size_t>(prim.material)];
            node.parts.push_back(part);
        }
    }
    return model;
}

} // namespace

std::optional<Model> loadModel(Renderer& renderer, const std::filesystem::path& file, std::string* error)
{
    const std::optional<ModelData> data = readModel(file, error);
    if (!data)
        return std::nullopt;
    return upload(renderer, *data, file.string());
}

std::optional<Model> loadModel(Renderer& renderer, std::span<const std::uint8_t> glb, const std::string& label,
                               std::string* error)
{
    const std::optional<ModelData> data = readModel(glb, label, error);
    if (!data)
        return std::nullopt;
    return upload(renderer, *data, label);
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
            renderer.drawMesh(part.mesh, m, tint, Material::Lit, 2.0f, part.material);
    }
}

} // namespace tg::render
