#pragma once

// Frame effects on the CPU side: the switches (bloom, FXAA, SSAO, dynamic
// lights, hit decals) and what each quality preset turns on; short-lived
// point lights (muzzle flashes, explosions, burning wrecks) and hit decals
// (scorch marks that fade), each a pool with a fixed capacity; and choosing
// which lights the renderer shades this frame. The renderer draws what these
// hand it (Renderer::AddLight / AddDecal); nothing here touches the GPU.

#include "render/Shadows.h"

#include <glm/vec3.hpp>

#include <array>
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace tg::render
{

struct EffectSettings
{
    bool bloom = true;
    bool fxaa = true;
    bool ssao = true;
    bool lights = true; // dynamic point lights
    bool decals = true; // hit decals

    bool operator==(const EffectSettings&) const = default;
};

// Low: FXAA and decals. Medium: also bloom and dynamic lights. High: also SSAO.
EffectSettings EffectsFor(Quality quality);

// The switches by name (settings files, the menu): bloom, fxaa, ssao, lights, decals.
inline constexpr std::array<std::string_view, 5> EFFECT_NAMES = {"bloom", "fxaa", "ssao", "lights", "decals"};
// The switch with that name; null for any other.
bool* EffectSwitch(EffectSettings& effects, std::string_view name);

struct PointLight
{
    glm::vec3 position{0.0f};
    glm::vec3 color{1.0f}; // linear, times its intensity
    float radius = 6.0f;   // no light past this distance
};

struct Decal
{
    glm::vec3 center{0.0f};
    float radius = 1.0f;  // a scorch over the surfaces within this distance
    float opacity = 1.0f; // 0-1
};

// The lights the shader takes in one frame.
inline constexpr std::size_t MAX_FRAME_LIGHTS = 16;
// Decals drawn in one frame (one instanced draw).
inline constexpr std::size_t MAX_FRAME_DECALS = 256;

// The `max` lights that matter most from `camera`: the brightest for their
// distance, ignoring those whose light can't reach within `range` of it.
std::vector<PointLight> SelectLights(std::span<const PointLight> lights, const glm::vec3& camera, std::size_t max,
                                     float range = 150.0f);

// Short-lived lights: each fades out over its life; a flickering one (a
// burning wreck) wavers as it does. When full, a new light replaces the one
// closest to going out.
class LightPool
{
public:
    explicit LightPool(std::size_t capacity = 64) : m_capacity(capacity)
    {
    }

    void Add(const glm::vec3& position, const glm::vec3& color, float radius, float life, bool flicker = false);
    void Update(float dt);
    // The live lights at their current brightness.
    void Collect(std::vector<PointLight>& out) const;
    void Clear()
    {
        m_entries.clear();
    }

    [[nodiscard]] std::size_t Size() const
    {
        return m_entries.size();
    }
    [[nodiscard]] std::size_t Capacity() const
    {
        return m_capacity;
    }

private:
    struct Entry
    {
        PointLight light;
        float age = 0.0f;
        float life = 0.1f;
        bool flicker = false;
        float phase = 0.0f;
    };
    std::vector<Entry> m_entries;
    std::size_t m_capacity;
    float m_time = 0.0f;
};

// Hit decals: each lasts `life` seconds, fading over its last `fade`; when
// full, a new one replaces the oldest.
class DecalPool
{
public:
    explicit DecalPool(std::size_t capacity = 128, float life = 20.0f, float fade = 6.0f)
        : m_capacity(capacity), m_life(life), m_fade(fade)
    {
    }

    void Add(const glm::vec3& center, float radius);
    void Update(float dt);
    void Collect(std::vector<Decal>& out) const;
    void Clear()
    {
        m_entries.clear();
    }

    [[nodiscard]] std::size_t Size() const
    {
        return m_entries.size();
    }
    [[nodiscard]] std::size_t Capacity() const
    {
        return m_capacity;
    }

private:
    struct Entry
    {
        Decal decal;
        float age = 0.0f;
    };
    std::vector<Entry> m_entries; // oldest first
    std::size_t m_capacity;
    float m_life;
    float m_fade;
};

} // namespace tg::render
