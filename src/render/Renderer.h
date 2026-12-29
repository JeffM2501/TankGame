#pragma once

// SDL_GPU renderer: indexed meshes with a lit / grid / unlit shading and a
// PBR material (glTF's metallic-roughness, with textures), plus screen-space
// rectangles for the HUD. Draws are queued during the frame and submitted
// together by Render(), all instanced: opaque draws of the same mesh and
// material (every crate of a kind, every wall box) become one draw call.
//
// The world is lit in linear light into an HDR target: metallic-roughness
// (GGX) shading under the sun, with cascaded shadow maps, and the procedural
// sky's ambient light and reflections (render/Sky); then it is tone-mapped to
// the window. Colours passed to DrawMesh are display (sRGB) colours, as they
// always were; glTF material factors are linear, as glTF defines them. HUD
// rectangles and the UI layer are drawn after tone mapping, unchanged.
//
// Effects (render/Effects, each switched on by EffectSettings): up to 16
// short-lived point lights in the world shader; SSAO from the depth buffer,
// darkening the lit scene; hit decals drawn over it from the depth buffer;
// bloom (a downsampled chain, mixed in before tone mapping); FXAA on the
// tone-mapped image.

#include "core/FrameProfile.h"
#include "render/Effects.h"
#include "render/Shadows.h"
#include "render/Sky.h"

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
struct SDL_GPURenderPass;
struct SDL_GPUSampler;

namespace tg::render
{

struct Vertex
{
    glm::vec3 position{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    glm::vec2 uv{0.0f};
    glm::vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f}; // w: the bitangent's handedness
};

enum class Material : std::uint8_t
{
    LIT = 0,
    GRID = 1,  // auto-repeating world-space grid (architecture)
    UNLIT = 2, // flat colour (effects)
    TILED = 3, // the surface's textures repeated in world space, every gridCellSize metres (map shapes)
    // A forcefield, unlit and glowing: a hexagon lattice in the mesh's own space
    // (gridCellSize hexagons per unit), bright where seen edge-on. uvOffset.x is
    // the time (it shimmers), uvOffset.y > 0 fades it out at the mesh's UV
    // border (a panel; 0 for closed shapes); teamMask flashes it (0..1).
    SHIELD = 4,
    // An energy beam on a tube along Z (MakeBeamTube), unlit and glowing: soft
    // edges round a hot core, from any side. gridCellSize is its length (m),
    // uvOffset.x the time, uvOffset.y its style (BeamStyle).
    BEAM = 5,
};

// What a beam looks like (Material::BEAM).
enum class BeamStyle : std::uint8_t
{
    LASER = 0,      // a white-hot core in a coloured sheath, streaks racing along
    DESIGNATOR = 1, // a thin line of marching dashes
    REPAIR = 2,     // a wide, wavy stream, strands twisting along it toward the target
};

using MeshId = std::uint32_t;
inline constexpr MeshId INVALID_MESH = ~0u;

using TextureId = std::uint32_t;
inline constexpr TextureId INVALID_TEXTURE = ~0u;

// glTF's metallic-roughness material. Factors are linear; textures multiply
// them (base colour and emissive are sRGB images, the rest linear).
struct PbrMaterial
{
    glm::vec4 baseColor{1.0f};
    float metallic = 0.0f;
    float roughness = 1.0f;
    float normalScale = 1.0f;
    float occlusionStrength = 1.0f;
    glm::vec3 emissive{0.0f};
    TextureId baseColorTexture = INVALID_TEXTURE;
    TextureId metallicRoughnessTexture = INVALID_TEXTURE; // G roughness, B metallic
    TextureId normalTexture = INVALID_TEXTURE;
    TextureId occlusionTexture = INVALID_TEXTURE; // R
    TextureId emissiveTexture = INVALID_TEXTURE;
    // How much a team colour repaints it (DrawMesh's teamMask): 0-1, or below
    // 0 to follow its metallic texture (painted where it isn't metal).
    float teamPaint = 0.0f;
};

using MaterialId = std::uint32_t;
// White, not metallic, fully rough, no textures: what plain coloured meshes use.
inline constexpr MaterialId DEFAULT_MATERIAL = 0;

struct MeshData
{
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
};

// Per-vertex tangents (xyz, w the bitangent's handedness) from positions,
// normals and UVs, for meshes that don't carry them. Where the UVs give no
// direction, any tangent perpendicular to the normal.
void GenerateTangents(MeshData& mesh);

// Generated meshes have UVs (0..1 across each face) and tangents.
// Unit cube centred on the origin (-0.5..0.5), outward CCW faces.
MeshData MakeCube();
// An open tube along Z, radius 0.5, from z -0.5 to 0.5, with UVs (u round,
// v along), in `rings` sections along it (room for a wave). Beams.
MeshData MakeBeamTube(int segments = 12, int rings = 96);
// A curved panel: the part of the unit sphere (radius 1, centred on the
// origin) facing +Z, `arcDegrees` wide, from `lowDegrees` to `highDegrees`
// up; UVs 0..1 across it. Directional shields.
MeshData MakeShieldArc(float arcDegrees, float lowDegrees = -25.0f, float highDegrees = 40.0f);
// Ramp in the unit cube: bottom at y = -0.5, its top rising from the -Z edge
// (y = -0.5) to the +Z edge (y = 0.5).
MeshData MakeWedge();
// Upright cylinder of unit diameter and height, centred on the origin.
MeshData MakeCylinder(int segments = 24);
// Square in the XZ plane, centred, facing +Y.
MeshData MakeGroundPlane(float halfSize);
// Unit-diameter UV sphere centred on the origin.
MeshData MakeSphere(int segments = 16, int rings = 10);

class Renderer
{
public:
    Renderer() = default;
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool Init(SDL_Window* window, const std::filesystem::path& shaderDir, std::string* error);
    void Shutdown();

