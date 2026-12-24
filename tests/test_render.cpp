// The renderer's CPU side: glTF materials and images read from models
// (embedded textures and factor-only), generated tangents, and every shader
// compiling for both GPU backends.

#include "core/Paths.h"
#include "render/ModelData.h"

#include <SDL3/SDL.h>

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <glm/geometric.hpp>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

using namespace tg;
using namespace tg::render;

namespace {

const std::filesystem::path& dataDir()
{
    static const std::filesystem::path dir = [] {
        const auto found = findDataDir();
        REQUIRE_MESSAGE(found, "data/ directory not found");
        return *found;
    }();
    return dir;
}

std::vector<std::uint8_t> readBytes(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// A 2x2 PNG: red, green / blue, white with half alpha.
std::vector<std::uint8_t> makePng()
{
    SDL_Surface* s = SDL_CreateSurface(2, 2, SDL_PIXELFORMAT_RGBA32);
    REQUIRE(s);
    const std::uint8_t pixels[2][8] = {{255, 0, 0, 255, 0, 255, 0, 255}, {0, 0, 255, 255, 255, 255, 255, 128}};
    for (int y = 0; y < 2; ++y)
        std::memcpy(static_cast<std::uint8_t*>(s->pixels) + y * s->pitch, pixels[y], 8);
    const auto file = std::filesystem::temp_directory_path() / "tg_test_render.png";
    REQUIRE(SDL_SavePNG(s, file.string().c_str()));
    SDL_DestroySurface(s);
    auto bytes = readBytes(file);
    std::filesystem::remove(file);
    return bytes;
}

// A .glb with one textured triangle: no tangents (they're generated), a
// material with every factor set, base colour and normal maps from `image`.
// `imageJson` overrides how the image is stored (e.g. as an outside file).
std::vector<std::uint8_t> makeGlb(const std::vector<std::uint8_t>& image, const nlohmann::json* imageJson = nullptr)
{
    std::vector<std::uint8_t> bin;
    const auto append = [&](const void* data, std::size_t size) {
        const std::size_t offset = bin.size();
        bin.insert(bin.end(), static_cast<const std::uint8_t*>(data), static_cast<const std::uint8_t*>(data) + size);
        while (bin.size() % 4 != 0)
            bin.push_back(0);
        return offset;
    };
    const float positions[] = {0, 0, 0, 1, 0, 0, 0, 0, -1};
    const float normals[] = {0, 1, 0, 0, 1, 0, 0, 1, 0};
    const float uvs[] = {0, 0, 1, 0, 0, 1};
    const std::uint16_t indices[] = {0, 1, 2, 0};
    const std::size_t pos = append(positions, sizeof(positions)), nrm = append(normals, sizeof(normals)),
                      uv = append(uvs, sizeof(uvs)), idx = append(indices, sizeof(indices)),
                      img = append(image.data(), image.size());

    nlohmann::json j = nlohmann::json::parse(R"({
        "asset": {"version": "2.0"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"name": "hull", "mesh": 0, "translation": [0, 1, 0]}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
                                    "indices": 3, "material": 0}]}],
        "materials": [{"name": "paint",
                       "pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.25, 1.0, 1.0], "metallicFactor": 0.75,
                                                "roughnessFactor": 0.5, "baseColorTexture": {"index": 0}},
                       "normalTexture": {"index": 0, "scale": 0.5},
                       "emissiveFactor": [0.1, 0.2, 0.3]}],
        "textures": [{"source": 0}],
        "images": [{"bufferView": 4, "mimeType": "image/png"}],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, -1], "max": [1, 0, 0]},
            {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC2"},
            {"bufferView": 3, "componentType": 5123, "count": 3, "type": "SCALAR"}]
    })");
    if (imageJson)
        j["images"][0] = *imageJson;
    j["buffers"] = nlohmann::json::array({{{"byteLength", bin.size()}}});
    const auto view = [](std::size_t offset, std::size_t length) {
        return nlohmann::json{{"buffer", 0}, {"byteOffset", offset}, {"byteLength", length}};
    };
    j["bufferViews"] = nlohmann::json::array({view(pos, sizeof(positions)), view(nrm, sizeof(normals)),
                                              view(uv, sizeof(uvs)), view(idx, 6), view(img, image.size())});

    std::string json = j.dump();
    while (json.size() % 4 != 0)
        json.push_back(' ');
    std::vector<std::uint8_t> glb;
    const auto u32 = [&](std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            glb.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    };
    u32(0x46546C67); // "glTF"
    u32(2);
    u32(static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + bin.size()));
    u32(static_cast<std::uint32_t>(json.size()));
    u32(0x4E4F534A); // "JSON"
    glb.insert(glb.end(), json.begin(), json.end());
    u32(static_cast<std::uint32_t>(bin.size()));
    u32(0x004E4942); // "BIN"
    glb.insert(glb.end(), bin.begin(), bin.end());
    return glb;
}

} // namespace

