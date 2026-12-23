#include "render/Renderer.h"

#include "core/Log.h"

#include <SDL3/SDL.h>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

#include <array>
#include <cstring>

namespace tg::render {

namespace {

struct VSUniforms {
    glm::mat4 viewProj;
};

struct FSUniforms {
    glm::vec4 lightDir;
    glm::vec4 cameraPos;
    glm::vec4 fogColor;
};

void addFace(MeshData& m, glm::vec3 n, glm::vec3 u, glm::vec3 v, glm::vec3 center)
{
    const auto base = static_cast<std::uint32_t>(m.vertices.size());
    const std::array<glm::vec3, 4> corners = {center - u - v, center + u - v, center + u + v, center - u + v};
    for (const auto& c : corners)
        m.vertices.push_back({c, n});
    // Make the winding counter-clockwise when seen from outside.
    const bool ccw = glm::dot(glm::cross(corners[1] - corners[0], corners[2] - corners[0]), n) > 0.0f;
    if (ccw)
        m.indices.insert(m.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    else
        m.indices.insert(m.indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
}

SDL_GPUShader* loadShader(SDL_GPUDevice* device, const std::filesystem::path& file, SDL_GPUShaderStage stage,
                          SDL_GPUShaderFormat format, const char* entry, std::string* error)
{
    size_t size = 0;
    void* code = SDL_LoadFile(file.string().c_str(), &size);
    if (!code) {
        *error = "cannot read shader " + file.string() + ": " + SDL_GetError();
        return nullptr;
    }
    SDL_GPUShaderCreateInfo info{};
    info.code = static_cast<const Uint8*>(code);
    info.code_size = size;
    info.entrypoint = entry;
    info.format = format;
    info.stage = stage;
    info.num_uniform_buffers = 1;
    SDL_GPUShader* shader = SDL_CreateGPUShader(device, &info);
    SDL_free(code);
    if (!shader)
        *error = "cannot create shader " + file.string() + ": " + SDL_GetError();
    return shader;
}

} // namespace

MeshData makeSphere(int segments, int rings)
{
    MeshData m;
    for (int r = 0; r <= rings; ++r) {
        const float v = static_cast<float>(r) / static_cast<float>(rings);
        const float phi = v * glm::pi<float>();
        for (int s = 0; s <= segments; ++s) {
            const float u = static_cast<float>(s) / static_cast<float>(segments);
            const float theta = u * glm::two_pi<float>();
            const glm::vec3 n{std::sin(phi) * std::cos(theta), std::cos(phi), std::sin(phi) * std::sin(theta)};
            m.vertices.push_back({n * 0.5f, n});
        }
    }
    const auto row = static_cast<std::uint32_t>(segments + 1);
    for (int r = 0; r < rings; ++r) {
        for (int s = 0; s < segments; ++s) {
            const std::uint32_t a = static_cast<std::uint32_t>(r) * row + static_cast<std::uint32_t>(s);
            const std::uint32_t b = a + row;
            m.indices.insert(m.indices.end(), {a, a + 1, b, a + 1, b + 1, b});
        }
    }
    return m;
}

MeshData makeCube()
{
    MeshData m;
    const glm::vec3 x{0.5f, 0, 0}, y{0, 0.5f, 0}, z{0, 0, 0.5f};
    addFace(m, {1, 0, 0}, z, y, x);
    addFace(m, {-1, 0, 0}, z, y, -x);
    addFace(m, {0, 1, 0}, x, z, y);
    addFace(m, {0, -1, 0}, x, z, -y);
    addFace(m, {0, 0, 1}, x, y, z);
    addFace(m, {0, 0, -1}, x, y, -z);
    return m;
}

namespace {

// One flat-shaded triangle, wound counter-clockwise seen from outside.
void addTriangle(MeshData& m, glm::vec3 n, glm::vec3 a, glm::vec3 b, glm::vec3 c)
{
    const auto base = static_cast<std::uint32_t>(m.vertices.size());
    m.vertices.push_back({a, n});
    m.vertices.push_back({b, n});
    m.vertices.push_back({c, n});
    if (glm::dot(glm::cross(b - a, c - a), n) > 0.0f)
        m.indices.insert(m.indices.end(), {base, base + 1, base + 2});
    else
        m.indices.insert(m.indices.end(), {base, base + 2, base + 1});
}

} // namespace

MeshData makeWedge()
{
    MeshData m;
    const glm::vec3 x{0.5f, 0, 0}, y{0, 0.5f, 0}, z{0, 0, 0.5f};
    addFace(m, {0, -1, 0}, x, z, -y);   // bottom
    addFace(m, {0, 0, 1}, x, y, z);     // high end
    const glm::vec3 lowL = -x - y - z, lowR = x - y - z, highL = -x + y + z, highR = x + y + z;
    const glm::vec3 slope = glm::normalize(glm::vec3(0, 1, -1));
    addTriangle(m, slope, lowL, lowR, highR);
    addTriangle(m, slope, lowL, highR, highL);
    for (const float side : {-1.0f, 1.0f}) {
        const glm::vec3 n{side, 0, 0};
        addTriangle(m, n, side * x - y - z, side * x - y + z, side * x + y + z);
    }
    return m;
}

MeshData makeCylinder(int segments)
{
    MeshData m;
    const float r = 0.5f, h = 0.5f;
    auto point = [&](int i) {
        const float a = glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(segments);
        return glm::vec2(std::sin(a), std::cos(a));
    };
    for (int i = 0; i < segments; ++i) {
        const glm::vec2 p0 = point(i), p1 = point(i + 1);
        // Side: smooth normals.
        const auto base = static_cast<std::uint32_t>(m.vertices.size());
        m.vertices.push_back({{p0.x * r, -h, p0.y * r}, {p0.x, 0, p0.y}});
        m.vertices.push_back({{p1.x * r, -h, p1.y * r}, {p1.x, 0, p1.y}});
        m.vertices.push_back({{p1.x * r, h, p1.y * r}, {p1.x, 0, p1.y}});
        m.vertices.push_back({{p0.x * r, h, p0.y * r}, {p0.x, 0, p0.y}});
        const glm::vec3 a = m.vertices[base].position, b = m.vertices[base + 1].position,
                        c = m.vertices[base + 2].position;
        const glm::vec3 out{(p0.x + p1.x) * 0.5f, 0, (p0.y + p1.y) * 0.5f};
        if (glm::dot(glm::cross(b - a, c - a), out) > 0.0f)
            m.indices.insert(m.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        else
            m.indices.insert(m.indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
        // Caps.
        addTriangle(m, {0, 1, 0}, {0, h, 0}, {p0.x * r, h, p0.y * r}, {p1.x * r, h, p1.y * r});
        addTriangle(m, {0, -1, 0}, {0, -h, 0}, {p0.x * r, -h, p0.y * r}, {p1.x * r, -h, p1.y * r});
    }
    return m;
}

MeshData makeGroundPlane(float halfSize)
{
    MeshData m;
    addFace(m, {0, 1, 0}, {halfSize, 0, 0}, {0, 0, halfSize}, {0, 0, 0});
    return m;
}

Renderer::~Renderer()
{
    shutdown();
}

bool Renderer::init(SDL_Window* window, const std::filesystem::path& shaderDir, std::string* error)
{
    m_window = window;
#ifdef TG_DEBUG_BUILD
    constexpr bool kDebug = true;
#else
    constexpr bool kDebug = false;
#endif
    m_device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL, kDebug, nullptr);
    if (!m_device || !SDL_ClaimWindowForGPUDevice(m_device, window)) {
        *error = std::string("SDL_GPU device: ") + SDL_GetError();
        return false;
    }

    // Shaders: DXIL on Direct3D 12, SPIR-V on Vulkan.
    const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(m_device);
    const bool dxil = (formats & SDL_GPU_SHADERFORMAT_DXIL) != 0;
    const SDL_GPUShaderFormat format = dxil ? SDL_GPU_SHADERFORMAT_DXIL : SDL_GPU_SHADERFORMAT_SPIRV;
    const char* ext = dxil ? "dxil" : "spv";
    SDL_GPUShader* vs = loadShader(m_device, shaderDir / (std::string("world.vert.") + ext),
                                   SDL_GPU_SHADERSTAGE_VERTEX, format, "VSMain", error);
    SDL_GPUShader* fs = vs ? loadShader(m_device, shaderDir / (std::string("world.frag.") + ext),
                                        SDL_GPU_SHADERSTAGE_FRAGMENT, format, "PSMain", error)
                           : nullptr;
    if (!vs || !fs) {
        if (vs)
            SDL_ReleaseGPUShader(m_device, vs);
        return false;
    }

    m_depthFormat = SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTURETYPE_2D,
                                                 SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)
                        ? SDL_GPU_TEXTUREFORMAT_D32_FLOAT
                        : SDL_GPU_TEXTUREFORMAT_D24_UNORM;

    // Slot 0: the mesh's vertices; slot 1: one Instance per copy drawn.
    SDL_GPUVertexBufferDescription vertexBuffers[2]{};
    vertexBuffers[0].slot = 0;
    vertexBuffers[0].pitch = sizeof(Vertex);
    vertexBuffers[0].input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    vertexBuffers[1].slot = 1;
    vertexBuffers[1].pitch = sizeof(Instance);
    vertexBuffers[1].input_rate = SDL_GPU_VERTEXINPUTRATE_INSTANCE;
    SDL_GPUVertexAttribute attributes[8]{};
    attributes[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(Vertex, position)};
    attributes[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(Vertex, normal)};
    for (Uint32 column = 0; column < 4; ++column)
        attributes[2 + column] = {2 + column, 1, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
                                  static_cast<Uint32>(offsetof(Instance, model) + column * sizeof(glm::vec4))};
    attributes[6] = {6, 1, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Instance, color)};
    attributes[7] = {7, 1, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Instance, params)};