    MeshId CreateMesh(const MeshData& data);
    // RGBA8 pixels, rows top to bottom; mipmapped. `srgb` for colour images.
    TextureId CreateTexture(const std::uint8_t* rgba, int width, int height, bool srgb);
    MaterialId CreateMaterial(const PbrMaterial& material);
    // Changes a material in place (the editor, as a material is edited).
    void UpdateMaterial(MaterialId id, const PbrMaterial& material);

    [[nodiscard]] const char* BackendName() const;
    // Drawable size in pixels.
    [[nodiscard]] glm::ivec2 PixelSize() const;

    // Queue draws for this frame. Colours with alpha < 1 are drawn after the
    // opaque ones, blended, back to front, without writing depth. With
    // teamMask > 0, color.rgb is a team colour rather than a multiplier: it
    // recolours the material's painted areas (PbrMaterial::teamPaint) at their
    // own brightness and leaves the rest alone; teamMask is how far.
    // `uvOffset` is added to the mesh's texture coordinates (sliding treads).
    void DrawMesh(MeshId mesh, const glm::mat4& model, const glm::vec4& color, Material material = Material::LIT,
                  float gridCellSize = 2.0f, MaterialId surface = DEFAULT_MATERIAL, float teamMask = 0.0f,
                  glm::vec2 uvOffset = glm::vec2(0.0f));
    // The sphere around a mesh's vertices (its own space); radius 0 when unknown.
    [[nodiscard]] std::pair<glm::vec3, float> MeshBounds(MeshId mesh) const;
    // A point light or a hit decal for this frame (render/Effects); dropped when
    // its effect is switched off. The renderer shades the MAX_FRAME_LIGHTS that
    // matter most and draws up to MAX_FRAME_DECALS decals.
    void AddLight(const PointLight& light)
    {
        m_lights.push_back(light);
    }
    void AddDecal(const Decal& decal)
    {
        m_decals.push_back(decal);
    }
    // Screen-space rectangle in pixels (origin top-left).
    void DrawRect(glm::vec2 minPx, glm::vec2 maxPx, const glm::vec4& color);
    // Screen-space parallelogram: corners origin, origin + u, origin + u + v, origin + v.
    void DrawQuad(glm::vec2 originPx, glm::vec2 uPx, glm::vec2 vPx, const glm::vec4& color);
    // Rectangles and quads queued after this are clipped to the given pixel
    // rectangle until ClearClip().
    void SetClip(glm::vec2 minPx, glm::vec2 maxPx);
    void ClearClip();

    // Renders queued draws and presents. Returns false on a fatal GPU error.
    bool Render(const glm::mat4& viewProj, const glm::vec3& cameraPos);
    // Where the world is drawn, in pixels (origin top-left): the projection
    // maps to this rectangle. Empty (the default) is the whole window. HUD
    // rectangles and the UI layer always use the whole window.
    void SetSceneRect(glm::vec2 minPx, glm::vec2 maxPx)
    {
        m_sceneMin = minPx;
        m_sceneMax = maxPx;
    }
    void ClearSceneRect()
    {
        m_sceneMin = m_sceneMax = glm::vec2(0.0f);
    }