TEST_CASE("glTF materials and their embedded images are read")
{
    std::string error;
    const auto model = readModel(makeGlb(makePng()), "test.glb", &error);
    REQUIRE_MESSAGE(model, error);
    CHECK(model->warnings.empty());

    REQUIRE(model->materials.size() == 1);
    const MaterialData& m = model->materials[0];
    CHECK(m.name == "paint");
    CHECK(m.baseColor.r == doctest::Approx(0.5f));
    CHECK(m.baseColor.g == doctest::Approx(0.25f));
    CHECK(m.baseColor.b == doctest::Approx(1.0f));
    CHECK(m.metallic == doctest::Approx(0.75f));
    CHECK(m.roughness == doctest::Approx(0.5f));
    CHECK(m.emissive.b == doctest::Approx(0.3f));
    CHECK(m.normalScale == doctest::Approx(0.5f));
    CHECK(m.baseColorImage == 0);
    CHECK(m.normalImage == 0);
    CHECK(m.metallicRoughnessImage == -1);
    CHECK(m.occlusionImage == -1);
    CHECK(m.emissiveImage == -1);

    REQUIRE(model->images.size() == 1);
    const ImageData& image = model->images[0];
    CHECK(image.width == 2);
    CHECK(image.height == 2);
    REQUIRE(image.rgba.size() == 16);
    // Rows top to bottom, RGBA: red, green / blue, half-transparent white.
    CHECK(image.rgba[0] == 255);
    CHECK(image.rgba[1] == 0);
    CHECK(image.rgba[5] == 255);
    CHECK(image.rgba[10] == 255);
    CHECK(image.rgba[15] == 128);

    REQUIRE(model->nodes.size() == 1);
    const NodeData& hull = model->nodes[0];
    CHECK(hull.name == "hull");
    CHECK(hull.local[3].y == doctest::Approx(1.0f));
    REQUIRE(hull.primitives.size() == 1);
    const PrimitiveData& prim = hull.primitives[0];
    CHECK(prim.material == 0);
    REQUIRE(prim.mesh.vertices.size() == 3);
    CHECK(prim.mesh.indices == std::vector<std::uint32_t>{0, 1, 2});
    CHECK(prim.mesh.vertices[1].uv.x == doctest::Approx(1.0f));
    CHECK(prim.mesh.vertices[2].uv.y == doctest::Approx(1.0f));
    // u runs along +X, v along -Z: the tangent is +X.
    for (const Vertex& v : prim.mesh.vertices) {
        CHECK(v.tangent.x == doctest::Approx(1.0f));
        CHECK(std::abs(v.tangent.w) == doctest::Approx(1.0f));
    }
}

