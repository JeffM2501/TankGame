#include "render/Effects.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>

namespace tg::render
{

EffectSettings EffectsFor(Quality quality)
{
    switch (quality)
    {
    case Quality::LOW:
        return {false, true, false, false, true};
    case Quality::MEDIUM:
        return {true, true, false, true, true};
    case Quality::HIGH:
        break;
    }
    return {true, true, true, true, true};
}

bool* EffectSwitch(EffectSettings& effects, std::string_view name)
{
    if (name == "bloom")
    {
        return &effects.bloom;
    }
    if (name == "fxaa")
    {
        return &effects.fxaa;
    }
    if (name == "ssao")
    {
        return &effects.ssao;
    }
    if (name == "lights")
    {
        return &effects.lights;
    }
    if (name == "decals")
    {
        return &effects.decals;
    }
    return nullptr;
}

std::vector<PointLight> SelectLights(std::span<const PointLight> lights, const glm::vec3& camera, std::size_t max,
                                     float range)
{
    struct Scored
    {
        float score;
        std::size_t index;
    };
    std::vector<Scored> scored;
    scored.reserve(lights.size());
    for (std::size_t i = 0; i < lights.size(); ++i)
    {
        const PointLight& l = lights[i];
        const float distance = glm::length(l.position - camera);
        const float brightness = std::max({l.color.r, l.color.g, l.color.b});
        if (brightness <= 0.0f || l.radius <= 0.0f || distance - l.radius > range)
        {
            continue;
        }
        // Brightness over distance (beyond its own reach): near, bright lights first.
        const float reach = std::max(distance - l.radius, 1.0f);
        scored.push_back({brightness * l.radius / reach, i});
    }
    const std::size_t keep = std::min(max, scored.size());
    std::partial_sort(scored.begin(), scored.begin() + static_cast<std::ptrdiff_t>(keep), scored.end(),
                      [](const Scored& a, const Scored& b)
                      {
                          return a.score > b.score;
                      });
    std::vector<PointLight> out;
    out.reserve(keep);
    for (std::size_t i = 0; i < keep; ++i)
    {
        out.push_back(lights[scored[i].index]);
    }
    return out;
}

void LightPool::Add(const glm::vec3& position, const glm::vec3& color, float radius, float life, bool flicker)
{
    if (m_capacity == 0 || life <= 0.0f)
    {
        return;
    }
    Entry e{{position, color, radius}, 0.0f, life, flicker, static_cast<float>(m_entries.size()) * 1.7f + m_time};
    if (m_entries.size() < m_capacity)
    {
        m_entries.push_back(e);
        return;
    }
    // Full: replace the one with the least life left.
    auto soonest = std::min_element(m_entries.begin(), m_entries.end(),
                                    [](const Entry& a, const Entry& b)
                                    {
                                        return a.life - a.age < b.life - b.age;
                                    });
    *soonest = e;
}

void LightPool::Update(float dt)
{
    m_time += dt;
    for (Entry& e : m_entries)
    {
        e.age += dt;
    }
    std::erase_if(m_entries,
                  [](const Entry& e)
                  {
                      return e.age >= e.life;
                  });
}

void LightPool::Collect(std::vector<PointLight>& out) const
{
    for (const Entry& e : m_entries)
    {
        const float t = std::clamp(e.age / e.life, 0.0f, 1.0f);
        float k = (1.0f - t) * (1.0f - t); // quick to dim, slow to go out
        if (e.flicker)
        {
            k = 1.0f - t * t; // a fire burns until near its end
            const float w = m_time * 11.0f + e.phase;
            k *= 0.75f + 0.15f * std::sin(w) + 0.1f * std::sin(w * 2.7f + 1.3f);
        }
        if (k > 0.0f)
        {
            out.push_back({e.light.position, e.light.color * k, e.light.radius});
        }
    }
}

void DecalPool::Add(const glm::vec3& center, float radius)
{
    if (m_capacity == 0 || radius <= 0.0f)
    {
        return;
    }
    if (m_entries.size() >= m_capacity)
    {
        m_entries.erase(m_entries.begin()); // the oldest
    }
    m_entries.push_back({{center, radius, 1.0f}, 0.0f});
}

void DecalPool::Update(float dt)
{
    for (Entry& e : m_entries)
    {
        e.age += dt;
    }
    std::erase_if(m_entries,
                  [&](const Entry& e)
                  {
                      return e.age >= m_life;
                  });
}

void DecalPool::Collect(std::vector<Decal>& out) const
{
    for (const Entry& e : m_entries)
    {
        const float left = m_life - e.age;
        const float opacity = m_fade > 0.0f ? std::clamp(left / m_fade, 0.0f, 1.0f) : 1.0f;
        out.push_back({e.decal.center, e.decal.radius, opacity});
    }
}

} // namespace tg::render