    // Called each frame after the scene and HUD pass has ended, before submit,
    // to draw a UI layer on top (it records its own passes, loading the target).
    using LayerCallback = std::function<void(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, std::uint32_t width,
                                             std::uint32_t height)>;
    void SetUiLayer(LayerCallback callback)
    {
        m_uiLayer = std::move(callback);
    }

    // Draw calls the last Render() issued (instanced batches, including HUD
    // rectangles and the shadow casters, which are also counted on their own).
    [[nodiscard]] std::uint32_t LastDrawCalls() const
    {
        return m_lastDrawCalls;
    }
    [[nodiscard]] std::uint32_t LastShadowDrawCalls() const
    {
        return m_lastShadowDrawCalls;
    }

    // Waits for the screen's refresh (on at first). Off falls back to on
    // where the window can't do without it; returns what it is now.
    bool SetVsync(bool on);

    // Shadow map size, cascades and distance (render/Shadows); takes effect
    // on the next frame.
    void SetQuality(Quality quality)
    {
        m_quality = quality;
    }
    [[nodiscard]] Quality GetQuality() const
    {
        return m_quality;
    }
    // Bloom, FXAA, SSAO, lights and decals, each on or off (EffectsFor gives a preset's).
    void SetEffects(const EffectSettings& effects)
    {
        m_effects = effects;
    }
    [[nodiscard]] const EffectSettings& Effects() const
    {
        return m_effects;
    }
    // Distance fog (fading to the sky past 80 m); the editor turns it off.
    void SetFog(bool on)
    {
        m_fog = on;
    }
    [[nodiscard]] bool Fog() const
    {
        return m_fog;
    }
    // Where the CPU side of each frame goes ("render: ..." sections), or null.
    void SetProfile(FrameProfile* profile)
    {
        m_profile = profile;
    }
    // Times the GPU on the next frame: it is sent in parts (shadows, scene,
    // post-processing, then the window and UI), each waited for, so that
    // frame runs slower; TakeGpuTimes then hands the parts' times over once.
    void RequestGpuTiming()
    {
        m_gpuProbe = true;
    }
    bool TakeGpuTimes(std::vector<std::pair<std::string_view, double>>& out);
    // Opaque draws left out of the last frame for being out of view.
    [[nodiscard]] std::uint32_t LastCulled() const
    {
        return m_lastCulled;
    }
    // Lights shaded and decals drawn in the last frame.
    [[nodiscard]] std::size_t LastLightCount() const
    {
        return m_lastLights;
    }
    [[nodiscard]] std::size_t LastDecalCount() const
    {
        return m_lastDecals;
    }

    [[nodiscard]] SDL_GPUDevice* Device() const
    {
        return m_device;
    }
    [[nodiscard]] SDL_Window* Window() const
    {
        return m_window;
    }

    glm::vec3 skyColor{0.55f, 0.68f, 0.82f}; // display colour; the sky is rebuilt when it changes
    glm::vec3 lightDirection{-0.4f, -0.8f, -0.45f};
    float exposure = 1.0f; // scales the HDR image before tone mapping

private:
    struct GpuMesh
    {
        SDL_GPUBuffer* vertices = nullptr;
        SDL_GPUBuffer* indices = nullptr;
        std::uint32_t indexCount = 0;
        glm::vec3 boundsCenter{0.0f}; // a sphere around the vertices, for shadow culling
        float boundsRadius = 0.0f;
    };
    // Per-instance vertex data (slot 1); matches VSInput in world.hlsl.
    struct Instance
    {
        glm::mat4 model;
        glm::vec4 color;
        glm::vec4 params; // x: shading, y: grid cell size, z: team mask
        glm::vec4 extra;  // xy: texture coordinate offset
    };
    struct DrawItem
    {
        MeshId mesh;
        glm::mat4 model;
        glm::vec4 color;
        Material material;
        float gridCellSize;
        MaterialId surface;
        float teamMask;
        glm::vec2 uvOffset;
    };
    struct RectItem
    {
        glm::vec2 origin;
        glm::vec2 u;
        glm::vec2 v;
        glm::vec4 color;
        int clip; // index into m_clips, -1 = none
    };
    struct ClipRect
    {
        glm::vec2 min;
        glm::vec2 max;
    };

