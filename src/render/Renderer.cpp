#include "render/Renderer.h"

#include "core/Log.h"
#include "render/SdlHandles.h"

#include <SDL3/SDL.h>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <initializer_list>

namespace tg::render
{

namespace
{

struct VSUniforms
{
    glm::mat4 viewProj;
};

// Matches FrameUniforms in shaders/frame.hlsli.
struct FrameUniforms
{
    glm::mat4 invViewProj;
    glm::mat4 cascades[MAX_CASCADES];
    glm::vec4 lightDir;      // w: cascades in use
    glm::vec4 cameraPos;     // w: fog start
    glm::vec4 cameraForward; // w: shadow distance
    glm::vec4 sunColor;      // w: disc brightness
    glm::vec4 zenith;        // w: environment cube's last mip level
    glm::vec4 horizon;       // w: shadow-map texel (u, across the atlas)
    glm::vec4 ground;        // w: shadow-map texel (v)
    glm::vec4 splits;
    glm::vec4 cascadeTexel;
    glm::vec4 sh[9];
};

// Matches FSMaterial in world.hlsl.
struct MaterialUniforms
{
    glm::vec4 baseColor;
    glm::vec4 emissive; // rgb, w: normal scale
    glm::vec4 params;   // x: metallic, y: roughness, z: occlusion strength, w: team paint
};

struct TonemapUniforms
{
    glm::vec4 params; // x: exposure, y: bloom strength
};

// Matches FSLights in world.hlsl.
struct LightUniforms
{
    glm::vec4 count;                      // x: lights in use
    glm::vec4 position[MAX_FRAME_LIGHTS]; // w: radius
    glm::vec4 color[MAX_FRAME_LIGHTS];
};

// Matches PostUniforms in post.hlsli (SSAO and its blur).
struct PostUniforms
{
    glm::mat4 viewProj;
    glm::mat4 invViewProj;
    glm::vec4 camera;
    glm::vec4 forward;
    glm::vec4 rect;   // the scene's rectangle, in uv: min, size
    glm::vec4 params; // x: radius, y: bias, z: strength
    glm::vec4 texel;  // xy: a depth texel, zw: an output texel (uv)
};

// Matches DecalUniforms in decal.hlsl.
struct DecalUniforms
{
    glm::vec4 target; // xy: one pixel (uv)
    glm::vec4 rect;
};

constexpr float SSAO_RADIUS = 0.9f; // metres
constexpr float SSAO_BIAS = 0.04f;  // metres
constexpr float SSAO_STRENGTH = 1.1f;
constexpr float BLOOM_STRENGTH = 0.06f; // how much of the bloom is mixed into the scene
constexpr int BLOOM_LEVELS = 6;

#ifdef SDL_PLATFORM_EMSCRIPTEN
constexpr SDL_GPUShaderFormat SHADER_FORMATS = SDL_GPU_SHADERFORMAT_WGSL;
constexpr bool WEBGPU = true;
#else
constexpr SDL_GPUShaderFormat SHADER_FORMATS = SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL;
constexpr bool WEBGPU = false;
#endif

constexpr SDL_GPUTextureFormat HDR_FORMAT = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
constexpr Uint32 MATERIAL_SAMPLERS = 5;
constexpr Uint32 WORLD_SAMPLERS = 7;  // the material's, the shadow atlas, the sky cube
constexpr int ENVIRONMENT_SIZE = 32;  // the sky cube's top level, texels a side
constexpr int ENVIRONMENT_LEVELS = 6; // roughness 0, 0.2, .. 1

void AddFace(MeshData& m, glm::vec3 n, glm::vec3 u, glm::vec3 v, glm::vec3 center)
{
    const auto base = static_cast<std::uint32_t>(m.vertices.size());
    const std::array<glm::vec3, 4> corners = {center - u - v, center + u - v, center + u + v, center - u + v};
    const std::array<glm::vec2, 4> uvs = {glm::vec2(0, 1), glm::vec2(1, 1), glm::vec2(1, 0), glm::vec2(0, 0)};
    for (std::size_t i = 0; i < corners.size(); ++i)
    {
        m.vertices.push_back({corners[i], n, uvs[i]});
    }
    // Make the winding counter-clockwise when seen from outside.
    const bool ccw = glm::dot(glm::cross(corners[1] - corners[0], corners[2] - corners[0]), n) > 0.0f;
    if (ccw)
    {
        m.indices.insert(m.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }
    else
    {
        m.indices.insert(m.indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
    }
}

SDL_GPUShader* LoadShader(SDL_GPUDevice* device, const std::filesystem::path& file, SDL_GPUShaderStage stage,
                          SDL_GPUShaderFormat format, const char* entry, Uint32 samplers, Uint32 uniforms,
                          std::string* error)
{
    size_t size = 0;
    const SdlMemory code(SDL_LoadFile(file.string().c_str(), &size));
    if (!code)
    {
        *error = "cannot read shader " + file.string() + ": " + SDL_GetError();
        return nullptr;
    }
    SDL_GPUShaderCreateInfo info{};
    info.code = static_cast<const Uint8*>(code.get());
    info.code_size = size;
    info.entrypoint = entry;
    info.format = format;
    info.stage = stage;
    info.num_samplers = samplers;
    info.num_uniform_buffers = uniforms;
    SDL_GPUShader* shader = SDL_CreateGPUShader(device, &info);
    if (!shader)
    {
        *error = "cannot create shader " + file.string() + ": " + SDL_GetError();
    }
    return shader;
}

} // namespace

MeshData MakeSphere(int segments, int rings)
{
    MeshData m;
    for (int r = 0; r <= rings; ++r)
    {
        const float v = static_cast<float>(r) / static_cast<float>(rings);
        const float phi = v * glm::pi<float>();
        for (int s = 0; s <= segments; ++s)
        {
            const float u = static_cast<float>(s) / static_cast<float>(segments);
            const float theta = u * glm::two_pi<float>();
            const glm::vec3 n{std::sin(phi) * std::cos(theta), std::cos(phi), std::sin(phi) * std::sin(theta)};
            m.vertices.push_back({n * 0.5f, n, {u, v}});
        }
    }
    const auto row = static_cast<std::uint32_t>(segments + 1);
    for (int r = 0; r < rings; ++r)
    {
        for (int s = 0; s < segments; ++s)
        {
            const std::uint32_t a = static_cast<std::uint32_t>(r) * row + static_cast<std::uint32_t>(s);
            const std::uint32_t b = a + row;
            m.indices.insert(m.indices.end(), {a, a + 1, b, a + 1, b + 1, b});
        }
    }
    GenerateTangents(m);
    return m;
}

MeshData MakeBeamTube(int segments, int rings)
{
    MeshData m;
    rings = std::max(rings, 1);
    for (int s = 0; s <= segments; ++s)
    {
        const float u = static_cast<float>(s) / static_cast<float>(segments);
        const float a = u * glm::two_pi<float>();
        const glm::vec3 n{std::cos(a), std::sin(a), 0.0f};
        for (int r = 0; r <= rings; ++r)
        {
            const float v = static_cast<float>(r) / static_cast<float>(rings);
            m.vertices.push_back({n * 0.5f + glm::vec3(0, 0, v - 0.5f), n, {u, v}});
        }
    }
    const auto column = static_cast<std::uint32_t>(rings + 1);
    for (int s = 0; s < segments; ++s)
    {
        for (int r = 0; r < rings; ++r)
        {
            const std::uint32_t a = static_cast<std::uint32_t>(s) * column + static_cast<std::uint32_t>(r);
            const std::uint32_t b = a + column;
            m.indices.insert(m.indices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    }
    GenerateTangents(m);
    return m;
}

MeshData MakeShieldArc(float arcDegrees, float lowDegrees, float highDegrees)
{
    MeshData m;
    const int columns = std::max(8, static_cast<int>(arcDegrees / 4.0f));
    const int rows = std::max(6, static_cast<int>((highDegrees - lowDegrees) / 4.0f));
    for (int r = 0; r <= rows; ++r)
    {
        const float v = static_cast<float>(r) / static_cast<float>(rows);
        const float pitch = glm::radians(glm::mix(highDegrees, lowDegrees, v));
        for (int c = 0; c <= columns; ++c)
        {
            const float u = static_cast<float>(c) / static_cast<float>(columns);
            const float yaw = glm::radians((u - 0.5f) * arcDegrees);
            const glm::vec3 n{std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
            m.vertices.push_back({n, n, {u, v}});
        }
    }
    const auto row = static_cast<std::uint32_t>(columns + 1);
    for (int r = 0; r < rows; ++r)
    {
        for (int c = 0; c < columns; ++c)
        {
            const std::uint32_t a = static_cast<std::uint32_t>(r) * row + static_cast<std::uint32_t>(c);
            const std::uint32_t b = a + row;
            m.indices.insert(m.indices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    }
    GenerateTangents(m);
    return m;
}

MeshData MakeCube()
{
    MeshData m;
    const glm::vec3 x{0.5f, 0, 0}, y{0, 0.5f, 0}, z{0, 0, 0.5f};
    AddFace(m, {1, 0, 0}, z, y, x);
    AddFace(m, {-1, 0, 0}, z, y, -x);
    AddFace(m, {0, 1, 0}, x, z, y);
    AddFace(m, {0, -1, 0}, x, z, -y);
    AddFace(m, {0, 0, 1}, x, y, z);
    AddFace(m, {0, 0, -1}, x, y, -z);
    GenerateTangents(m);
    return m;
}

namespace
{

// One flat-shaded triangle, wound counter-clockwise seen from outside.
void AddTriangle(MeshData& m, glm::vec3 n, glm::vec3 a, glm::vec3 b, glm::vec3 c)
{
    const auto base = static_cast<std::uint32_t>(m.vertices.size());
    m.vertices.push_back({a, n});
    m.vertices.push_back({b, n});
    m.vertices.push_back({c, n});
    if (glm::dot(glm::cross(b - a, c - a), n) > 0.0f)
    {
        m.indices.insert(m.indices.end(), {base, base + 1, base + 2});
    }
    else
    {
        m.indices.insert(m.indices.end(), {base, base + 2, base + 1});
    }
}

} // namespace

MeshData MakeWedge()
{
    MeshData m;
    const glm::vec3 x{0.5f, 0, 0}, y{0, 0.5f, 0}, z{0, 0, 0.5f};
    AddFace(m, {0, -1, 0}, x, z, -y); // bottom
    AddFace(m, {0, 0, 1}, x, y, z);   // high end
    const glm::vec3 lowL = -x - y - z, lowR = x - y - z, highL = -x + y + z, highR = x + y + z;
    const glm::vec3 slope = glm::normalize(glm::vec3(0, 1, -1));
    AddTriangle(m, slope, lowL, lowR, highR);
    AddTriangle(m, slope, lowL, highR, highL);
    for (const float side : {-1.0f, 1.0f})
    {
        const glm::vec3 n{side, 0, 0};
        AddTriangle(m, n, side * x - y - z, side * x - y + z, side * x + y + z);
    }
    GenerateTangents(m);
    return m;
}

MeshData MakeCylinder(int segments)
{
    MeshData m;
    const float r = 0.5f, h = 0.5f;
    auto point = [&](int i)
    {
        const float a = glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(segments);
        return glm::vec2(std::sin(a), std::cos(a));
    };
    for (int i = 0; i < segments; ++i)
    {
        const glm::vec2 p0 = point(i), p1 = point(i + 1);
        // Side: smooth normals.
        const auto base = static_cast<std::uint32_t>(m.vertices.size());
        const float u0 = static_cast<float>(i) / static_cast<float>(segments);
        const float u1 = static_cast<float>(i + 1) / static_cast<float>(segments);
        m.vertices.push_back({{p0.x * r, -h, p0.y * r}, {p0.x, 0, p0.y}, {u0, 1}});
        m.vertices.push_back({{p1.x * r, -h, p1.y * r}, {p1.x, 0, p1.y}, {u1, 1}});
        m.vertices.push_back({{p1.x * r, h, p1.y * r}, {p1.x, 0, p1.y}, {u1, 0}});
        m.vertices.push_back({{p0.x * r, h, p0.y * r}, {p0.x, 0, p0.y}, {u0, 0}});
        const glm::vec3 a = m.vertices[base].position, b = m.vertices[base + 1].position,
                        c = m.vertices[base + 2].position;
        const glm::vec3 out{(p0.x + p1.x) * 0.5f, 0, (p0.y + p1.y) * 0.5f};
        if (glm::dot(glm::cross(b - a, c - a), out) > 0.0f)
        {
            m.indices.insert(m.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        }
        else
        {
            m.indices.insert(m.indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
        }
        // Caps.
        AddTriangle(m, {0, 1, 0}, {0, h, 0}, {p0.x * r, h, p0.y * r}, {p1.x * r, h, p1.y * r});
        AddTriangle(m, {0, -1, 0}, {0, -h, 0}, {p0.x * r, -h, p0.y * r}, {p1.x * r, -h, p1.y * r});
    }
    GenerateTangents(m);
    return m;
}

MeshData MakeGroundPlane(float halfSize)
{
    MeshData m;
    AddFace(m, {0, 1, 0}, {halfSize, 0, 0}, {0, 0, halfSize}, {0, 0, 0});
    GenerateTangents(m);
    return m;
}

Renderer::~Renderer()
{
    Shutdown();
}

bool Renderer::Init(SDL_Window* window, const std::filesystem::path& shaderDir, std::string* error)
{
    m_window = window;
#ifdef TG_DEBUG_BUILD
    constexpr bool DEBUG_DEVICE = true;
#else
    constexpr bool DEBUG_DEVICE = false;
#endif
    m_device = SDL_CreateGPUDevice(SHADER_FORMATS, DEBUG_DEVICE, nullptr);
    if (!m_device || !SDL_ClaimWindowForGPUDevice(m_device, window))
    {
        *error = std::string("SDL_GPU device: ") + SDL_GetError();
        return false;
    }

    // For bug reports: many a rendering fault is one card's or one driver's.
    const SDL_PropertiesID gpu = SDL_GetGPUDeviceProperties(m_device);
    TG_INFO("graphics card: {} (driver {} {})", SDL_GetStringProperty(gpu, SDL_PROP_GPU_DEVICE_NAME_STRING, "unknown"),
            SDL_GetStringProperty(gpu, SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, ""),
            SDL_GetStringProperty(gpu, SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING, ""));

    // Shaders: DXIL on Direct3D 12, SPIR-V on Vulkan, WGSL in a browser.
    const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(m_device);
    const bool dxil = (formats & SDL_GPU_SHADERFORMAT_DXIL) != 0;
    const SDL_GPUShaderFormat format = WEBGPU ? SHADER_FORMATS
                                       : dxil ? SDL_GPU_SHADERFORMAT_DXIL
                                              : SDL_GPU_SHADERFORMAT_SPIRV;
    const std::string ext = WEBGPU ? "wgsl" : dxil ? "dxil" : "spv";
    // name, stage, samplers, uniform buffers
    struct ShaderSpec
    {
        const char* file;
        SDL_GPUShaderStage stage;
        Uint32 samplers;
        Uint32 uniforms;
    };
    const ShaderSpec specs[] = {
        {"world.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 1},
        {"world.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, WORLD_SAMPLERS, 3},
        {"tonemap.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0},
        {"tonemap.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1},
        {"sky.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0},
        {"sky.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 1},
        {"shadow.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 1},
        {"shadow.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0},
        {"overlay.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 1},
        {"overlay.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0},
        {"ssao.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0},
        {"ssao.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1},
        {"aoblur.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0},
        {"aoblur.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1},
        {"aoapply.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0},
        {"aoapply.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1},
        {"decal.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 1},
        {"decal.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 2},
        {"bloomdown.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0},
        {"bloomdown.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1},
        {"bloomup.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0},
        {"bloomup.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1},
        {"fxaa.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0},
        {"fxaa.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1},
    };
    constexpr std::size_t SHADERS = std::size(specs);
    SDL_GPUShader* shaders[SHADERS] = {};
    const auto releaseShaders = [&]
    {
        for (SDL_GPUShader* sh : shaders)
        {
            if (sh)
            {
                SDL_ReleaseGPUShader(m_device, sh);
            }
        }
    };
    for (std::size_t i = 0; i < SHADERS; ++i)
    {
        const ShaderSpec& sp = specs[i];
        shaders[i] =
            LoadShader(m_device, shaderDir / (std::string(sp.file) + "." + ext), sp.stage, format,
                       sp.stage == SDL_GPU_SHADERSTAGE_VERTEX ? "VSMain" : "PSMain", sp.samplers, sp.uniforms, error);
        if (!shaders[i])
        {
            releaseShaders();
            return false;
        }
    }

    // The depth buffer is read back too (SSAO, decals).
    m_depthFormat = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    for (const SDL_GPUTextureFormat f : {SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTUREFORMAT_D24_UNORM})
    {
        if (SDL_GPUTextureSupportsFormat(m_device, f, SDL_GPU_TEXTURETYPE_2D,
                                         SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER))
        {
            m_depthFormat = f;
            break;
        }
    }
    // The shadow atlas is sampled as well as drawn into.
    m_shadowFormat =
        SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTURETYPE_2D,
                                     SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER)
            ? SDL_GPU_TEXTUREFORMAT_D32_FLOAT
            : SDL_GPU_TEXTUREFORMAT_D16_UNORM;

    // Slot 0: the mesh's vertices; slot 1: one Instance per copy drawn.
    SDL_GPUVertexBufferDescription vertexBuffers[2]{};
    vertexBuffers[0].slot = 0;
    vertexBuffers[0].pitch = sizeof(Vertex);
    vertexBuffers[0].input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    vertexBuffers[1].slot = 1;
    vertexBuffers[1].pitch = sizeof(Instance);
    vertexBuffers[1].input_rate = SDL_GPU_VERTEXINPUTRATE_INSTANCE;
    SDL_GPUVertexAttribute attributes[11]{};
    attributes[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(Vertex, position)};
    attributes[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(Vertex, normal)};
    attributes[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(Vertex, uv)};
    attributes[3] = {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Vertex, tangent)};
    for (Uint32 column = 0; column < 4; ++column)
    {
        attributes[4 + column] = {4 + column, 1, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
                                  static_cast<Uint32>(offsetof(Instance, model) + column * sizeof(glm::vec4))};
    }
    attributes[8] = {8, 1, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Instance, color)};
    attributes[9] = {9, 1, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Instance, params)};
    attributes[10] = {10, 1, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Instance, extra)};

    // The world: into the HDR target, depth tested.
    SDL_GPUColorTargetDescription colorTarget{};
    colorTarget.format = HDR_FORMAT;
    SDL_GPUGraphicsPipelineCreateInfo info{};
    info.vertex_shader = shaders[0];
    info.fragment_shader = shaders[1];
    info.vertex_input_state.vertex_buffer_descriptions = vertexBuffers;
    info.vertex_input_state.num_vertex_buffers = 2;
    info.vertex_input_state.vertex_attributes = attributes;
    info.vertex_input_state.num_vertex_attributes = 11;
    info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_BACK;
    info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    info.depth_stencil_state.enable_depth_test = true;
    info.depth_stencil_state.enable_depth_write = true;
    info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS;
    info.target_info.color_target_descriptions = &colorTarget;
    info.target_info.num_color_targets = 1;
    info.target_info.depth_stencil_format = static_cast<SDL_GPUTextureFormat>(m_depthFormat);
    info.target_info.has_depth_stencil_target = true;
    m_worldPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &info);

    // Transparent world geometry: depth tested but not written, blended, both sides.
    info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    info.depth_stencil_state.enable_depth_write = false;
    colorTarget.blend_state.enable_blend = true;
    colorTarget.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    colorTarget.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    colorTarget.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
    colorTarget.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    colorTarget.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    colorTarget.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    m_transparentPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &info);

    // The sky: behind everything, no depth test or write, no vertex buffers.
    {
        SDL_GPUGraphicsPipelineCreateInfo sky{};
        SDL_GPUColorTargetDescription hdrTarget{};
        hdrTarget.format = HDR_FORMAT;
        sky.vertex_shader = shaders[4];
        sky.fragment_shader = shaders[5];
        sky.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        sky.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        sky.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        sky.target_info.color_target_descriptions = &hdrTarget;
        sky.target_info.num_color_targets = 1;
        sky.target_info.depth_stencil_format = static_cast<SDL_GPUTextureFormat>(m_depthFormat);
        sky.target_info.has_depth_stencil_target = true;
        m_skyPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &sky);
    }

    // Shadow casters: depth only into the atlas, biased against acne; both
    // sides, so open meshes still cast.
    {
        SDL_GPUGraphicsPipelineCreateInfo shadow = info;
        shadow.vertex_shader = shaders[6];
        shadow.fragment_shader = shaders[7];
        shadow.rasterizer_state = {};
        shadow.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        shadow.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        shadow.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        shadow.rasterizer_state.enable_depth_bias = true;
        shadow.rasterizer_state.depth_bias_constant_factor = 1.0f;
        shadow.rasterizer_state.depth_bias_slope_factor = 2.0f;
        shadow.depth_stencil_state = {};
        shadow.depth_stencil_state.enable_depth_test = true;
        shadow.depth_stencil_state.enable_depth_write = true;
        shadow.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_LESS;
        shadow.target_info = {};
        shadow.target_info.num_color_targets = 0;
        shadow.target_info.depth_stencil_format = static_cast<SDL_GPUTextureFormat>(m_shadowFormat);
        shadow.target_info.has_depth_stencil_target = true;
        m_shadowPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &shadow);
    }

    // HUD rectangles: on the window after tone mapping, no depth, blended.
    info.vertex_shader = shaders[8];
    info.fragment_shader = shaders[9];
    colorTarget.format = SDL_GetGPUSwapchainTextureFormat(m_device, window);
    info.depth_stencil_state.enable_depth_test = false;
    info.target_info.has_depth_stencil_target = false;
    info.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_INVALID;
    m_overlayPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &info);

    // Tone mapping: one full-window triangle, no vertex buffers.
    SDL_GPUGraphicsPipelineCreateInfo tonemap{};
    SDL_GPUColorTargetDescription windowTarget{};
    windowTarget.format = colorTarget.format;
    tonemap.vertex_shader = shaders[2];
    tonemap.fragment_shader = shaders[3];
    tonemap.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    tonemap.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    tonemap.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    tonemap.target_info.color_target_descriptions = &windowTarget;
    tonemap.target_info.num_color_targets = 1;
    m_tonemapPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &tonemap);
    m_swapchainFormat = windowTarget.format;

    // Post-processing: one full-target triangle each, no vertex buffers.
    const auto fullscreen = [&](std::size_t vs, SDL_GPUTextureFormat format, const SDL_GPUColorTargetBlendState& blend)
    {
        SDL_GPUGraphicsPipelineCreateInfo p = tonemap;
        SDL_GPUColorTargetDescription target{};
        target.format = format;
        target.blend_state = blend;
        p.vertex_shader = shaders[vs];
        p.fragment_shader = shaders[vs + 1];
        p.target_info.color_target_descriptions = &target;
        return SDL_CreateGPUGraphicsPipeline(m_device, &p);
    };
    const SDL_GPUColorTargetBlendState opaqueBlend{};
    SDL_GPUColorTargetBlendState multiply{};
    multiply.enable_blend = true;
    multiply.src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_COLOR;
    multiply.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
    multiply.color_blend_op = SDL_GPU_BLENDOP_ADD;
    multiply.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
    multiply.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    multiply.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    SDL_GPUColorTargetBlendState additive = multiply;
    additive.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    additive.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    m_ssaoPipeline = fullscreen(10, SDL_GPU_TEXTUREFORMAT_R8_UNORM, opaqueBlend);
    m_aoBlurPipeline = fullscreen(12, SDL_GPU_TEXTUREFORMAT_R8_UNORM, opaqueBlend);
    m_aoApplyPipeline = fullscreen(14, HDR_FORMAT, multiply);
    m_bloomDownPipeline = fullscreen(18, HDR_FORMAT, opaqueBlend);
    m_bloomUpPipeline = fullscreen(20, HDR_FORMAT, additive);
    m_fxaaPipeline = fullscreen(22, windowTarget.format, opaqueBlend);

    // Decals: cubes over the lit scene, read from the depth buffer instead of
    // tested against it; their back faces, so they draw with the camera inside.
    {
        SDL_GPUGraphicsPipelineCreateInfo decal = info;
        SDL_GPUColorTargetDescription target{};
        target.format = HDR_FORMAT;
        target.blend_state.enable_blend = true;
        target.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        target.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        target.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        target.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
        target.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        target.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        decal.vertex_shader = shaders[16];
        decal.fragment_shader = shaders[17];
        decal.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_FRONT;
        decal.depth_stencil_state = {};
        decal.target_info = {};
        decal.target_info.color_target_descriptions = &target;
        decal.target_info.num_color_targets = 1;
        m_decalPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &decal);
    }

    releaseShaders();
    if (!m_worldPipeline || !m_overlayPipeline || !m_transparentPipeline || !m_tonemapPipeline || !m_skyPipeline ||
        !m_shadowPipeline || !m_ssaoPipeline || !m_aoBlurPipeline || !m_aoApplyPipeline || !m_decalPipeline ||
        !m_bloomDownPipeline || !m_bloomUpPipeline || !m_fxaaPipeline)
    {
        *error = std::string("pipeline creation failed: ") + SDL_GetError();
        return false;
    }

    SDL_GPUSamplerCreateInfo sampler{};
    sampler.min_filter = SDL_GPU_FILTER_LINEAR;
    sampler.mag_filter = SDL_GPU_FILTER_LINEAR;
    sampler.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
    sampler.address_mode_u = sampler.address_mode_v = sampler.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    sampler.max_lod = 1000.0f;
    sampler.enable_anisotropy = true;
    sampler.max_anisotropy = 8.0f;
    m_materialSampler = SDL_CreateGPUSampler(m_device, &sampler);
    sampler.enable_anisotropy = false;
    sampler.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sampler.address_mode_u = sampler.address_mode_v = sampler.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler.max_lod = 0.0f;
    m_clampSampler = SDL_CreateGPUSampler(m_device, &sampler);
    sampler.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
    sampler.max_lod = 1000.0f;
    m_environmentSampler = SDL_CreateGPUSampler(m_device, &sampler);
    sampler.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sampler.max_lod = 0.0f;
    sampler.enable_compare = !WEBGPU; // SDL's WebGPU backend can't bind one; world.hlsl compares by hand there
    sampler.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL; // lit where the point is no deeper than the map
    m_shadowSampler = SDL_CreateGPUSampler(m_device, &sampler);
    sampler.enable_compare = false;
    sampler.min_filter = sampler.mag_filter = SDL_GPU_FILTER_NEAREST;
    m_pointSampler = SDL_CreateGPUSampler(m_device, &sampler);
    if (!m_materialSampler || !m_clampSampler || !m_environmentSampler || !m_shadowSampler || !m_pointSampler)
    {
        *error = std::string("sampler creation failed: ") + SDL_GetError();
        return false;
    }

    // What a material without a texture samples: the factor alone.
    const std::uint8_t white[4] = {255, 255, 255, 255}, flat[4] = {128, 128, 255, 255}, black[4] = {0, 0, 0, 255};
    m_black = CreateTexture(black, 1, 1, false);
    m_white = CreateTexture(white, 1, 1, false);
    m_whiteSrgb = CreateTexture(white, 1, 1, true);
    m_flatNormal = CreateTexture(flat, 1, 1, false);
    if (m_white == INVALID_TEXTURE || m_whiteSrgb == INVALID_TEXTURE || m_flatNormal == INVALID_TEXTURE ||
        m_black == INVALID_TEXTURE)
    {
        *error = std::string("default textures: ") + SDL_GetError();
        return false;
    }
    m_materials.clear();
    CreateMaterial(PbrMaterial{}); // DEFAULT_MATERIAL

    // Unit quad (0..1 in XY) for HUD rectangles.
    MeshData quad;
    quad.vertices = {{{0, 0, 0}, {0, 0, 1}}, {{1, 0, 0}, {0, 0, 1}}, {{1, 1, 0}, {0, 0, 1}}, {{0, 1, 0}, {0, 0, 1}}};
    quad.indices = {0, 1, 2, 0, 2, 3};
    m_quad = CreateMesh(quad);
    m_cube = CreateMesh(MakeCube());
    return m_quad != INVALID_MESH && m_cube != INVALID_MESH;
}

void Renderer::Shutdown()
{
    if (!m_device)
    {
        return;
    }
    SDL_WaitForGPUIdle(m_device);
    for (const GpuMesh& m : m_meshes)
    {
        SDL_ReleaseGPUBuffer(m_device, m.vertices);
        SDL_ReleaseGPUBuffer(m_device, m.indices);
    }
    m_meshes.clear();
    for (SDL_GPUTexture* t : m_textures)
    {
        SDL_ReleaseGPUTexture(m_device, t);
    }
    m_textures.clear();
    m_materials.clear();
    if (m_instanceBuffer)
    {
        SDL_ReleaseGPUBuffer(m_device, m_instanceBuffer);
    }
    if (m_instanceTransfer)
    {
        SDL_ReleaseGPUTransferBuffer(m_device, m_instanceTransfer);
    }
    m_instanceBuffer = nullptr;
    m_instanceTransfer = nullptr;
    m_instanceCapacity = 0;
    for (SDL_GPUTexture* t : {m_depth, m_hdr, m_shadowMap, m_environment, m_ao, m_aoBlur, m_ldr})
    {
        if (t)
        {
            SDL_ReleaseGPUTexture(m_device, t);
        }
    }
    for (SDL_GPUTexture* t : m_bloom)
    {
        SDL_ReleaseGPUTexture(m_device, t);
    }
    m_bloom.clear();
    for (SDL_GPUSampler* s : {m_materialSampler, m_clampSampler, m_environmentSampler, m_shadowSampler, m_pointSampler})
    {
        if (s)
        {
            SDL_ReleaseGPUSampler(m_device, s);
        }
    }
    for (SDL_GPUGraphicsPipeline* p :
         {m_worldPipeline, m_overlayPipeline, m_transparentPipeline, m_tonemapPipeline, m_skyPipeline, m_shadowPipeline,
          m_ssaoPipeline, m_aoBlurPipeline, m_aoApplyPipeline, m_decalPipeline, m_bloomDownPipeline, m_bloomUpPipeline,
          m_fxaaPipeline})
    {
        if (p)
        {
            SDL_ReleaseGPUGraphicsPipeline(m_device, p);
        }
    }
    if (m_window)
    {
        SDL_ReleaseWindowFromGPUDevice(m_device, m_window);
    }
    SDL_DestroyGPUDevice(m_device);
    m_device = nullptr;
    m_depth = m_hdr = m_shadowMap = m_environment = m_ao = m_aoBlur = m_ldr = nullptr;
    m_targetWidth = m_targetHeight = 0;
    m_shadowMapSize = m_shadowCascades = m_environmentLevels = 0;
    m_skyBuiltFor = glm::vec3(-1.0f);
    m_materialSampler = m_clampSampler = m_environmentSampler = m_shadowSampler = m_pointSampler = nullptr;
    m_worldPipeline = m_overlayPipeline = m_transparentPipeline = m_tonemapPipeline = nullptr;
    m_skyPipeline = m_shadowPipeline = nullptr;
    m_ssaoPipeline = m_aoBlurPipeline = m_aoApplyPipeline = m_decalPipeline = nullptr;
    m_bloomDownPipeline = m_bloomUpPipeline = m_fxaaPipeline = nullptr;
    m_white = m_whiteSrgb = m_flatNormal = m_black = INVALID_TEXTURE;
    m_quad = m_cube = INVALID_MESH;
}

const char* Renderer::BackendName() const
{
    return m_device ? SDL_GetGPUDeviceDriver(m_device) : "none";
}

glm::ivec2 Renderer::PixelSize() const
{
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(m_window, &w, &h);
    return {w, h};
}

MeshId Renderer::CreateMesh(const MeshData& data)
{
    if (data.vertices.empty() || data.indices.empty())
    {
        return INVALID_MESH;
    }

    const auto vbSize = static_cast<Uint32>(data.vertices.size() * sizeof(Vertex));
    const auto ibSize = static_cast<Uint32>(data.indices.size() * sizeof(std::uint32_t));

    GpuMesh mesh;
    SDL_GPUBufferCreateInfo bufferInfo{};
    bufferInfo.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    bufferInfo.size = vbSize;
    mesh.vertices = SDL_CreateGPUBuffer(m_device, &bufferInfo);
    bufferInfo.usage = SDL_GPU_BUFFERUSAGE_INDEX;
    bufferInfo.size = ibSize;
    mesh.indices = SDL_CreateGPUBuffer(m_device, &bufferInfo);
    mesh.indexCount = static_cast<std::uint32_t>(data.indices.size());

    SDL_GPUTransferBufferCreateInfo transferInfo{};
    transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    transferInfo.size = vbSize + ibSize;
    SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(m_device, &transferInfo);
    if (!mesh.vertices || !mesh.indices || !transfer)
    {
        TG_ERROR("mesh upload failed: {}", SDL_GetError());
        SDL_ReleaseGPUBuffer(m_device, mesh.vertices);
        SDL_ReleaseGPUBuffer(m_device, mesh.indices);
        SDL_ReleaseGPUTransferBuffer(m_device, transfer);
        return INVALID_MESH;
    }

    auto* mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(m_device, transfer, false));
    std::memcpy(mapped, data.vertices.data(), vbSize);
    std::memcpy(mapped + vbSize, data.indices.data(), ibSize);
    SDL_UnmapGPUTransferBuffer(m_device, transfer);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(m_device);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTransferBufferLocation src{transfer, 0};
    SDL_GPUBufferRegion dst{mesh.vertices, 0, vbSize};
    SDL_UploadToGPUBuffer(copy, &src, &dst, false);
    src.offset = vbSize;
    dst = {mesh.indices, 0, ibSize};
    SDL_UploadToGPUBuffer(copy, &src, &dst, false);
    SDL_EndGPUCopyPass(copy);
    SDL_SubmitGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(m_device, transfer);

    glm::vec3 lo(data.vertices[0].position), hi(lo);
    for (const Vertex& v : data.vertices)
    {
        lo = glm::min(lo, v.position);
        hi = glm::max(hi, v.position);
    }
    mesh.boundsCenter = (lo + hi) * 0.5f;
    for (const Vertex& v : data.vertices)
    {
        mesh.boundsRadius = std::max(mesh.boundsRadius, glm::length(v.position - mesh.boundsCenter));
    }

    m_meshes.push_back(mesh);
    return static_cast<MeshId>(m_meshes.size() - 1);
}

TextureId Renderer::CreateTexture(const std::uint8_t* rgba, int width, int height, bool srgb)
{
    if (!rgba || width <= 0 || height <= 0)
    {
        return INVALID_TEXTURE;
    }
    const SDL_GPUTextureFormat format =
        srgb ? SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    // Mipmaps are generated on the GPU, which renders into each level.
    const bool mipmaps = SDL_GPUTextureSupportsFormat(m_device, format, SDL_GPU_TEXTURETYPE_2D,
                                                      SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
    Uint32 levels = 1;
    if (mipmaps)
    {
        for (int size = std::max(width, height); size > 1; size /= 2)
        {
            ++levels;
        }
    }
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = format;
    info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | (levels > 1 ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : 0);
    info.width = static_cast<Uint32>(width);
    info.height = static_cast<Uint32>(height);
    info.layer_count_or_depth = 1;
    info.num_levels = levels;
    info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    SDL_GPUTexture* texture = SDL_CreateGPUTexture(m_device, &info);

    const auto bytes = static_cast<Uint32>(width) * static_cast<Uint32>(height) * 4;
    SDL_GPUTransferBufferCreateInfo transferInfo{};
    transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    transferInfo.size = bytes;
    SDL_GPUTransferBuffer* transfer = texture ? SDL_CreateGPUTransferBuffer(m_device, &transferInfo) : nullptr;
    if (!texture || !transfer)
    {
        TG_ERROR("texture upload failed: {}", SDL_GetError());
        if (texture)
        {
            SDL_ReleaseGPUTexture(m_device, texture);
        }
        return INVALID_TEXTURE;
    }
    void* mapped = SDL_MapGPUTransferBuffer(m_device, transfer, false);
    std::memcpy(mapped, rgba, bytes);
    SDL_UnmapGPUTransferBuffer(m_device, transfer);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(m_device);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureTransferInfo src{};
    src.transfer_buffer = transfer;
    SDL_GPUTextureRegion dst{};
    dst.texture = texture;
    dst.w = static_cast<Uint32>(width);
    dst.h = static_cast<Uint32>(height);
    dst.d = 1;
    SDL_UploadToGPUTexture(copy, &src, &dst, false);
    SDL_EndGPUCopyPass(copy);
    if (levels > 1)
    {
        SDL_GenerateMipmapsForGPUTexture(cmd, texture);
    }
    SDL_SubmitGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(m_device, transfer);

    m_textures.push_back(texture);
    return static_cast<TextureId>(m_textures.size() - 1);
}

MaterialId Renderer::CreateMaterial(const PbrMaterial& material)
{
    m_materials.push_back(material);
    return static_cast<MaterialId>(m_materials.size() - 1);
}

void Renderer::UpdateMaterial(MaterialId id, const PbrMaterial& material)
{
    if (id != DEFAULT_MATERIAL && id < m_materials.size())
    {
        m_materials[id] = material;
    }
}

void Renderer::BindMaterial(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, MaterialId id)
{
    const PbrMaterial& m = m_materials[id < m_materials.size() ? id : DEFAULT_MATERIAL];
    const auto texture = [&](TextureId t, TextureId fallback)
    {
        return m_textures[t < m_textures.size() ? t : fallback];
    };
    const SDL_GPUTextureSamplerBinding bindings[MATERIAL_SAMPLERS] = {
        {texture(m.baseColorTexture, m_whiteSrgb), m_materialSampler},
        {texture(m.metallicRoughnessTexture, m_white), m_materialSampler},
        {texture(m.normalTexture, m_flatNormal), m_materialSampler},
        {texture(m.occlusionTexture, m_white), m_materialSampler},
        {texture(m.emissiveTexture, m_whiteSrgb), m_materialSampler},
    };
    SDL_BindGPUFragmentSamplers(pass, 0, bindings, MATERIAL_SAMPLERS);
    const MaterialUniforms u{m.baseColor, glm::vec4(m.emissive, m.normalScale),
                             glm::vec4(m.metallic, m.roughness, m.occlusionStrength, m.teamPaint)};
    SDL_PushGPUFragmentUniformData(cmd, 1, &u, sizeof(u));
}

void Renderer::DrawMesh(MeshId mesh, const glm::mat4& model, const glm::vec4& color, Material material,
                        float gridCellSize, MaterialId surface, float teamMask, glm::vec2 uvOffset)
{
    if (mesh >= m_meshes.size())
    {
        return;
    }
    if (surface >= m_materials.size())
    {
        surface = DEFAULT_MATERIAL;
    }
    // A see-through material (base colour alpha below 1) is drawn with the transparent ones.
    if (color.a < 1.0f || m_materials[surface].baseColor.a < 1.0f)
    {
        m_transparent.push_back({mesh, model, color, material, gridCellSize, surface, teamMask, uvOffset});
    }
    else
    {
        m_draws.push_back({mesh, model, color, material, gridCellSize, surface, teamMask, uvOffset});
    }
}

std::pair<glm::vec3, float> Renderer::MeshBounds(MeshId mesh) const
{
    if (mesh >= m_meshes.size())
    {
        return {glm::vec3(0.0f), 0.0f};
    }
    return {m_meshes[mesh].boundsCenter, m_meshes[mesh].boundsRadius};
}

void Renderer::DrawRect(glm::vec2 minPx, glm::vec2 maxPx, const glm::vec4& color)
{
    m_rects.push_back({minPx, {maxPx.x - minPx.x, 0.0f}, {0.0f, maxPx.y - minPx.y}, color, m_currentClip});
}

void Renderer::DrawQuad(glm::vec2 originPx, glm::vec2 uPx, glm::vec2 vPx, const glm::vec4& color)
{
    m_rects.push_back({originPx, uPx, vPx, color, m_currentClip});
}

void Renderer::SetClip(glm::vec2 minPx, glm::vec2 maxPx)
{
    m_clips.push_back({minPx, maxPx});
    m_currentClip = static_cast<int>(m_clips.size()) - 1;
}

void Renderer::ClearClip()
{
    m_currentClip = -1;
}

bool Renderer::UploadInstances(SDL_GPUCommandBuffer* cmd)
{
    if (m_instances.empty())
    {
        return true;
    }
    const auto bytes = static_cast<Uint32>(m_instances.size() * sizeof(Instance));
    if (bytes > m_instanceCapacity)
    {
        Uint32 capacity = std::max<Uint32>(m_instanceCapacity, 64 * 1024);
        while (capacity < bytes)
        {
            capacity *= 2;
        }
        // Released resources stay alive until the GPU has finished with them.
        if (m_instanceBuffer)
        {
            SDL_ReleaseGPUBuffer(m_device, m_instanceBuffer);
        }
        if (m_instanceTransfer)
        {
            SDL_ReleaseGPUTransferBuffer(m_device, m_instanceTransfer);
        }
        SDL_GPUBufferCreateInfo bufferInfo{};
        bufferInfo.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
        bufferInfo.size = capacity;
        m_instanceBuffer = SDL_CreateGPUBuffer(m_device, &bufferInfo);
        SDL_GPUTransferBufferCreateInfo transferInfo{};
        transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        transferInfo.size = capacity;
        m_instanceTransfer = SDL_CreateGPUTransferBuffer(m_device, &transferInfo);
        m_instanceCapacity = capacity;
        if (!m_instanceBuffer || !m_instanceTransfer)
        {
            TG_ERROR("instance buffer: {}", SDL_GetError());
            m_instanceCapacity = 0;
            return false;
        }
    }
    // Cycling gives a fresh buffer when the previous frame's is still in use.
    void* mapped = SDL_MapGPUTransferBuffer(m_device, m_instanceTransfer, true);
    if (!mapped)
    {
        TG_ERROR("instance upload: {}", SDL_GetError());
        return false;
    }
    std::memcpy(mapped, m_instances.data(), bytes);
    SDL_UnmapGPUTransferBuffer(m_device, m_instanceTransfer);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    const SDL_GPUTransferBufferLocation src{m_instanceTransfer, 0};
    const SDL_GPUBufferRegion dst{m_instanceBuffer, 0, bytes};
    SDL_UploadToGPUBuffer(copy, &src, &dst, true);
    SDL_EndGPUCopyPass(copy);
    return true;
}

void Renderer::RequestGpuTiming()
{
    m_gpuProbe = !WEBGPU; // it waits for the GPU, which a browser does by spinning
}

bool Renderer::SetVsync(bool on)
{
    if (WEBGPU)
    {
        return true; // the browser says when to draw
    }
    // Immediate is the least delay; mailbox never tears. Either one doesn't wait.
    SDL_GPUPresentMode mode = SDL_GPU_PRESENTMODE_VSYNC;
    if (!on)
    {
        for (const SDL_GPUPresentMode choice : {SDL_GPU_PRESENTMODE_IMMEDIATE, SDL_GPU_PRESENTMODE_MAILBOX})
        {
            if (SDL_WindowSupportsGPUPresentMode(m_device, m_window, choice))
            {
                mode = choice;
                break;
            }
        }
    }
    if (!SDL_SetGPUSwapchainParameters(m_device, m_window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode))
    {
        TG_WARN("vertical sync: {}", SDL_GetError());
        return true;
    }
    return mode == SDL_GPU_PRESENTMODE_VSYNC;
}

bool Renderer::EnsureTargets(std::uint32_t width, std::uint32_t height)
{
    if (m_depth && m_hdr && m_targetWidth == width && m_targetHeight == height)
    {
        return true;
    }
    for (SDL_GPUTexture* t : {m_depth, m_hdr, m_ao, m_aoBlur, m_ldr})
    {
        if (t)
        {
            SDL_ReleaseGPUTexture(m_device, t);
        }
    }
    for (SDL_GPUTexture* t : m_bloom)
    {
        SDL_ReleaseGPUTexture(m_device, t);
    }
    m_bloom.clear();
    m_ao = m_aoBlur = m_ldr = nullptr;
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = static_cast<SDL_GPUTextureFormat>(m_depthFormat);
    info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    info.width = width;
    info.height = height;
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    m_depth = SDL_CreateGPUTexture(m_device, &info);
    info.format = HDR_FORMAT;
    info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    m_hdr = SDL_CreateGPUTexture(m_device, &info);
    info.format = static_cast<SDL_GPUTextureFormat>(m_swapchainFormat);
    m_ldr = SDL_CreateGPUTexture(m_device, &info);
    // Bloom: half size, then halving while it stays at least 8 pixels.
    info.format = HDR_FORMAT;
    for (int level = 1; level <= BLOOM_LEVELS; ++level)
    {
        info.width = std::max(width >> level, 1u);
        info.height = std::max(height >> level, 1u);
        if (level > 1 && std::min(info.width, info.height) < 8)
        {
            break;
        }
        m_bloom.push_back(SDL_CreateGPUTexture(m_device, &info));
    }
    info.format = SDL_GPU_TEXTUREFORMAT_R8_UNORM;
    info.width = std::max(width / 2, 1u);
    info.height = std::max(height / 2, 1u);
    m_ao = SDL_CreateGPUTexture(m_device, &info);
    m_aoBlur = SDL_CreateGPUTexture(m_device, &info);
    m_targetWidth = width;
    m_targetHeight = height;
    const bool bloomOk = std::all_of(m_bloom.begin(), m_bloom.end(),
                                     [](SDL_GPUTexture* t)
                                     {
                                         return t != nullptr;
                                     });
    return m_depth && m_hdr && m_ldr && m_ao && m_aoBlur && bloomOk;
}

bool Renderer::EnsureShadowMap(const ShadowSettings& settings)
{
    if (m_shadowMap && m_shadowMapSize == settings.mapSize && m_shadowCascades == settings.cascades)
    {
        return true;
    }
    if (m_shadowMap)
    {
        SDL_ReleaseGPUTexture(m_device, m_shadowMap);
    }
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = static_cast<SDL_GPUTextureFormat>(m_shadowFormat);
    info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    info.width = static_cast<Uint32>(settings.mapSize * settings.cascades);
    info.height = static_cast<Uint32>(settings.mapSize);
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    m_shadowMap = SDL_CreateGPUTexture(m_device, &info);
    m_shadowMapSize = m_shadowMap ? settings.mapSize : 0;
    m_shadowCascades = m_shadowMap ? settings.cascades : 0;
    if (!m_shadowMap)
    {
        TG_ERROR("shadow map ({}x{}): {}", info.width, info.height, SDL_GetError());
    }
    return m_shadowMap != nullptr;
}

bool Renderer::EnsureSky()
{
    if (m_environment && m_skyBuiltFor == skyColor && m_skyLightFor == lightDirection)
    {
        return true;
    }
    m_sky = MakeSky(skyColor, lightDirection);
    m_skyIrradiance = SkyIrradiance(m_sky);
    const SkyCube cube = PrefilterSky(m_sky, ENVIRONMENT_SIZE, ENVIRONMENT_LEVELS);

    if (!m_environment)
    {
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_CUBE;
        info.format = HDR_FORMAT;
        info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = info.height = ENVIRONMENT_SIZE;
        info.layer_count_or_depth = 6;
        info.num_levels = ENVIRONMENT_LEVELS;
        info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        m_environment = SDL_CreateGPUTexture(m_device, &info);
        if (!m_environment)
        {
            TG_ERROR("sky cube: {}", SDL_GetError());
            return false;
        }
        m_environmentLevels = ENVIRONMENT_LEVELS;
    }

    // Every face of every level, as half floats, in one transfer.
    std::vector<std::uint16_t> halves;
    for (const auto& level : cube.texels)
    {
        for (const auto& face : level)
        {
            for (const glm::vec4& t : face)
            {
                for (int c = 0; c < 4; ++c)
                {
                    halves.push_back(glm::packHalf1x16(t[c]));
                }
            }
        }
    }
    SDL_GPUTransferBufferCreateInfo transferInfo{};
    transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    transferInfo.size = static_cast<Uint32>(halves.size() * sizeof(std::uint16_t));
    SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(m_device, &transferInfo);
    if (!transfer)
    {
        TG_ERROR("sky cube upload: {}", SDL_GetError());
        return false;
    }
    std::memcpy(SDL_MapGPUTransferBuffer(m_device, transfer, false), halves.data(), transferInfo.size);
    SDL_UnmapGPUTransferBuffer(m_device, transfer);
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(m_device);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    Uint32 offset = 0;
    for (int level = 0; level < cube.levels; ++level)
    {
        for (int face = 0; face < 6; ++face)
        {
            const auto size = static_cast<Uint32>(std::max(ENVIRONMENT_SIZE >> level, 1));
            SDL_GPUTextureTransferInfo src{};
            src.transfer_buffer = transfer;
            src.offset = offset;
            SDL_GPUTextureRegion dst{};
            dst.texture = m_environment;
            dst.mip_level = static_cast<Uint32>(level);
            dst.layer = static_cast<Uint32>(face);
            dst.w = dst.h = size;
            dst.d = 1;
            SDL_UploadToGPUTexture(copy, &src, &dst, false);
            offset += size * size * 4 * static_cast<Uint32>(sizeof(std::uint16_t));
        }
    }
    SDL_EndGPUCopyPass(copy);
    SDL_SubmitGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(m_device, transfer);
    m_skyBuiltFor = skyColor;
    m_skyLightFor = lightDirection;
    return true;
}

bool Renderer::TakeGpuTimes(std::vector<std::pair<std::string_view, double>>& out)
{
    if (!m_gpuTimesReady)
    {
        return false;
    }
    out = m_gpuTimes;
    m_gpuTimesReady = false;
    return true;
}

bool Renderer::Render(const glm::mat4& viewProj, const glm::vec3& cameraPos)
{
    const auto endFrame = [&]
    {
        m_draws.clear();
        m_transparent.clear();
        m_rects.clear();
        m_clips.clear();
        m_lights.clear();
        m_decals.clear();
        m_currentClip = -1;
    };
    EnsureSky(); // before the frame's command buffer: it submits its own upload
    bool probe = m_gpuProbe;
    m_gpuProbe = false;
    // The window's command buffer: it holds the swapchain image, so it is
    // sent last. On a GPU-timing frame the work before it goes in others.
    SDL_GPUCommandBuffer* finalCmd = SDL_AcquireGPUCommandBuffer(m_device);
    if (!finalCmd)
    {
        TG_ERROR("SDL_AcquireGPUCommandBuffer: {}", SDL_GetError());
        endFrame();
        return false;
    }
    SDL_GPUTexture* swapchain = nullptr;
    Uint32 width = 0, height = 0;
    bool acquired = false;
    {
        // Waits while the GPU is still busy with earlier frames (a browser can't: the frame is skipped).
        const ProfileScope wait(m_profile, "render: wait for GPU");
        acquired = WEBGPU
                       ? SDL_AcquireGPUSwapchainTexture(finalCmd, m_window, &swapchain, &width, &height)
                       : SDL_WaitAndAcquireGPUSwapchainTexture(finalCmd, m_window, &swapchain, &width, &height);
    }
    if (!acquired)
    {
        TG_ERROR("swapchain: {}", SDL_GetError());
        SDL_CancelGPUCommandBuffer(finalCmd);
        endFrame();
        return false;
    }
    const ShadowSettings shadows = MakeShadowSettings(m_quality);
    if (!swapchain || !EnsureTargets(width, height) || !EnsureShadowMap(shadows) || !m_environment)
    {
        // Minimised or not ready: skip the frame.
        SDL_SubmitGPUCommandBuffer(finalCmd);
        endFrame();
        return true;
    }
    SDL_GPUCommandBuffer* cmd = finalCmd;
    if (probe)
    {
        SDL_WaitForGPUIdle(m_device); // start from an idle GPU, so each part's time is its own
        cmd = SDL_AcquireGPUCommandBuffer(m_device);
        if (!cmd)
        {
            cmd = finalCmd;
            probe = false;
        }
    }
    std::vector<std::pair<std::string_view, double>> gpuTimes;
    double timingWaitMs = 0.0;
    // On a timing frame: sends what is recorded so far, waits for the GPU to
    // finish it, and carries on in a new command buffer (or the window's).
    const auto gpuPart = [&](std::string_view name, bool last)
    {
        if (!probe)
        {
            return;
        }
        const auto start = std::chrono::steady_clock::now();
        SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
        if (fence)
        {
            SDL_WaitForGPUFences(m_device, true, &fence, 1);
            SDL_ReleaseGPUFence(m_device, fence);
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        gpuTimes.emplace_back(name, ms);
        timingWaitMs += ms;
        cmd = last ? finalCmd : SDL_AcquireGPUCommandBuffer(m_device);
        if (!cmd)
        {
            cmd = finalCmd;
            probe = false;
        }
    };
    const auto buildStart = std::chrono::steady_clock::now();

    // Every draw is an instance: opaque world draws grouped by material and
    // mesh (one draw call each), then transparent ones back to front, then
    // HUD rectangles, then each shadow cascade's casters.
    struct Batch
    {
        MeshId mesh;
        MaterialId surface;
        std::uint32_t first;
        std::uint32_t count;
    };
    m_instances.clear();
    std::vector<Batch> opaque, transparent, overlay;
    const std::array<glm::vec4, 6> planes = ClipPlanes(viewProj);
    m_lastCulled = 0;
    auto instanceOf = [](const DrawItem& d)
    {
        return Instance{d.model, d.color, glm::vec4(static_cast<float>(d.material), d.gridCellSize, d.teamMask, 0.0f),
                        glm::vec4(d.uvOffset, 0.0f, 0.0f)};
    };
    std::stable_sort(m_draws.begin(), m_draws.end(),
                     [](const DrawItem& a, const DrawItem& b)
                     {
                         return a.surface != b.surface ? a.surface < b.surface : a.mesh < b.mesh;
                     });
    for (const DrawItem& d : m_draws)
    {
        // Out of view: not drawn (it may still cast a shadow into it, below).
        const GpuMesh& mesh = m_meshes[d.mesh];
        const float scale = std::max({glm::length(glm::vec3(d.model[0])), glm::length(glm::vec3(d.model[1])),
                                      glm::length(glm::vec3(d.model[2]))});
        if (!SphereInView(planes, glm::vec3(d.model * glm::vec4(mesh.boundsCenter, 1.0f)), mesh.boundsRadius * scale))
        {
            ++m_lastCulled;
            continue;
        }
        const auto index = static_cast<std::uint32_t>(m_instances.size());
        if (!opaque.empty() && opaque.back().mesh == d.mesh && opaque.back().surface == d.surface)
        {
            ++opaque.back().count;
        }
        else
        {
            opaque.push_back({d.mesh, d.surface, index, 1});
        }
        m_instances.push_back(instanceOf(d));
    }
    // Back to front by distance from the camera to each item's origin.
    std::sort(m_transparent.begin(), m_transparent.end(),
              [&](const DrawItem& a, const DrawItem& b)
              {
                  const glm::vec3 pa(a.model[3]), pb(b.model[3]);
                  return glm::dot(pa - cameraPos, pa - cameraPos) > glm::dot(pb - cameraPos, pb - cameraPos);
              });
    for (const DrawItem& d : m_transparent)
    {
        transparent.push_back({d.mesh, d.surface, static_cast<std::uint32_t>(m_instances.size()), 1});
        m_instances.push_back(instanceOf(d));
    }
    const glm::vec2 size{static_cast<float>(width), static_cast<float>(height)};
    for (const RectItem& r : m_rects)
    {
        // The unit quad's (x, y) -> pixels origin + u x + v y -> NDC
        // (bottom-left origin, -1..1).
        const glm::vec2 k{2.0f / size.x, -2.0f / size.y};
        glm::mat4 m(1.0f);
        m[0] = glm::vec4(r.u * k, 0.0f, 0.0f);
        m[1] = glm::vec4(r.v * k, 0.0f, 0.0f);
        m[3] = glm::vec4(r.origin.x * k.x - 1.0f, 1.0f + r.origin.y * k.y, 0.0f, 1.0f);
        overlay.push_back({m_quad, DEFAULT_MATERIAL, static_cast<std::uint32_t>(m_instances.size()), 1});
        m_instances.push_back({m, r.color, glm::vec4(0.0f), glm::vec4(0.0f)});
    }
    // Decals: one cube each, sized to the decal's diameter; its alpha the opacity.
    Batch decals{m_cube, DEFAULT_MATERIAL, static_cast<std::uint32_t>(m_instances.size()), 0};
    if (m_effects.decals)
    {
        for (const Decal& d : m_decals)
        {
            if (decals.count >= MAX_FRAME_DECALS)
            {
                break;
            }
            if (d.opacity <= 0.0f || d.radius <= 0.0f)
            {
                continue;
            }
            glm::mat4 m = glm::translate(glm::mat4(1.0f), d.center);
            m = glm::scale(m, glm::vec3(d.radius * 2.0f));
            m_instances.push_back(
                {m, glm::vec4(0.0f, 0.0f, 0.0f, std::min(d.opacity, 1.0f)), glm::vec4(0.0f), glm::vec4(0.0f)});
            ++decals.count;
        }
    }
    m_lastDecals = decals.count;
    // The point lights that matter most to this view.
    LightUniforms lightUniforms{};
    {
        const std::vector<PointLight> chosen =
            m_effects.lights ? SelectLights(m_lights, cameraPos, MAX_FRAME_LIGHTS) : std::vector<PointLight>{};
        for (std::size_t i = 0; i < chosen.size(); ++i)
        {
            lightUniforms.position[i] = glm::vec4(chosen[i].position, chosen[i].radius);
            lightUniforms.color[i] = glm::vec4(chosen[i].color, 0.0f);
        }
        lightUniforms.count.x = static_cast<float>(chosen.size());
        m_lastLights = chosen.size();
    }

    // The sun's cascades over the near part of the view, and what casts into each.
    const ViewFrustum frustum = MakeViewFrustum(viewProj, cameraPos);
    const float shadowFar = std::min(shadows.distance, frustum.farDist);
    std::vector<Cascade> cascades;
    std::vector<std::vector<Batch>> shadowBatches;
    std::vector<std::uint32_t> casterDraw; // caster -> index into m_draws
    if (shadows.cascades > 0 && !m_draws.empty() && shadowFar > frustum.nearDist)
    {
        const std::vector<float> splits = CascadeSplits(frustum.nearDist, shadowFar, shadows.cascades);
        for (int c = 0; c < shadows.cascades; ++c)
        {
            cascades.push_back(FitCascade(
                FrustumSlice(frustum, splits[static_cast<std::size_t>(c)], splits[static_cast<std::size_t>(c) + 1]),
                lightDirection, shadows.mapSize));
        }
        std::vector<CasterSphere> casters;
        for (std::size_t i = 0; i < m_draws.size(); ++i)
        {
            const DrawItem& d = m_draws[i];
            if (d.material == Material::UNLIT || d.material == Material::SHIELD || d.material == Material::BEAM)
            {
                continue;
            }
            const GpuMesh& mesh = m_meshes[d.mesh];
            const float scale = std::max({glm::length(glm::vec3(d.model[0])), glm::length(glm::vec3(d.model[1])),
                                          glm::length(glm::vec3(d.model[2]))});
            casters.push_back({glm::vec3(d.model * glm::vec4(mesh.boundsCenter, 1.0f)), mesh.boundsRadius * scale});
            casterDraw.push_back(static_cast<std::uint32_t>(i));
        }
        // Instances in m_draws order, so each cascade's batches stay grouped by mesh.
        for (const std::vector<std::uint32_t>& list : AssignCasters(cascades, casters))
        {
            std::vector<Batch>& batches = shadowBatches.emplace_back();
            for (const std::uint32_t caster : list)
            {
                const DrawItem& d = m_draws[casterDraw[caster]];
                const auto index = static_cast<std::uint32_t>(m_instances.size());
                if (!batches.empty() && batches.back().mesh == d.mesh)
                {
                    ++batches.back().count;
                }
                else
                {
                    batches.push_back({d.mesh, DEFAULT_MATERIAL, index, 1});
                }
                m_instances.push_back(instanceOf(d));
            }
        }
    }
    m_lastShadowDrawCalls = 0;
    for (const std::vector<Batch>& b : shadowBatches)
    {
        m_lastShadowDrawCalls += static_cast<std::uint32_t>(b.size());
    }
    m_lastDrawCalls =
        static_cast<std::uint32_t>(opaque.size() + transparent.size() + overlay.size() + 2) + m_lastShadowDrawCalls;
    if (m_profile)
    {
        m_profile->Add(
            "render: sort and batch",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - buildStart).count());
    }
    // Recording (less any GPU-timing waits, which are the GPU's time).
    const auto recordStart = std::chrono::steady_clock::now();
    struct RecordTime
    {
        FrameProfile* profile;
        std::chrono::steady_clock::time_point start;
        const double& waits;
        ~RecordTime()
        {
            if (profile)
            {
                profile->Add(
                    "render: record and submit",
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() -
                        waits);
            }
        }
    } record{m_profile, recordStart, timingWaitMs};
    if (!UploadInstances(cmd))
    {
        if (cmd != finalCmd)
        {
            SDL_SubmitGPUCommandBuffer(cmd);
        }
        SDL_SubmitGPUCommandBuffer(finalCmd); // can't cancel once the swapchain texture is acquired
        endFrame();
        return false;
    }

    auto drawBatch = [&](SDL_GPURenderPass* pass, const Batch& b)
    {
        const GpuMesh& mesh = m_meshes[b.mesh];
        const SDL_GPUBufferBinding bindings[2] = {{mesh.vertices, 0},
                                                  {m_instanceBuffer, b.first * Uint32(sizeof(Instance))}};
        SDL_GPUBufferBinding ib{mesh.indices, 0};
        SDL_BindGPUVertexBuffers(pass, 0, bindings, 2);
        SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
        SDL_DrawGPUIndexedPrimitives(pass, mesh.indexCount, b.count, 0, 0, 0);
    };

    // 1. The shadow atlas: each cascade in its own square.
    if (!cascades.empty())
    {
        SDL_GPUDepthStencilTargetInfo target{};
        target.texture = m_shadowMap;
        target.clear_depth = 1.0f;
        target.load_op = SDL_GPU_LOADOP_CLEAR;
        target.store_op = SDL_GPU_STOREOP_STORE;
        target.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        target.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        target.cycle = true;
        SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, nullptr, 0, &target);
        SDL_BindGPUGraphicsPipeline(pass, m_shadowPipeline);
        for (std::size_t c = 0; c < cascades.size(); ++c)
        {
            const auto mapSize = static_cast<float>(shadows.mapSize);
            const SDL_GPUViewport viewport{static_cast<float>(c) * mapSize, 0.0f, mapSize, mapSize, 0.0f, 1.0f};
            SDL_SetGPUViewport(pass, &viewport);
            const SDL_Rect scissor{static_cast<int>(c) * shadows.mapSize, 0, shadows.mapSize, shadows.mapSize};
            SDL_SetGPUScissor(pass, &scissor);
            SDL_PushGPUVertexUniformData(cmd, 0, &cascades[c].viewProj, sizeof(glm::mat4));
            for (const Batch& b : shadowBatches[c])
            {
                drawBatch(pass, b);
            }
        }
        SDL_EndGPURenderPass(pass);
    }
    gpuPart("gpu: shadows", false);

    // 2. The sky, then the world, lit in linear light, into the HDR target.
    SDL_GPUColorTargetInfo hdr{};
    hdr.texture = m_hdr;
    hdr.clear_color = SDL_FColor{m_sky.horizon.r, m_sky.horizon.g, m_sky.horizon.b, 1.0f};
    hdr.load_op = SDL_GPU_LOADOP_CLEAR;
    hdr.store_op = SDL_GPU_STOREOP_STORE;
    hdr.cycle = true;
    SDL_GPUDepthStencilTargetInfo depth{};
    depth.texture = m_depth;
    depth.clear_depth = 1.0f;
    depth.load_op = SDL_GPU_LOADOP_CLEAR;
    depth.store_op = SDL_GPU_STOREOP_STORE; // read back by SSAO and decals, tested by the transparent draws
    depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth.cycle = true;
    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &hdr, 1, &depth);

    FrameUniforms fs{};
    fs.invViewProj = glm::inverse(viewProj);
    for (std::size_t c = 0; c < cascades.size(); ++c)
    {
        fs.cascades[c] = cascades[c].viewProj;
        fs.cascadeTexel[static_cast<int>(c)] = cascades[c].texel;
    }
    const std::vector<float> splits =
        cascades.empty() ? std::vector<float>{} : CascadeSplits(frustum.nearDist, shadowFar, shadows.cascades);
    for (std::size_t c = 0; c + 1 < splits.size() && c < 4; ++c)
    {
        fs.splits[static_cast<int>(c)] = splits[c + 1];
    }
    fs.lightDir = glm::vec4(glm::normalize(lightDirection), static_cast<float>(cascades.size()));
    fs.cameraPos = glm::vec4(cameraPos, m_fog ? 80.0f : 1.0e30f); // fog starts there
    fs.cameraForward = glm::vec4(frustum.forward, shadowFar);
    fs.sunColor = glm::vec4(m_sky.sunColor, m_sky.sunDisc);
    fs.zenith = glm::vec4(m_sky.zenith, static_cast<float>(m_environmentLevels - 1));
    fs.horizon = glm::vec4(m_sky.horizon, 1.0f / static_cast<float>(std::max(shadows.mapSize * shadows.cascades, 1)));
    fs.ground = glm::vec4(m_sky.ground, 1.0f / static_cast<float>(std::max(shadows.mapSize, 1)));
    for (int i = 0; i < 9; ++i)
    {
        fs.sh[i] = glm::vec4(m_skyIrradiance[static_cast<std::size_t>(i)], 0.0f);
    }
    SDL_PushGPUFragmentUniformData(cmd, 0, &fs, sizeof(fs));
    SDL_PushGPUFragmentUniformData(cmd, 2, &lightUniforms, sizeof(lightUniforms));
    VSUniforms vs{viewProj};
    SDL_PushGPUVertexUniformData(cmd, 0, &vs, sizeof(vs));

    // The world goes in the scene rectangle, if there is one.
    const SDL_Rect full{0, 0, static_cast<int>(width), static_cast<int>(height)};
    const bool inRect = m_sceneMax.x > m_sceneMin.x + 1.0f && m_sceneMax.y > m_sceneMin.y + 1.0f;
    glm::vec2 rectMin(0.0f), rectSize = size;
    if (inRect)
    {
        const float x0 = std::clamp(m_sceneMin.x, 0.0f, size.x), y0 = std::clamp(m_sceneMin.y, 0.0f, size.y);
        const float x1 = std::clamp(m_sceneMax.x, x0 + 1.0f, size.x), y1 = std::clamp(m_sceneMax.y, y0 + 1.0f, size.y);
        rectMin = {x0, y0};
        rectSize = {x1 - x0, y1 - y0};
    }
    const glm::vec4 sceneRectUv(rectMin / size, rectSize / size);
    const auto setSceneViewport = [&](SDL_GPURenderPass* p)
    {
        if (!inRect)
        {
            return;
        }
        const SDL_GPUViewport viewport{rectMin.x, rectMin.y, rectSize.x, rectSize.y, 0.0f, 1.0f};
        SDL_SetGPUViewport(p, &viewport);
        const SDL_Rect scissor{static_cast<int>(rectMin.x), static_cast<int>(rectMin.y), static_cast<int>(rectSize.x),
                               static_cast<int>(rectSize.y)};
        SDL_SetGPUScissor(p, &scissor);
    };
    setSceneViewport(pass);

    SDL_BindGPUGraphicsPipeline(pass, m_skyPipeline);
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);

    // The shadow atlas and the sky cube, after the material's five samplers.
    const SDL_GPUTextureSamplerBinding lighting[2] = {{m_shadowMap, m_shadowSampler},
                                                      {m_environment, m_environmentSampler}};
    MaterialId bound = INVALID_TEXTURE;
    auto usePipeline = [&](SDL_GPUGraphicsPipeline* pipeline)
    {
        SDL_BindGPUGraphicsPipeline(pass, pipeline);
        SDL_BindGPUFragmentSamplers(pass, MATERIAL_SAMPLERS, lighting, 2);
        bound = INVALID_TEXTURE;
    };
    auto drawWorld = [&](const Batch& b)
    {
        if (b.surface != bound)
        {
            BindMaterial(cmd, pass, b.surface);
            bound = b.surface;
        }
        drawBatch(pass, b);
    };
    usePipeline(m_worldPipeline);
    for (const Batch& b : opaque)
    {
        drawWorld(b);
    }
    SDL_EndGPURenderPass(pass);

    // A post pass's colour target: written whole, or added to.
    const auto colorTarget = [](SDL_GPUTexture* texture, bool load)
    {
        SDL_GPUColorTargetInfo t{};
        t.texture = texture;
        t.load_op = load ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_DONT_CARE;
        t.store_op = SDL_GPU_STOREOP_STORE;
        t.cycle = !load;
        return t;
    };
    const auto fullscreenPass = [&](SDL_GPUTexture* target, bool load, SDL_GPUGraphicsPipeline* pipeline,
                                    std::initializer_list<SDL_GPUTextureSamplerBinding> textures, const void* uniforms,
                                    Uint32 uniformSize)
    {
        const SDL_GPUColorTargetInfo t = colorTarget(target, load);
        SDL_GPURenderPass* p = SDL_BeginGPURenderPass(cmd, &t, 1, nullptr);
        SDL_BindGPUGraphicsPipeline(p, pipeline);
        SDL_BindGPUFragmentSamplers(p, 0, textures.begin(), static_cast<Uint32>(textures.size()));
        SDL_PushGPUFragmentUniformData(cmd, 0, uniforms, uniformSize);
        SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
        SDL_EndGPURenderPass(p);
    };
    std::uint32_t postPasses = 0;

    // 3. SSAO from the depth buffer, at half size, then smoothed.
    const bool ssao = m_effects.ssao && !opaque.empty();
    if (ssao)
    {
        PostUniforms post{};
        post.viewProj = viewProj;
        post.invViewProj = fs.invViewProj;
        post.camera = glm::vec4(cameraPos, 0.0f);
        post.forward = glm::vec4(frustum.forward, 0.0f);
        post.rect = sceneRectUv;
        post.params = glm::vec4(SSAO_RADIUS, SSAO_BIAS, SSAO_STRENGTH, 0.0f);
        const glm::vec2 half(static_cast<float>(std::max(width / 2, 1u)), static_cast<float>(std::max(height / 2, 1u)));
        post.texel = glm::vec4(1.0f / size, 1.0f / half);
        fullscreenPass(m_ao, false, m_ssaoPipeline, {{m_depth, m_pointSampler}}, &post, sizeof(post));
        fullscreenPass(m_aoBlur, false, m_aoBlurPipeline, {{m_depth, m_pointSampler}, {m_ao, m_clampSampler}}, &post,
                       sizeof(post));
        postPasses += 2;
    }

    // 4. Over the lit scene, reading the depth buffer: the SSAO darkening it,
    // then the hit decals.
    if (ssao || decals.count > 0)
    {
        const SDL_GPUColorTargetInfo t = colorTarget(m_hdr, true);
        pass = SDL_BeginGPURenderPass(cmd, &t, 1, nullptr);
        if (ssao)
        {
            SDL_BindGPUGraphicsPipeline(pass, m_aoApplyPipeline);
            const SDL_GPUTextureSamplerBinding ao{m_aoBlur, m_clampSampler};
            SDL_BindGPUFragmentSamplers(pass, 0, &ao, 1);
            SDL_PushGPUFragmentUniformData(cmd, 0, &sceneRectUv, sizeof(sceneRectUv));
            SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
            ++postPasses;
        }
        if (decals.count > 0)
        {
            setSceneViewport(pass);
            SDL_BindGPUGraphicsPipeline(pass, m_decalPipeline);
            const SDL_GPUTextureSamplerBinding depthTexture{m_depth, m_pointSampler};
            SDL_BindGPUFragmentSamplers(pass, 0, &depthTexture, 1);
            SDL_PushGPUVertexUniformData(cmd, 0, &vs, sizeof(vs));
            SDL_PushGPUFragmentUniformData(cmd, 0, &fs, sizeof(fs));
            const DecalUniforms du{glm::vec4(1.0f / size, 0.0f, 0.0f), sceneRectUv};
            SDL_PushGPUFragmentUniformData(cmd, 1, &du, sizeof(du));
            drawBatch(pass, decals);
            ++postPasses;
        }
        SDL_EndGPURenderPass(pass);
    }

    // 5. Transparent world geometry (effects, shields), depth tested.
    if (!transparent.empty())
    {
        SDL_GPUColorTargetInfo t = colorTarget(m_hdr, true);
        SDL_GPUDepthStencilTargetInfo d = depth;
        d.load_op = SDL_GPU_LOADOP_LOAD;
        d.store_op = SDL_GPU_STOREOP_DONT_CARE;
        d.cycle = false;
        pass = SDL_BeginGPURenderPass(cmd, &t, 1, &d);
        setSceneViewport(pass);
        SDL_PushGPUVertexUniformData(cmd, 0, &vs, sizeof(vs));
        SDL_PushGPUFragmentUniformData(cmd, 0, &fs, sizeof(fs));
        SDL_PushGPUFragmentUniformData(cmd, 2, &lightUniforms, sizeof(lightUniforms));
        usePipeline(m_transparentPipeline);
        for (const Batch& b : transparent)
        {
            drawWorld(b);
        }
        SDL_EndGPURenderPass(pass);
    }
    gpuPart("gpu: scene", false);

    // 6. Bloom: halve down the chain, then add each level back onto the one above.
    const bool bloom = m_effects.bloom && !m_bloom.empty();
    if (bloom)
    {
        const auto texelOf = [&](std::size_t level)
        {
            return glm::vec2(1.0f / static_cast<float>(std::max(width >> (level + 1), 1u)),
                             1.0f / static_cast<float>(std::max(height >> (level + 1), 1u)));
        };
        for (std::size_t level = 0; level < m_bloom.size(); ++level)
        {
            const glm::vec2 sourceTexel = level == 0 ? 1.0f / size : texelOf(level - 1);
            const glm::vec4 params(sourceTexel, level == 0 ? 1.0f : 0.0f, 0.0f);
            fullscreenPass(m_bloom[level], false, m_bloomDownPipeline,
                           {{level == 0 ? m_hdr : m_bloom[level - 1], m_clampSampler}}, &params, sizeof(params));
        }
        for (std::size_t level = m_bloom.size() - 1; level > 0; --level)
        {
            const glm::vec4 params(texelOf(level), 1.0f, 0.0f);
            fullscreenPass(m_bloom[level - 1], true, m_bloomUpPipeline, {{m_bloom[level], m_clampSampler}}, &params,
                           sizeof(params));
        }
        postPasses += static_cast<std::uint32_t>(m_bloom.size() * 2 - 1);
    }

    // 7. Tone mapping, onto the window or (for FXAA) the LDR image; 8. FXAA;
    // then the HUD rectangles over the result.
    const bool fxaa = m_effects.fxaa;
    const TonemapUniforms tonemap{glm::vec4(exposure, bloom ? BLOOM_STRENGTH : 0.0f, 0.0f, 0.0f)};
    SDL_GPUTexture* bloomTexture = bloom ? m_bloom[0] : m_textures[m_black];
    if (fxaa)
    {
        fullscreenPass(m_ldr, false, m_tonemapPipeline, {{m_hdr, m_clampSampler}, {bloomTexture, m_clampSampler}},
                       &tonemap, sizeof(tonemap));
        ++postPasses;
    }
    gpuPart("gpu: post-processing", true);
    SDL_GPUColorTargetInfo window{};
    window.texture = swapchain;
    window.load_op = SDL_GPU_LOADOP_DONT_CARE; // every pixel is written
    window.store_op = SDL_GPU_STOREOP_STORE;
    pass = SDL_BeginGPURenderPass(cmd, &window, 1, nullptr);
    if (fxaa)
    {
        SDL_BindGPUGraphicsPipeline(pass, m_fxaaPipeline);
        const SDL_GPUTextureSamplerBinding image{m_ldr, m_clampSampler};
        SDL_BindGPUFragmentSamplers(pass, 0, &image, 1);
        const glm::vec4 texel(1.0f / size, 0.0f, 0.0f);
        SDL_PushGPUFragmentUniformData(cmd, 0, &texel, sizeof(texel));
    }
    else
    {
        SDL_BindGPUGraphicsPipeline(pass, m_tonemapPipeline);
        const SDL_GPUTextureSamplerBinding scene[2] = {{m_hdr, m_clampSampler}, {bloomTexture, m_clampSampler}};
        SDL_BindGPUFragmentSamplers(pass, 0, scene, 2);
        SDL_PushGPUFragmentUniformData(cmd, 0, &tonemap, sizeof(tonemap));
    }
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    m_lastDrawCalls += postPasses;

    if (!overlay.empty())
    {
        SDL_BindGPUGraphicsPipeline(pass, m_overlayPipeline);
        vs.viewProj = glm::mat4(1.0f); // rectangles are already in NDC
        SDL_PushGPUVertexUniformData(cmd, 0, &vs, sizeof(vs));
        int clip = -1;
        for (std::size_t i = 0; i < overlay.size(); ++i)
        {
            const RectItem& r = m_rects[i];
            if (r.clip != clip)
            {
                clip = r.clip;
                SDL_Rect rect = full;
                if (clip >= 0)
                {
                    const ClipRect& c = m_clips[static_cast<std::size_t>(clip)];
                    rect.x = std::clamp(static_cast<int>(c.min.x), 0, rect.w);
                    rect.y = std::clamp(static_cast<int>(c.min.y), 0, rect.h);
                    rect.w = std::clamp(static_cast<int>(c.max.x), rect.x, full.w) - rect.x;
                    rect.h = std::clamp(static_cast<int>(c.max.y), rect.y, full.h) - rect.y;
                }
                SDL_SetGPUScissor(pass, &rect);
            }
            drawBatch(pass, overlay[i]);
        }
        SDL_SetGPUScissor(pass, &full);
    }
    SDL_EndGPURenderPass(pass);

    if (m_uiLayer)
    {
        m_uiLayer(cmd, swapchain, width, height);
    }
    if (probe)
    {
        gpuPart("gpu: window and UI", true);
        m_gpuTimes = std::move(gpuTimes);
        m_gpuTimesReady = true;
    }
    else
    {
        SDL_SubmitGPUCommandBuffer(cmd);
    }
    endFrame();
    return true;
}

} // namespace tg::render