TEST_CASE("Models without textures keep their factors")
{
    std::string error;
    SUBCASE("A shipped prop, from its file")
    {
        const auto model = readModel(dataDir() / "models" / "props" / "crate.glb", &error);
        REQUIRE_MESSAGE(model, error);
        CHECK(model->images.empty());
        REQUIRE_FALSE(model->materials.empty());
        for (const MaterialData& m : model->materials) {
            CHECK(m.baseColorImage == -1);
            CHECK(m.normalImage == -1);
            CHECK(m.baseColor.a > 0.0f);
        }
        bool drawn = false;
        for (const NodeData& node : model->nodes)
            for (const PrimitiveData& prim : node.primitives) {
                drawn = true;
                CHECK(prim.material >= 0);
                CHECK_FALSE(prim.mesh.indices.empty());
            }
        CHECK(drawn);
    }
    SUBCASE("The shipped tanks, from bytes")
    {
        for (const char* name : {"tank_light", "tank_medium", "tank_heavy"}) {
            CAPTURE(name);
            const auto bytes = readBytes(dataDir() / "models" / (std::string(name) + ".glb"));
            const auto model = readModel(bytes, name, &error);
            REQUIRE_MESSAGE(model, error);
            CHECK(model->warnings.empty());
            CHECK(model->images.empty());
        }
    }
    SUBCASE("An image that isn't a PNG falls back to the factors")
    {
        const std::vector<std::uint8_t> jpeg = {0xFF, 0xD8, 0xFF, 0xE0, 'J', 'F', 'I', 'F', 0};
        const auto model = readModel(makeGlb(jpeg), "jpeg.glb", &error);
        REQUIRE_MESSAGE(model, error);
        REQUIRE(model->warnings.size() == 1);
        CHECK(model->warnings[0].find("not a PNG") != std::string::npos);
        CHECK(model->materials[0].baseColorImage == -1);
        CHECK(model->materials[0].baseColor.r == doctest::Approx(0.5f));
    }
    SUBCASE("Downloaded content never reads an outside image")
    {
        const nlohmann::json outside = {{"uri", "paint.png"}};
        const auto model = readModel(makeGlb({}, &outside), "download.glb", &error);
        REQUIRE_MESSAGE(model, error);
        REQUIRE(model->warnings.size() == 1);
        CHECK(model->warnings[0].find("outside file") != std::string::npos);
        CHECK(model->materials[0].baseColorImage == -1);
    }
}

TEST_CASE("Generated meshes carry UVs and tangents")
{
    for (const MeshData& mesh : {makeCube(), makeWedge(), makeCylinder(), makeSphere(), makeGroundPlane(10.0f)}) {
        REQUIRE_FALSE(mesh.vertices.empty());
        for (const Vertex& v : mesh.vertices) {
            const glm::vec3 t(v.tangent);
            CHECK(glm::length(t) == doctest::Approx(1.0f).epsilon(0.001));
            CHECK(std::abs(glm::dot(t, glm::normalize(v.normal))) < 0.001f);
            CHECK(std::abs(v.tangent.w) == doctest::Approx(1.0f));
        }
    }
    const MeshData cube = makeCube();
    bool spread = false;
    for (const Vertex& v : cube.vertices)
        spread = spread || (v.uv.x == 1.0f && v.uv.y == 1.0f);
    CHECK(spread);
}

TEST_CASE("Every shader compiles for Direct3D 12 and Vulkan")
{
    const std::filesystem::path root = dataDir().parent_path();
    const auto out = std::filesystem::temp_directory_path() / "tg_test_shaders";
    std::filesystem::remove_all(out);
#ifdef _WIN32
    const std::string python = "python";
#else
    const std::string python = "python3";
#endif
    const std::string command = python + " \"" + (root / "tools" / "compile_shaders.py").string() + "\" --all \"" +
                                out.string() + "\"";
    REQUIRE(std::system(command.c_str()) == 0);

    int shaders = 0;
    for (const auto& entry : std::filesystem::directory_iterator(root / "src" / "render" / "shaders")) {
        if (entry.path().extension() != ".hlsl")
            continue;
        ++shaders;
        const std::string stem = entry.path().stem().string();
        for (const char* stage : {"vert", "frag"}) {
            CAPTURE(stem);
            CAPTURE(stage);
            const auto spirv = readBytes(out / (stem + "." + stage + ".spv"));
            REQUIRE(spirv.size() > 20);
            CHECK((spirv[0] == 0x03 && spirv[1] == 0x02 && spirv[2] == 0x23 && spirv[3] == 0x07)); // SPIR-V magic
            const auto dxil = readBytes(out / (stem + "." + stage + ".dxil"));
            REQUIRE(dxil.size() > 20);
            CHECK(std::string(dxil.begin(), dxil.begin() + 4) == "DXBC"); // the DXIL container
        }
    }
    CHECK(shaders >= 2);
    std::filesystem::remove_all(out);
}
