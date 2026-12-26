// The renderer's CPU side: glTF materials and images read from models
// (embedded textures and factor-only), generated tangents, the sky's ambient
// light, shadow cascades and their casters, and every shader compiling for
// both GPU backends.

#include "core/Paths.h"
#include "render/ModelData.h"
#include "sim/ModelSetup.h"
#include "render/Shadows.h"
#include "render/Sky.h"

#include <SDL3/SDL.h>

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

using namespace tg;
using namespace tg::render;

namespace
{

const std::filesystem::path& DataDir()
{
    static const std::filesystem::path dir = []
    {
        const auto found = FindDataDir();
        REQUIRE_MESSAGE(found, "data/ directory not found");
        return *found;
    }();
    return dir;
}

std::vector<std::uint8_t> ReadBytes(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// A 2x2 PNG: red, green / blue, white with half alpha.
std::vector<std::uint8_t> MakePng()
{
    SDL_Surface* s = SDL_CreateSurface(2, 2, SDL_PIXELFORMAT_RGBA32);
    REQUIRE(s);
    const std::uint8_t pixels[2][8] = {{255, 0, 0, 255, 0, 255, 0, 255}, {0, 0, 255, 255, 255, 255, 255, 128}};
    for (int y = 0; y < 2; ++y)
    {
        std::memcpy(static_cast<std::uint8_t*>(s->pixels) + y * s->pitch, pixels[y], 8);
    }
    const auto file = std::filesystem::temp_directory_path() / "tg_test_render.png";
    REQUIRE(SDL_SavePNG(s, file.string().c_str()));
    SDL_DestroySurface(s);
    auto bytes = ReadBytes(file);
    std::filesystem::remove(file);
    return bytes;
}

// A .glb with one textured triangle: no tangents (they're generated), a
// material with every factor set, base colour and normal maps from `image`.
// `imageJson` overrides how the image is stored (e.g. as an outside file).
std::vector<std::uint8_t> MakeGlb(const std::vector<std::uint8_t>& image, const nlohmann::json* imageJson = nullptr)
{
    std::vector<std::uint8_t> bin;
    const auto append = [&](const void* data, std::size_t size)
    {
        const std::size_t offset = bin.size();
        bin.insert(bin.end(), static_cast<const std::uint8_t*>(data), static_cast<const std::uint8_t*>(data) + size);
        while (bin.size() % 4 != 0)
        {
            bin.push_back(0);
        }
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
    {
        j["images"][0] = *imageJson;
    }
    j["buffers"] = nlohmann::json::array({{{"byteLength", bin.size()}}});
    const auto view = [](std::size_t offset, std::size_t length)
    {
        return nlohmann::json{{"buffer", 0}, {"byteOffset", offset}, {"byteLength", length}};
    };
    j["bufferViews"] = nlohmann::json::array({view(pos, sizeof(positions)), view(nrm, sizeof(normals)),
                                              view(uv, sizeof(uvs)), view(idx, 6), view(img, image.size())});

    std::string json = j.dump();
    while (json.size() % 4 != 0)
    {
        json.push_back(' ');
    }
    std::vector<std::uint8_t> glb;
    const auto u32 = [&](std::uint32_t v)
    {
        for (int i = 0; i < 4; ++i)
        {
            glb.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
        }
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
    const auto model = ReadModel(MakeGlb(MakePng()), "test.glb", &error);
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
    for (const Vertex& v : prim.mesh.vertices)
    {
        CHECK(v.tangent.x == doctest::Approx(1.0f));
        CHECK(std::abs(v.tangent.w) == doctest::Approx(1.0f));
    }
}

TEST_CASE("Models without textures keep their factors")
{
    std::string error;
    SUBCASE("A shipped kit part, from its file")
    {
        const auto model = ReadModel(DataDir() / "models" / "weapons" / "wpn_cannon_ribbed.glb", &error);
        REQUIRE_MESSAGE(model, error);
        CHECK(model->images.empty());
        REQUIRE_FALSE(model->materials.empty());
        for (const MaterialData& m : model->materials)
        {
            CHECK(m.baseColorImage == -1);
            CHECK(m.normalImage == -1);
            CHECK(m.baseColor.a > 0.0f);
        }
        bool drawn = false;
        for (const NodeData& node : model->nodes)
        {
            for (const PrimitiveData& prim : node.primitives)
            {
                drawn = true;
                CHECK(prim.material >= 0);
                CHECK_FALSE(prim.mesh.indices.empty());
            }
        }
        CHECK(drawn);
    }
    SUBCASE("A shipped prop, from its file: its textures embedded")
    {
        const auto model = ReadModel(DataDir() / "models" / "props" / "crate.glb", &error);
        REQUIRE_MESSAGE(model, error);
        CHECK(model->warnings.empty());
        REQUIRE_FALSE(model->images.empty());
        for (const MaterialData& m : model->materials)
        {
            CHECK(m.baseColorImage >= 0);
            CHECK(m.baseColorImage < static_cast<int>(model->images.size()));
        }
    }
    SUBCASE("The shipped hulls, from bytes: baked textures embedded")
    {
        for (const char* name : {"tank_light_4x4", "tank_medium_camo", "tank_heavy_b50"})
        {
            CAPTURE(name);
            const auto bytes = ReadBytes(DataDir() / "models" / "tanks" / (std::string(name) + ".glb"));
            const auto model = ReadModel(bytes, name, &error);
            REQUIRE_MESSAGE(model, error);
            CHECK(model->warnings.empty());
            // The baked body (base colour, normal, metallic-roughness), and on
            // tracked hulls a tread strip material of its own.
            CHECK(model->images.size() >= 3);
            REQUIRE_FALSE(model->materials.empty());
            bool baked = false;
            for (const MaterialData& m : model->materials)
            {
                CHECK(m.baseColorImage >= 0);
                if (m.name.starts_with("Mat_Baked"))
                {
                    baked = true;
                    CHECK(m.normalImage >= 0);
                }
            }
            CHECK(baked);
            // Every tread and wheel its sidecar names is a node in it.
            const auto setup =
                sim::LoadModelSetup(DataDir() / "models" / "tanks" / (std::string(name) + ".glb"), &error);
            REQUIRE_MESSAGE(setup, error);
            for (const auto& tread : setup->treads)
            {
                CAPTURE(tread.node);
                CHECK(std::any_of(model->nodes.begin(), model->nodes.end(),
                                  [&](const NodeData& n)
                                  {
                                      return n.name == tread.node && !n.primitives.empty();
                                  }));
            }
            for (const auto& wheel : setup->wheels)
            {
                CAPTURE(wheel.node);
                CHECK(std::any_of(model->nodes.begin(), model->nodes.end(),
                                  [&](const NodeData& n)
                                  {
                                      return n.name == wheel.node;
                                  }));
            }
        }
    }
    SUBCASE("An image that isn't a PNG falls back to the factors")
    {
        const std::vector<std::uint8_t> jpeg = {0xFF, 0xD8, 0xFF, 0xE0, 'J', 'F', 'I', 'F', 0};
        const auto model = ReadModel(MakeGlb(jpeg), "jpeg.glb", &error);
        REQUIRE_MESSAGE(model, error);
        REQUIRE(model->warnings.size() == 1);
        CHECK(model->warnings[0].find("not a PNG") != std::string::npos);
        CHECK(model->materials[0].baseColorImage == -1);
        CHECK(model->materials[0].baseColor.r == doctest::Approx(0.5f));
    }
    SUBCASE("Downloaded content never reads an outside image")
    {
        const nlohmann::json outside = {{"uri", "paint.png"}};
        const auto model = ReadModel(MakeGlb({}, &outside), "download.glb", &error);
        REQUIRE_MESSAGE(model, error);
        REQUIRE(model->warnings.size() == 1);
        CHECK(model->warnings[0].find("outside file") != std::string::npos);
        CHECK(model->materials[0].baseColorImage == -1);
    }
}

TEST_CASE("Generated meshes carry UVs and tangents")
{
    for (const MeshData& mesh : {MakeCube(), MakeWedge(), MakeCylinder(), MakeSphere(), MakeGroundPlane(10.0f),
                                 MakeShieldArc(120.0f), MakeBeamTube()})
    {
        REQUIRE_FALSE(mesh.vertices.empty());
        for (const Vertex& v : mesh.vertices)
        {
            const glm::vec3 t(v.tangent);
            CHECK(glm::length(t) == doctest::Approx(1.0f).epsilon(0.001));
            CHECK(std::abs(glm::dot(t, glm::normalize(v.normal))) < 0.001f);
            CHECK(std::abs(v.tangent.w) == doctest::Approx(1.0f));
        }
    }
    const MeshData cube = MakeCube();
    bool spread = false;
    for (const Vertex& v : cube.vertices)
    {
        spread = spread || (v.uv.x == 1.0f && v.uv.y == 1.0f);
    }
    CHECK(spread);
}

TEST_CASE("A directional shield's panel spans its arc, facing forward")
{
    const MeshData arc = MakeShieldArc(90.0f, -20.0f, 40.0f);
    REQUIRE_FALSE(arc.indices.empty());
    float minYaw = 1e9f, maxYaw = -1e9f, minPitch = 1e9f, maxPitch = -1e9f;
    for (const Vertex& v : arc.vertices)
    {
        CHECK(glm::length(v.position) == doctest::Approx(1.0f).epsilon(0.001)); // on the unit sphere
        CHECK(v.position.z > 0.0f);                                             // in front (+Z)
        minYaw = std::min(minYaw, glm::degrees(std::atan2(v.position.x, v.position.z)));
        maxYaw = std::max(maxYaw, glm::degrees(std::atan2(v.position.x, v.position.z)));
        minPitch = std::min(minPitch, glm::degrees(std::asin(v.position.y)));
        maxPitch = std::max(maxPitch, glm::degrees(std::asin(v.position.y)));
    }
    CHECK(minYaw == doctest::Approx(-45.0f).epsilon(0.01));
    CHECK(maxYaw == doctest::Approx(45.0f).epsilon(0.01));
    CHECK(minPitch == doctest::Approx(-20.0f).epsilon(0.01));
    CHECK(maxPitch == doctest::Approx(40.0f).epsilon(0.01));
}

TEST_CASE("Every shader compiles for Direct3D 12 and Vulkan")
{
    const std::filesystem::path root = DataDir().parent_path();
    const auto out = std::filesystem::temp_directory_path() / "tg_test_shaders";
    std::filesystem::remove_all(out);
#ifdef _WIN32
    const std::string python = "python";
#else
    const std::string python = "python3";
#endif
    const std::string command =
        python + " \"" + (root / "tools" / "compile_shaders.py").string() + "\" --all \"" + out.string() + "\"";
    REQUIRE(std::system(command.c_str()) == 0);

    int shaders = 0;
    for (const auto& entry : std::filesystem::directory_iterator(root / "src" / "render" / "shaders"))
    {
        if (entry.path().extension() != ".hlsl")
        {
            continue;
        }
        ++shaders;
        const std::string stem = entry.path().stem().string();
        for (const char* stage : {"vert", "frag"})
        {
            CAPTURE(stem);
            CAPTURE(stage);
            const auto spirv = ReadBytes(out / (stem + "." + stage + ".spv"));
            REQUIRE(spirv.size() > 20);
            CHECK((spirv[0] == 0x03 && spirv[1] == 0x02 && spirv[2] == 0x23 && spirv[3] == 0x07)); // SPIR-V magic
            const auto dxil = ReadBytes(out / (stem + "." + stage + ".dxil"));
            REQUIRE(dxil.size() > 20);
            CHECK(std::string(dxil.begin(), dxil.begin() + 4) == "DXBC"); // the DXIL container
        }
    }
    CHECK(shaders >= 2);
    std::filesystem::remove_all(out);
}

TEST_CASE("The sky's ambient light and reflections")
{
    SUBCASE("A sky the same in every direction lights every surface alike")
    {
        SkyParams sky;
        sky.zenith = sky.horizon = sky.ground = glm::vec3(0.5f, 0.25f, 1.0f);
        sky.sunColor = glm::vec3(0.0f);
        const IrradianceSH sh = SkyIrradiance(sky);
        for (const glm::vec3 n :
             {glm::vec3(0, 1, 0), glm::vec3(0, -1, 0), glm::vec3(1, 0, 0), glm::normalize(glm::vec3(1, 1, -1))})
        {
            const glm::vec3 e = EvalIrradiance(sh, n);
            // Uniform radiance L gives irradiance pi L.
            CHECK(e.r == doctest::Approx(0.5f * 3.14159265f).epsilon(0.01));
            CHECK(e.b == doctest::Approx(1.0f * 3.14159265f).epsilon(0.01));
        }
        const SkyCube cube = PrefilterSky(sky, 8, 4, 32);
        REQUIRE(cube.texels.size() == 4);
        for (const auto& level : cube.texels)
        {
            for (const auto& face : level)
            {
                for (const glm::vec4& t : face)
                {
                    CHECK(t.g == doctest::Approx(0.25f).epsilon(0.001));
                }
            }
        }
    }
    SUBCASE("The default sky: brighter above than below, brightest towards the sun")
    {
        const SkyParams sky = MakeSky({0.55f, 0.68f, 0.82f}, {-0.4f, -0.8f, -0.45f});
        CHECK(glm::length(sky.toSun) == doctest::Approx(1.0f));
        CHECK(sky.toSun.y > 0.0f);
        const IrradianceSH sh = SkyIrradiance(sky);
        const glm::vec3 up = EvalIrradiance(sh, {0, 1, 0}), down = EvalIrradiance(sh, {0, -1, 0});
        CHECK(up.b > down.b * 2.0f);
        CHECK(glm::length(SkyRadiance(sky, sky.toSun)) > glm::length(SkyRadiance(sky, -sky.toSun)));
        // The irradiance agrees with the radiance it came from, roughly: up
        // sees the upper hemisphere.
        CHECK(up.b == doctest::Approx(3.14159265f * SkyRadiance(sky, glm::normalize(glm::vec3(0.3f, 0.6f, 0.2f))).b)
                          .epsilon(0.5));
    }
    SUBCASE("The cube's faces point the usual way, level 0 is the sky itself")
    {
        const SkyParams sky = MakeSky({0.55f, 0.68f, 0.82f}, {-0.4f, -0.8f, -0.45f});
        const glm::vec3 axes[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        for (int face = 0; face < 6; ++face)
        {
            // The centre of an even-sized face is between texels: look at the four around it.
            const glm::vec3 d = CubeTexelDirection(face, 3, 3, 8) + CubeTexelDirection(face, 4, 4, 8);
            CHECK(glm::dot(glm::normalize(d), axes[face]) > 0.99f);
        }
        // +X face: right of the image is -Z, the top is +Y.
        CHECK(CubeTexelDirection(0, 7, 3, 8).z < 0.0f);
        CHECK(CubeTexelDirection(0, 3, 0, 8).y > 0.0f);
        const SkyCube cube = PrefilterSky(sky, 8, 4, 32);
        const glm::vec4 t = cube.texels[0][2][3 * 8 + 5];
        const glm::vec3 r = SkyRadiance(sky, CubeTexelDirection(2, 5, 3, 8));
        CHECK(t.r == doctest::Approx(r.r));
        CHECK(t.b == doctest::Approx(r.b));
        CHECK(cube.texels[3][0].size() == 1); // 8 >> 3
    }
}

namespace
{

glm::mat4 CameraViewProj(const glm::vec3& eye, const glm::vec3& target)
{
    return glm::perspectiveRH_ZO(glm::radians(70.0f), 16.0f / 9.0f, 0.1f, 800.0f) *
           glm::lookAtRH(eye, target, glm::vec3(0, 1, 0));
}

} // namespace

TEST_CASE("Shadow cascades split the view and fit it")
{
    SUBCASE("Splits")
    {
        const auto even = CascadeSplits(1.0f, 101.0f, 4, 0.0f);
        CHECK(even == std::vector<float>{1.0f, 26.0f, 51.0f, 76.0f, 101.0f});
        const auto log = CascadeSplits(1.0f, 100.0f, 2, 1.0f);
        CHECK(log[1] == doctest::Approx(10.0f));
        for (const Quality q : {Quality::LOW, Quality::MEDIUM, Quality::HIGH})
        {
            const ShadowSettings s = MakeShadowSettings(q);
            CHECK(ParseQuality(QualityName(q)) == q);
            const auto splits = CascadeSplits(0.1f, s.distance, s.cascades);
            REQUIRE(splits.size() == static_cast<std::size_t>(s.cascades) + 1);
            CHECK(splits.front() == doctest::Approx(0.1f));
            CHECK(splits.back() == doctest::Approx(s.distance));
            for (std::size_t i = 1; i < splits.size(); ++i)
            {
                CHECK(splits[i] > splits[i - 1]);
            }
            // The near cascade is small: sharp shadows close by.
            CHECK(splits[1] < s.distance / static_cast<float>(s.cascades));
        }
        CHECK_FALSE(ParseQuality("ultra"));
        CHECK(MakeShadowSettings(Quality::LOW).mapSize <= MakeShadowSettings(Quality::HIGH).mapSize);
        CHECK(MakeShadowSettings(Quality::LOW).distance < MakeShadowSettings(Quality::HIGH).distance);
    }

    const glm::vec3 light{-0.4f, -0.8f, -0.45f};
    const glm::vec3 eye{10.0f, 3.0f, 20.0f};
    const glm::mat4 viewProj = CameraViewProj(eye, eye + glm::vec3(0.3f, -0.2f, -1.0f));
    const ViewFrustum frustum = MakeViewFrustum(viewProj, eye);
    CHECK(frustum.nearDist == doctest::Approx(0.1f).epsilon(0.01));
    CHECK(frustum.farDist == doctest::Approx(800.0f).epsilon(0.01));
    const ShadowSettings settings = MakeShadowSettings(Quality::HIGH);
    const auto splits = CascadeSplits(frustum.nearDist, settings.distance, settings.cascades);

    SUBCASE("Each cascade holds its slice of the view")
    {
        for (int c = 0; c < settings.cascades; ++c)
        {
            CAPTURE(c);
            const auto corners =
                FrustumSlice(frustum, splits[static_cast<std::size_t>(c)], splits[static_cast<std::size_t>(c) + 1]);
            for (const glm::vec3& p : corners)
            {
                CHECK(glm::dot(p - eye, frustum.forward) ==
                      doctest::Approx(&p < &corners[4] ? splits[static_cast<std::size_t>(c)]
                                                       : splits[static_cast<std::size_t>(c) + 1])
                          .epsilon(0.001));
            }
            const Cascade cascade = FitCascade(corners, light, settings.mapSize);
            for (const glm::vec3& p : corners)
            {
                const glm::vec4 clip = cascade.viewProj * glm::vec4(p, 1.0f);
                CHECK(std::abs(clip.x) <= 1.0f);
                CHECK(std::abs(clip.y) <= 1.0f);
                CHECK(clip.z >= 0.0f);
                CHECK(clip.z <= 1.0f);
                CHECK(CastsInto(cascade, p, 0.0f));
            }
            // Not much bigger than the slice.
            float diagonal = 0.0f;
            for (const glm::vec3& a : corners)
            {
                for (const glm::vec3& b : corners)
                {
                    diagonal = std::max(diagonal, glm::length(a - b));
                }
            }
            CHECK(cascade.radius <= diagonal * 0.6f); // a sphere about the centre: a little over half
            CHECK(cascade.texel == doctest::Approx(2.0f * cascade.radius / static_cast<float>(settings.mapSize)));
        }
    }
    SUBCASE("Cascades are stable as the camera moves and turns")
    {
        const auto slice = [&](const glm::vec3& at, const glm::vec3& towards)
        {
            const glm::mat4 vp = CameraViewProj(at, at + towards);
            return FitCascade(FrustumSlice(MakeViewFrustum(vp, at), splits[1], splits[2]), light, settings.mapSize);
        };
        const Cascade a = slice(eye, {0.3f, -0.2f, -1.0f});
        // Turning keeps the size: the cascade is a sphere around the slice.
        const Cascade turned = slice(eye, {-0.8f, -0.2f, -0.4f});
        CHECK(turned.radius == doctest::Approx(a.radius));
        // Moving slides the map by whole texels: a fixed world point lands
        // on the same spot of a texel.
        for (const float step : {0.013f, 0.29f, 1.7f})
        {
            const Cascade moved = slice(eye + glm::vec3(step, 0.0f, -step * 0.6f), {0.3f, -0.2f, -1.0f});
            const glm::vec4 p0 = a.viewProj * glm::vec4(3.0f, 0.0f, 5.0f, 1.0f);
            const glm::vec4 p1 = moved.viewProj * glm::vec4(3.0f, 0.0f, 5.0f, 1.0f);
            const float texels = (p1.x - p0.x) * 0.5f * static_cast<float>(settings.mapSize);
            CHECK(std::abs(texels - std::round(texels)) < 0.01f);
            const float rows = (p1.y - p0.y) * 0.5f * static_cast<float>(settings.mapSize);
            CHECK(std::abs(rows - std::round(rows)) < 0.01f);
        }
    }
    SUBCASE("Casters: near ones in the near cascade, tall ones towards the sun still cast, far ones in none")
    {
        std::vector<Cascade> cascades;
        for (int c = 0; c < settings.cascades; ++c)
        {
            cascades.push_back(FitCascade(
                FrustumSlice(frustum, splits[static_cast<std::size_t>(c)], splits[static_cast<std::size_t>(c) + 1]),
                light, settings.mapSize));
        }
        const glm::vec3 ahead = eye + frustum.forward * 4.0f;
        const glm::vec3 toSun = -glm::normalize(light);
        const std::vector<CasterSphere> casters = {
            {ahead, 1.0f},                         // just in front of the camera
            {ahead + toSun * 40.0f, 3.0f},         // a tall tower up the sun's ray
            {eye + glm::vec3(0, 0, 900.0f), 2.0f}, // far behind, out of the shadow range
        };
        const auto assigned = AssignCasters(cascades, casters);
        REQUIRE(assigned.size() == cascades.size());
        const auto has = [&](int c, std::uint32_t i)
        {
            return std::find(assigned[static_cast<std::size_t>(c)].begin(), assigned[static_cast<std::size_t>(c)].end(),
                             i) != assigned[static_cast<std::size_t>(c)].end();
        };
        CHECK(has(0, 0));
        CHECK(has(0, 1));
        for (int c = 0; c < settings.cascades; ++c)
        {
            CHECK_FALSE(has(c, 2));
        }
    }
}

TEST_CASE("Shadow casters stay within the frame budget")
{
    // A busy arena: 2,500 casters (boxes, props, tanks) over 200 x 200 m,
    // seen from a tank's camera. The shadow pass draws each caster in the
    // cascades it reaches. Culling keeps that close to once per caster in
    // range (neighbouring cascades overlap a little), well short of every
    // caster in every cascade; lower presets draw fewer. Draw calls stay one
    // per mesh per cascade, since casters are instanced.
    std::vector<CasterSphere> casters;
    for (int x = 0; x < 50; ++x)
    {
        for (int z = 0; z < 50; ++z)
        {
            casters.push_back(
                {{-100.0f + 4.0f * static_cast<float>(x), 1.0f, -100.0f + 4.0f * static_cast<float>(z)}, 1.5f});
        }
    }
    const glm::vec3 light{-0.4f, -0.8f, -0.45f};
    const glm::vec3 eye{0.0f, 3.5f, 60.0f};
    const glm::mat4 viewProj = CameraViewProj(eye, eye + glm::vec3(0.0f, -0.25f, -1.0f));
    const ViewFrustum frustum = MakeViewFrustum(viewProj, eye);
    std::size_t previous = 0;
    for (const Quality q : {Quality::LOW, Quality::MEDIUM, Quality::HIGH})
    {
        CAPTURE(QualityName(q));
        const ShadowSettings s = MakeShadowSettings(q);
        const auto splits = CascadeSplits(frustum.nearDist, s.distance, s.cascades);
        std::vector<Cascade> cascades;
        for (int c = 0; c < s.cascades; ++c)
        {
            cascades.push_back(FitCascade(
                FrustumSlice(frustum, splits[static_cast<std::size_t>(c)], splits[static_cast<std::size_t>(c) + 1]),
                light, s.mapSize));
        }
        std::size_t drawn = 0;
        std::vector<bool> inRange(casters.size(), false);
        for (const auto& list : AssignCasters(cascades, casters))
        {
            drawn += list.size();
            for (const std::uint32_t i : list)
            {
                inRange[i] = true;
            }
        }
        const auto unique = static_cast<std::size_t>(std::count(inRange.begin(), inRange.end(), true));
        const std::string report = std::string(QualityName(q)) + ": " + std::to_string(drawn) + " caster draws for " +
                                   std::to_string(unique) + " casters in range of " + std::to_string(casters.size());
        MESSAGE(report);
        CHECK(drawn <= unique * 3 / 2);
        CHECK(drawn < casters.size() * static_cast<std::size_t>(s.cascades) / 2);
        CHECK(drawn > previous);
        previous = drawn;
    }
}