    SDL_GPUColorTargetDescription colorTarget{};
    colorTarget.format = SDL_GetGPUSwapchainTextureFormat(m_device, window);

    SDL_GPUGraphicsPipelineCreateInfo info{};
    info.vertex_shader = vs;
    info.fragment_shader = fs;
    info.vertex_input_state.vertex_buffer_descriptions = vertexBuffers;
    info.vertex_input_state.num_vertex_buffers = 2;
    info.vertex_input_state.vertex_attributes = attributes;
    info.vertex_input_state.num_vertex_attributes = 8;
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

    // Overlay: no depth, no culling, alpha blending.
    info.depth_stencil_state.enable_depth_test = false;
    m_overlayPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &info);

    SDL_ReleaseGPUShader(m_device, vs);
    SDL_ReleaseGPUShader(m_device, fs);
    if (!m_worldPipeline || !m_overlayPipeline || !m_transparentPipeline) {
        *error = std::string("pipeline creation failed: ") + SDL_GetError();
        return false;
    }

    // Unit quad (0..1 in XY) for HUD rectangles.
    MeshData quad;
    quad.vertices = {{{0, 0, 0}, {0, 0, 1}}, {{1, 0, 0}, {0, 0, 1}}, {{1, 1, 0}, {0, 0, 1}}, {{0, 1, 0}, {0, 0, 1}}};
    quad.indices = {0, 1, 2, 0, 2, 3};
    m_quad = createMesh(quad);
    return m_quad != kInvalidMesh;
}

