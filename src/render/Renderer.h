#pragma once

// Minimal SDL_GPU renderer: indexed meshes with a lit / grid / unlit material,
// plus screen-space rectangles for the HUD. Draws are queued during the frame
// and submitted together by render(), all instanced: opaque draws of the same
// mesh (every crate of a kind, every wall box) become one draw call.

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

struct SDL_Window;
struct SDL_GPUDevice;
struct SDL_GPUBuffer;
struct SDL_GPUTransferBuffer;
struct SDL_GPUGraphicsPipeline;
struct SDL_GPUTexture;
struct SDL_GPUCommandBuffer;

namespace tg::render {

struct Vertex {
    glm::vec3 position;
    glm::vec3 normal;
};

enum class Material : std::uint8_t {
    Lit = 0,
    Grid = 1,  // auto-repeating world-space grid (architecture)
    Unlit = 2, // flat colour (effects)
};

using MeshId = std::uint32_t;
inline constexpr MeshId kInvalidMesh = ~0u;

struct MeshData {
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
};

// Unit cube centred on the origin (-0.5..0.5), outward CCW faces.
MeshData makeCube();
// Ramp in the unit cube: bottom at y = -0.5, its top rising from the -Z edge
// (y = -0.5) to the +Z edge (y = 0.5).
MeshData makeWedge();
// Upright cylinder of unit diameter and height, centred on the origin.
MeshData makeCylinder(int segments = 24);
// Square in the XZ plane, centred, facing +Y.
MeshData makeGroundPlane(float halfSize);
// Unit-diameter UV sphere centred on the origin.
MeshData makeSphere(int segments = 16, int rings = 10);

class Renderer {
public:
    Renderer() = default;
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool init(SDL_Window* window, const std::filesystem::path& shaderDir, std::string* error);
    void shutdown();

    MeshId createMesh(const MeshData& data);

    [[nodiscard]] const char* backendName() const;
    // Drawable size in pixels.
    [[nodiscard]] glm::ivec2 pixelSize() const;

    // Queue draws for this frame. Colours with alpha < 1 are drawn after the
    // opaque ones, blended, back to front, without writing depth.
    void drawMesh(MeshId mesh, const glm::mat4& model, const glm::vec4& color, Material material = Material::Lit,
                  float gridCellSize = 2.0f);
    // Screen-space rectangle in pixels (origin top-left).
    void drawRect(glm::vec2 minPx, glm::vec2 maxPx, const glm::vec4& color);
    // Screen-space parallelogram: corners origin, origin + u, origin + u + v, origin + v.
    void drawQuad(glm::vec2 originPx, glm::vec2 uPx, glm::vec2 vPx, const glm::vec4& color);
    // Rectangles and quads queued after this are clipped to the given pixel
    // rectangle until clearClip().
    void setClip(glm::vec2 minPx, glm::vec2 maxPx);
    void clearClip();

    // Renders queued draws and presents. Returns false on a fatal GPU error.
    bool render(const glm::mat4& viewProj, const glm::vec3& cameraPos);
    // Where the world is drawn, in pixels (origin top-left): the projection
    // maps to this rectangle. Empty (the default) is the whole window. HUD
    // rectangles and the UI layer always use the whole window.
    void setSceneRect(glm::vec2 minPx, glm::vec2 maxPx) { m_sceneMin = minPx; m_sceneMax = maxPx; }
    void clearSceneRect() { m_sceneMin = m_sceneMax = glm::vec2(0.0f); }

    // Called each frame after the scene and HUD pass has ended, before submit,
    // to draw a UI layer on top (it records its own passes, loading the target).
    using LayerCallback = std::function<void(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target,
                                             std::uint32_t width, std::uint32_t height)>;
    void setUiLayer(LayerCallback callback) { m_uiLayer = std::move(callback); }

    // Draw calls the last render() issued (instanced batches, including HUD rectangles).
    [[nodiscard]] std::uint32_t lastDrawCalls() const { return m_lastDrawCalls; }

    [[nodiscard]] SDL_GPUDevice* device() const { return m_device; }
    [[nodiscard]] SDL_Window* window() const { return m_window; }

    glm::vec3 skyColor{0.55f, 0.68f, 0.82f};
    glm::vec3 lightDirection{-0.4f, -0.8f, -0.45f};

private:
    struct GpuMesh {
        SDL_GPUBuffer* vertices = nullptr;
        SDL_GPUBuffer* indices = nullptr;
        std::uint32_t indexCount = 0;
    };
    // Per-instance vertex data (slot 1); matches VSInput in world.hlsl.
    struct Instance {
        glm::mat4 model;
        glm::vec4 color;
        glm::vec4 params; // x: material, y: grid cell size
    };
    struct DrawItem {
        MeshId mesh;
        glm::mat4 model;
        glm::vec4 color;
        Material material;
        float gridCellSize;
    };
    struct RectItem {
        glm::vec2 origin;
        glm::vec2 u;
        glm::vec2 v;
        glm::vec4 color;
        int clip; // index into m_clips, -1 = none
    };
    struct ClipRect {
        glm::vec2 min;
        glm::vec2 max;
    };

    bool ensureDepthTexture(std::uint32_t width, std::uint32_t height);
    bool uploadInstances(SDL_GPUCommandBuffer* cmd);

    SDL_Window* m_window = nullptr;
    SDL_GPUDevice* m_device = nullptr;
    LayerCallback m_uiLayer;
    SDL_GPUGraphicsPipeline* m_worldPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_overlayPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_transparentPipeline = nullptr;
    SDL_GPUTexture* m_depth = nullptr;
    std::uint32_t m_depthWidth = 0;
    std::uint32_t m_depthHeight = 0;
    int m_depthFormat = 0;
    std::vector<GpuMesh> m_meshes;
    MeshId m_quad = kInvalidMesh;
    std::vector<DrawItem> m_draws;
    std::vector<Instance> m_instances;
    SDL_GPUBuffer* m_instanceBuffer = nullptr;
    SDL_GPUTransferBuffer* m_instanceTransfer = nullptr;
    std::uint32_t m_instanceCapacity = 0; // bytes
    std::uint32_t m_lastDrawCalls = 0;
    std::vector<DrawItem> m_transparent;
    std::vector<RectItem> m_rects;
    std::vector<ClipRect> m_clips;
    int m_currentClip = -1;
    glm::vec2 m_sceneMin{0.0f}, m_sceneMax{0.0f};
};

} // namespace tg::render