    bool EnsureTargets(std::uint32_t width, std::uint32_t height);
    bool EnsureShadowMap(const ShadowSettings& settings);
    // Rebuilds the sky's ambient light and reflection cube if the sky changed.
    bool EnsureSky();
    bool UploadInstances(SDL_GPUCommandBuffer* cmd);
    // Binds a material's textures and pushes its factors (fragment uniform slot 1).
    void BindMaterial(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass, MaterialId id);

    SDL_Window* m_window = nullptr;
    SDL_GPUDevice* m_device = nullptr;
    LayerCallback m_uiLayer;
    SDL_GPUGraphicsPipeline* m_worldPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_overlayPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_transparentPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_tonemapPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_skyPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_shadowPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_ssaoPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_aoBlurPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_aoApplyPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_decalPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_bloomDownPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_bloomUpPipeline = nullptr;
    SDL_GPUGraphicsPipeline* m_fxaaPipeline = nullptr;
    EffectSettings m_effects;
    bool m_fog = true;
    std::vector<PointLight> m_lights;
    std::vector<Decal> m_decals;
    std::size_t m_lastLights = 0;
    std::size_t m_lastDecals = 0;
    SDL_GPUTexture* m_shadowMap = nullptr; // the cascades side by side
    int m_shadowFormat = 0;
    int m_shadowMapSize = 0;
    int m_shadowCascades = 0;
    Quality m_quality = Quality::HIGH;
    SDL_GPUSampler* m_shadowSampler = nullptr;      // depth comparison, filtered
    SDL_GPUSampler* m_environmentSampler = nullptr; // clamped, trilinear
    SDL_GPUTexture* m_environment = nullptr;        // the sky, prefiltered (render/Sky)
    int m_environmentLevels = 0;
    SkyParams m_sky;
    IrradianceSH m_skyIrradiance{};
    glm::vec3 m_skyBuiltFor{-1.0f}, m_skyLightFor{0.0f}; // what m_sky was made from
    SDL_GPUTexture* m_depth = nullptr;
    SDL_GPUTexture* m_hdr = nullptr;      // the lit scene, linear, before tone mapping
    SDL_GPUTexture* m_ao = nullptr;       // SSAO, half size
    SDL_GPUTexture* m_aoBlur = nullptr;   // and smoothed
    SDL_GPUTexture* m_ldr = nullptr;      // tone-mapped, FXAA's input
    std::vector<SDL_GPUTexture*> m_bloom; // half size, then halving
    int m_swapchainFormat = 0;
    SDL_GPUSampler* m_pointSampler = nullptr; // clamped, nearest: the depth buffer
    TextureId m_black = INVALID_TEXTURE;      // no bloom
    MeshId m_cube = INVALID_MESH;             // decal volumes
    std::uint32_t m_targetWidth = 0;
    std::uint32_t m_targetHeight = 0;
    int m_depthFormat = 0;
    SDL_GPUSampler* m_materialSampler = nullptr; // repeat, trilinear, anisotropic
    SDL_GPUSampler* m_clampSampler = nullptr;    // the HDR target
    std::vector<GpuMesh> m_meshes;
    std::vector<SDL_GPUTexture*> m_textures;
    std::vector<PbrMaterial> m_materials;
    TextureId m_white = INVALID_TEXTURE, m_whiteSrgb = INVALID_TEXTURE, m_flatNormal = INVALID_TEXTURE;
    MeshId m_quad = INVALID_MESH;
    std::vector<DrawItem> m_draws;
    std::vector<Instance> m_instances;
    SDL_GPUBuffer* m_instanceBuffer = nullptr;
    SDL_GPUTransferBuffer* m_instanceTransfer = nullptr;
    std::uint32_t m_instanceCapacity = 0; // bytes
    std::uint32_t m_lastDrawCalls = 0;
    std::uint32_t m_lastCulled = 0;
    FrameProfile* m_profile = nullptr;
    bool m_gpuProbe = false;
    bool m_gpuTimesReady = false;
    std::vector<std::pair<std::string_view, double>> m_gpuTimes;
    std::uint32_t m_lastShadowDrawCalls = 0;
    std::vector<DrawItem> m_transparent;
    std::vector<RectItem> m_rects;
    std::vector<ClipRect> m_clips;
    int m_currentClip = -1;
    glm::vec2 m_sceneMin{0.0f}, m_sceneMax{0.0f};
};

} // namespace tg::render