void Renderer::shutdown()
{
    if (!m_device)
        return;
    SDL_WaitForGPUIdle(m_device);
    for (const GpuMesh& m : m_meshes) {
        SDL_ReleaseGPUBuffer(m_device, m.vertices);
        SDL_ReleaseGPUBuffer(m_device, m.indices);
    }
    m_meshes.clear();
    if (m_instanceBuffer)
        SDL_ReleaseGPUBuffer(m_device, m_instanceBuffer);
    if (m_instanceTransfer)
        SDL_ReleaseGPUTransferBuffer(m_device, m_instanceTransfer);
    m_instanceBuffer = nullptr;
    m_instanceTransfer = nullptr;
    m_instanceCapacity = 0;
    if (m_depth)
        SDL_ReleaseGPUTexture(m_device, m_depth);
    if (m_worldPipeline)
        SDL_ReleaseGPUGraphicsPipeline(m_device, m_worldPipeline);
    if (m_overlayPipeline)
        SDL_ReleaseGPUGraphicsPipeline(m_device, m_overlayPipeline);
    if (m_transparentPipeline)
        SDL_ReleaseGPUGraphicsPipeline(m_device, m_transparentPipeline);
    if (m_window)
        SDL_ReleaseWindowFromGPUDevice(m_device, m_window);
    SDL_DestroyGPUDevice(m_device);
    m_device = nullptr;
    m_depth = nullptr;
    m_worldPipeline = m_overlayPipeline = m_transparentPipeline = nullptr;
}

const char* Renderer::backendName() const
{
    return m_device ? SDL_GetGPUDeviceDriver(m_device) : "none";
}

glm::ivec2 Renderer::pixelSize() const
{
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(m_window, &w, &h);
    return {w, h};
}

MeshId Renderer::createMesh(const MeshData& data)
{
    if (data.vertices.empty() || data.indices.empty())
        return kInvalidMesh;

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
    if (!mesh.vertices || !mesh.indices || !transfer) {
        TG_ERROR("mesh upload failed: {}", SDL_GetError());
        SDL_ReleaseGPUBuffer(m_device, mesh.vertices);
        SDL_ReleaseGPUBuffer(m_device, mesh.indices);
        SDL_ReleaseGPUTransferBuffer(m_device, transfer);
        return kInvalidMesh;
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

    m_meshes.push_back(mesh);
    return static_cast<MeshId>(m_meshes.size() - 1);
}

void Renderer::drawMesh(MeshId mesh, const glm::mat4& model, const glm::vec4& color, Material material,
                        float gridCellSize)
{
    if (mesh >= m_meshes.size())
        return;
    if (color.a < 1.0f)
        m_transparent.push_back({mesh, model, color, material, gridCellSize});
    else
        m_draws.push_back({mesh, model, color, material, gridCellSize});
}

void Renderer::drawRect(glm::vec2 minPx, glm::vec2 maxPx, const glm::vec4& color)
{
    m_rects.push_back({minPx, {maxPx.x - minPx.x, 0.0f}, {0.0f, maxPx.y - minPx.y}, color, m_currentClip});
}

void Renderer::drawQuad(glm::vec2 originPx, glm::vec2 uPx, glm::vec2 vPx, const glm::vec4& color)
{
    m_rects.push_back({originPx, uPx, vPx, color, m_currentClip});
}

void Renderer::setClip(glm::vec2 minPx, glm::vec2 maxPx)
{
    m_clips.push_back({minPx, maxPx});
    m_currentClip = static_cast<int>(m_clips.size()) - 1;
}

void Renderer::clearClip()
{
    m_currentClip = -1;
}

bool Renderer::uploadInstances(SDL_GPUCommandBuffer* cmd)
{
    if (m_instances.empty())
        return true;
    const auto bytes = static_cast<Uint32>(m_instances.size() * sizeof(Instance));
    if (bytes > m_instanceCapacity) {
        Uint32 capacity = std::max<Uint32>(m_instanceCapacity, 64 * 1024);
        while (capacity < bytes)
            capacity *= 2;
        // Released resources stay alive until the GPU has finished with them.
        if (m_instanceBuffer)
            SDL_ReleaseGPUBuffer(m_device, m_instanceBuffer);
        if (m_instanceTransfer)
            SDL_ReleaseGPUTransferBuffer(m_device, m_instanceTransfer);
        SDL_GPUBufferCreateInfo bufferInfo{};
        bufferInfo.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
        bufferInfo.size = capacity;
        m_instanceBuffer = SDL_CreateGPUBuffer(m_device, &bufferInfo);
        SDL_GPUTransferBufferCreateInfo transferInfo{};
        transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        transferInfo.size = capacity;
        m_instanceTransfer = SDL_CreateGPUTransferBuffer(m_device, &transferInfo);
        m_instanceCapacity = capacity;
        if (!m_instanceBuffer || !m_instanceTransfer) {
            TG_ERROR("instance buffer: {}", SDL_GetError());
            m_instanceCapacity = 0;
            return false;
        }
    }
    // Cycling gives a fresh buffer when the previous frame's is still in use.
    void* mapped = SDL_MapGPUTransferBuffer(m_device, m_instanceTransfer, true);
    if (!mapped) {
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

bool Renderer::ensureDepthTexture(std::uint32_t width, std::uint32_t height)
{
    if (m_depth && m_depthWidth == width && m_depthHeight == height)
        return true;
    if (m_depth)
        SDL_ReleaseGPUTexture(m_device, m_depth);
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = static_cast<SDL_GPUTextureFormat>(m_depthFormat);
    info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    info.width = width;
    info.height = height;
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    m_depth = SDL_CreateGPUTexture(m_device, &info);
    m_depthWidth = width;
    m_depthHeight = height;
    return m_depth != nullptr;
}

bool Renderer::render(const glm::mat4& viewProj, const glm::vec3& cameraPos)
{
    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(m_device);
    if (!cmd) {
        TG_ERROR("SDL_AcquireGPUCommandBuffer: {}", SDL_GetError());
        return false;
    }
    SDL_GPUTexture* swapchain = nullptr;
    Uint32 width = 0, height = 0;
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, m_window, &swapchain, &width, &height)) {
        TG_ERROR("swapchain: {}", SDL_GetError());
        SDL_CancelGPUCommandBuffer(cmd);
        return false;
    }
    if (!swapchain || !ensureDepthTexture(width, height)) {
        // Minimised or not ready: skip the frame.
        SDL_SubmitGPUCommandBuffer(cmd);
        m_draws.clear();
        m_transparent.clear();
        m_rects.clear();
        m_clips.clear();
        m_currentClip = -1;
        return true;
    }

    SDL_GPUColorTargetInfo color{};
    color.texture = swapchain;
    color.clear_color = SDL_FColor{skyColor.r, skyColor.g, skyColor.b, 1.0f};
    color.load_op = SDL_GPU_LOADOP_CLEAR;
    color.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPUDepthStencilTargetInfo depth{};
    depth.texture = m_depth;
    depth.clear_depth = 1.0f;
    depth.load_op = SDL_GPU_LOADOP_CLEAR;
    depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth.cycle = true;

    // Every draw is an instance: opaque world draws grouped by mesh (one draw
    // call per mesh), then transparent ones back to front, then HUD rectangles.
    struct Batch {
        MeshId mesh;
        std::uint32_t first;
        std::uint32_t count;
    };
    m_instances.clear();
    std::vector<Batch> opaque, transparent, overlay;
    auto instanceOf = [](const DrawItem& d) {
        return Instance{d.model, d.color, glm::vec4(static_cast<float>(d.material), d.gridCellSize, 0.0f, 0.0f)};
    };
    std::stable_sort(m_draws.begin(), m_draws.end(),
                     [](const DrawItem& a, const DrawItem& b) { return a.mesh < b.mesh; });
    for (const DrawItem& d : m_draws) {
        const auto index = static_cast<std::uint32_t>(m_instances.size());
        if (!opaque.empty() && opaque.back().mesh == d.mesh)
            ++opaque.back().count;
        else
            opaque.push_back({d.mesh, index, 1});
        m_instances.push_back(instanceOf(d));
    }
    // Back to front by distance from the camera to each item's origin.
    std::sort(m_transparent.begin(), m_transparent.end(), [&](const DrawItem& a, const DrawItem& b) {
        const glm::vec3 pa(a.model[3]), pb(b.model[3]);
        return glm::dot(pa - cameraPos, pa - cameraPos) > glm::dot(pb - cameraPos, pb - cameraPos);
    });
    for (const DrawItem& d : m_transparent) {
        transparent.push_back({d.mesh, static_cast<std::uint32_t>(m_instances.size()), 1});
        m_instances.push_back(instanceOf(d));
    }
    const glm::vec2 size{static_cast<float>(width), static_cast<float>(height)};
    for (const RectItem& r : m_rects) {
        // The unit quad's (x, y) -> pixels origin + u x + v y -> NDC
        // (bottom-left origin, -1..1).
        const glm::vec2 k{2.0f / size.x, -2.0f / size.y};
        glm::mat4 m(1.0f);
        m[0] = glm::vec4(r.u * k, 0.0f, 0.0f);
        m[1] = glm::vec4(r.v * k, 0.0f, 0.0f);
        m[3] = glm::vec4(r.origin.x * k.x - 1.0f, 1.0f + r.origin.y * k.y, 0.0f, 1.0f);
        overlay.push_back({m_quad, static_cast<std::uint32_t>(m_instances.size()), 1});
        m_instances.push_back({m, r.color, glm::vec4(static_cast<float>(Material::Unlit), 0.0f, 0.0f, 0.0f)});
    }
    m_lastDrawCalls = static_cast<std::uint32_t>(opaque.size() + transparent.size() + overlay.size());
    if (!uploadInstances(cmd)) {
        SDL_SubmitGPUCommandBuffer(cmd); // can't cancel once the swapchain texture is acquired
        return false;
    }

    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &color, 1, &depth);

    FSUniforms fs{};
    fs.lightDir = glm::vec4(glm::normalize(lightDirection), 0.0f);
    fs.cameraPos = glm::vec4(cameraPos, 1.0f);
    fs.fogColor = glm::vec4(skyColor, 80.0f);
    SDL_PushGPUFragmentUniformData(cmd, 0, &fs, sizeof(fs));
    VSUniforms vs{viewProj};
    SDL_PushGPUVertexUniformData(cmd, 0, &vs, sizeof(vs));

    auto drawBatch = [&](const Batch& b) {
        const GpuMesh& mesh = m_meshes[b.mesh];
        const SDL_GPUBufferBinding bindings[2] = {{mesh.vertices, 0},
                                                  {m_instanceBuffer, b.first * Uint32(sizeof(Instance))}};
        SDL_GPUBufferBinding ib{mesh.indices, 0};
        SDL_BindGPUVertexBuffers(pass, 0, bindings, 2);
        SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
        SDL_DrawGPUIndexedPrimitives(pass, mesh.indexCount, b.count, 0, 0, 0);
    };

    // The world goes in the scene rectangle, if there is one.
    const SDL_Rect full{0, 0, static_cast<int>(width), static_cast<int>(height)};
    const bool inRect = m_sceneMax.x > m_sceneMin.x + 1.0f && m_sceneMax.y > m_sceneMin.y + 1.0f;
    if (inRect) {
        const float x0 = std::clamp(m_sceneMin.x, 0.0f, size.x), y0 = std::clamp(m_sceneMin.y, 0.0f, size.y);
        const float x1 = std::clamp(m_sceneMax.x, x0 + 1.0f, size.x), y1 = std::clamp(m_sceneMax.y, y0 + 1.0f, size.y);
        const SDL_GPUViewport viewport{x0, y0, x1 - x0, y1 - y0, 0.0f, 1.0f};
        SDL_SetGPUViewport(pass, &viewport);
        const SDL_Rect scissor{static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x1 - x0),
                               static_cast<int>(y1 - y0)};
        SDL_SetGPUScissor(pass, &scissor);
    }

    SDL_BindGPUGraphicsPipeline(pass, m_worldPipeline);
    for (const Batch& b : opaque)
        drawBatch(b);

    if (!transparent.empty()) {
        SDL_BindGPUGraphicsPipeline(pass, m_transparentPipeline);
        for (const Batch& b : transparent)
            drawBatch(b);
    }

    if (inRect) {
        const SDL_GPUViewport viewport{0.0f, 0.0f, size.x, size.y, 0.0f, 1.0f};
        SDL_SetGPUViewport(pass, &viewport);
        SDL_SetGPUScissor(pass, &full);
    }

    if (!overlay.empty()) {
        SDL_BindGPUGraphicsPipeline(pass, m_overlayPipeline);
        vs.viewProj = glm::mat4(1.0f); // rectangles are already in NDC
        SDL_PushGPUVertexUniformData(cmd, 0, &vs, sizeof(vs));
        int clip = -1;
        for (std::size_t i = 0; i < overlay.size(); ++i) {
            const RectItem& r = m_rects[i];
            if (r.clip != clip) {
                clip = r.clip;
                SDL_Rect rect = full;
                if (clip >= 0) {
                    const ClipRect& c = m_clips[static_cast<std::size_t>(clip)];
                    rect.x = std::clamp(static_cast<int>(c.min.x), 0, rect.w);
                    rect.y = std::clamp(static_cast<int>(c.min.y), 0, rect.h);
                    rect.w = std::clamp(static_cast<int>(c.max.x), rect.x, full.w) - rect.x;
                    rect.h = std::clamp(static_cast<int>(c.max.y), rect.y, full.h) - rect.y;
                }
                SDL_SetGPUScissor(pass, &rect);
            }
            drawBatch(overlay[i]);
        }
        SDL_SetGPUScissor(pass, &full);
    }

    SDL_EndGPURenderPass(pass);
    if (m_uiLayer)
        m_uiLayer(cmd, swapchain, width, height);
    SDL_SubmitGPUCommandBuffer(cmd);
    m_draws.clear();
    m_transparent.clear();
    m_rects.clear();
    m_clips.clear();
    m_currentClip = -1;
    return true;
}

} // namespace tg::render
