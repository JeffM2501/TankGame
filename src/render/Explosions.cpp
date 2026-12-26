#include "render/Explosions.h"

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <utility>

namespace tg::render
{

MeshData MakePuff(int subdivisions)
{
    // An icosahedron...
    const float g = (1.0f + std::sqrt(5.0f)) * 0.5f;
    std::vector<glm::vec3> points = {{-1, g, 0},  {1, g, 0},  {-1, -g, 0}, {1, -g, 0}, {0, -1, g},  {0, 1, g},
                                     {0, -1, -g}, {0, 1, -g}, {g, 0, -1},  {g, 0, 1},  {-g, 0, -1}, {-g, 0, 1}};
    std::vector<std::array<std::uint32_t, 3>> faces = {{0, 11, 5}, {0, 5, 1},  {0, 1, 7},   {0, 7, 10}, {0, 10, 11},
                                                       {1, 5, 9},  {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
                                                       {3, 9, 4},  {3, 4, 2},  {3, 2, 6},   {3, 6, 8},  {3, 8, 9},
                                                       {4, 9, 5},  {2, 4, 11}, {6, 2, 10},  {8, 6, 7},  {9, 8, 1}};
    for (glm::vec3& p : points)
    {
        p = glm::normalize(p);
    }
    // ...split, each triangle into four, its new corners pushed out to the sphere...
    for (int s = 0; s < subdivisions; ++s)
    {
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> middles;
        auto middle = [&](std::uint32_t a, std::uint32_t b)
        {
            const auto key = std::minmax(a, b);
            if (const auto it = middles.find(key); it != middles.end())
            {
                return it->second;
            }
            points.push_back(glm::normalize(points[a] + points[b]));
            const auto index = static_cast<std::uint32_t>(points.size() - 1);
            middles.emplace(key, index);
            return index;
        };
        std::vector<std::array<std::uint32_t, 3>> split;
        for (const auto& [a, b, c] : faces)
        {
            const std::uint32_t ab = middle(a, b), bc = middle(b, c), ca = middle(c, a);
            split.insert(split.end(), {{a, ab, ca}, {b, bc, ab}, {c, ca, bc}, {ab, bc, ca}});
        }
        faces = std::move(split);
    }
    // ...and every face flat: its own three corners, all with the face's normal.
    MeshData m;
    for (const auto& [a, b, c] : faces)
    {
        const glm::vec3 pa = points[a] * 0.5f, pb = points[b] * 0.5f, pc = points[c] * 0.5f;
        glm::vec3 n = glm::normalize(glm::cross(pb - pa, pc - pa));
        const bool flip = glm::dot(n, pa + pb + pc) < 0.0f;
        if (flip)
        {
            n = -n;
        }
        const auto base = static_cast<std::uint32_t>(m.vertices.size());
        m.vertices.push_back({pa, n, {0.0f, 0.0f}});
        m.vertices.push_back({flip ? pc : pb, n, {1.0f, 0.0f}});
        m.vertices.push_back({flip ? pb : pc, n, {0.5f, 1.0f}});
        m.indices.insert(m.indices.end(), {base, base + 1, base + 2});
    }
    GenerateTangents(m);
    return m;
}

namespace
{

// A box from a to b, `thickness` across.
glm::mat4 Segment(const glm::vec3& a, const glm::vec3& b, float thickness)
{
    const glm::vec3 d = b - a;
    const float length = glm::length(d);
    if (length < 1e-4f)
    {
        return glm::scale(glm::translate(glm::mat4(1.0f), a), glm::vec3(thickness));
    }
    const float yaw = std::atan2(d.x, d.z);
    const float pitch = std::asin(std::clamp(d.y / length, -1.0f, 1.0f));
    glm::mat4 m = glm::translate(glm::mat4(1.0f), (a + b) * 0.5f);
    m = glm::rotate(m, yaw, glm::vec3(0, 1, 0));
    m = glm::rotate(m, -pitch, glm::vec3(1, 0, 0));
    return glm::scale(m, glm::vec3(thickness, thickness, length));
}

float EaseOut(float t)
{
    return 1.0f - (1.0f - t) * (1.0f - t);
}

// Fire cools from white-hot through yellow and orange to a dull red as it
// fades. HDR: above 1 blooms.
glm::vec4 FireColor(float t)
{
    const glm::vec3 white{3.6f, 2.8f, 1.7f}, yellow{2.8f, 1.45f, 0.35f}, orange{1.5f, 0.42f, 0.07f},
        red{0.32f, 0.06f, 0.02f};
    glm::vec3 c;
    if (t < 0.08f)
    {
        c = glm::mix(white, yellow, t / 0.08f);
    }
    else if (t < 0.35f)
    {
        c = glm::mix(yellow, orange, (t - 0.08f) / 0.27f);
    }
    else
    {
        c = glm::mix(orange, red, std::min((t - 0.35f) / 0.4f, 1.0f));
    }
    const float alpha = 0.92f * (1.0f - std::clamp((t - 0.5f) / 0.5f, 0.0f, 1.0f));
    return {c, alpha};
}

constexpr int RING_SEGMENTS = 28;

} // namespace

Explosions::Explosions(std::uint32_t seed) : m_rng(seed)
{
}

float Explosions::Random(float lo, float hi)
{
    return std::uniform_real_distribution<float>(lo, hi)(m_rng);
}

glm::vec3 Explosions::RandomDirection()
{
    // Uniform on the sphere.
    const float z = Random(-1.0f, 1.0f);
    const float a = Random(0.0f, glm::two_pi<float>());
    const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
    return {r * std::cos(a), z, r * std::sin(a)};
}

void Explosions::Add(const Particle& p)
{
    if (m_particles.size() < MAX_PARTICLES)
    {
        m_particles.push_back(p);
    }
}

void Explosions::Fireball(const glm::vec3& position, float radius, float delay, int puffs)
{
    const float scale = std::sqrt(radius / 3.0f);
    // The flash: brief, white, bigger than the fire.
    Particle flash;
    flash.kind = Kind::FLASH;
    flash.position = position;
    flash.color = {6.0f, 4.6f, 3.0f, 1.0f};
    flash.startSize = radius * 0.4f;
    flash.endSize = radius * 1.3f;
    flash.life = 0.12f;
    flash.age = -delay;
    Add(flash);
    for (int i = 0; i < puffs; ++i)
    {
        Particle p;
        p.kind = Kind::FIRE;
        glm::vec3 d = RandomDirection();
        d.y = std::abs(d.y) * 0.7f + 0.15f; // mostly up and out, not into the ground
        p.position = position + d * radius * Random(0.05f, 0.3f);
        p.velocity = d * radius * Random(1.5f, 3.5f) + glm::vec3(0.0f, radius * Random(0.3f, 0.9f), 0.0f);
        p.drag = 4.0f;
        p.gravity = -2.5f; // hot: it rises
        p.startSize = radius * Random(0.25f, 0.45f);
        p.endSize = radius * Random(0.6f, 0.95f);
        p.life = Random(0.4f, 0.75f) * scale;
        p.age = -delay - Random(0.0f, 0.05f);
        p.spinAxis = RandomDirection();
        p.angle = Random(0.0f, 6.28f);
        p.spin = Random(-2.0f, 2.0f);
        Add(p);
    }
}

void Explosions::Smoke(const glm::vec3& position, float radius, float delay, int puffs, float life)
{
    for (int i = 0; i < puffs; ++i)
    {
        Particle p;
        p.kind = Kind::SMOKE;
        glm::vec3 d = RandomDirection();
        d.y = std::abs(d.y) * 0.5f + 0.2f;
        p.position = position + d * radius * Random(0.1f, 0.4f);
        p.velocity = d * radius * Random(0.5f, 1.4f) + glm::vec3(0.0f, Random(0.6f, 1.6f), 0.0f);
        p.drag = 1.5f;
        p.gravity = -0.6f;
        // Sooty, a little warm (lit from above, a cool sky would turn it blue).
        const float grey = Random(0.07f, 0.15f);
        p.color = {grey * 1.1f, grey, grey * 0.85f, Random(0.38f, 0.55f)};
        p.startSize = radius * Random(0.3f, 0.45f);
        p.endSize = radius * Random(0.75f, 1.05f);
        p.life = life * Random(0.7f, 1.2f);
        p.age = -delay - Random(0.0f, 0.15f);
        p.spinAxis = RandomDirection();
        p.angle = Random(0.0f, 6.28f);
        p.spin = Random(-0.6f, 0.6f);
        Add(p);
    }
}

void Explosions::Sparks(const glm::vec3& position, float speed, int count, const glm::vec3& hot, float delay)
{
    for (int i = 0; i < count; ++i)
    {
        Particle p;
        p.kind = Kind::SPARK;
        glm::vec3 d = RandomDirection();
        d.y = std::abs(d.y) * 0.8f + 0.2f;
        p.position = position;
        p.velocity = glm::normalize(d) * speed * Random(0.35f, 1.0f);
        p.gravity = 14.0f;
        p.drag = 0.5f;
        p.color = {hot, 1.0f};
        p.startSize = Random(0.04f, 0.08f);
        p.endSize = p.startSize * 0.5f;
        p.life = Random(0.35f, 0.9f);
        p.age = -delay;
        Add(p);
    }
}

void Explosions::Debris(const glm::vec3& position, float speed, int count, const glm::vec3& color, float size)
{
    for (int i = 0; i < count; ++i)
    {
        Particle p;
        p.kind = Kind::DEBRIS;
        const float a = Random(0.0f, glm::two_pi<float>());
        const glm::vec3 d = glm::normalize(glm::vec3(std::cos(a), Random(0.7f, 1.6f), std::sin(a)));
        p.position = position + glm::vec3(std::cos(a), 0.3f, std::sin(a)) * 0.4f;
        p.velocity = d * speed * Random(0.45f, 1.0f);
        p.gravity = 18.0f;
        p.drag = 0.1f;
        // Charred metal, mostly; some keep the colour they were painted.
        const float burnt = Random(0.08f, 0.16f);
        p.color = Random(0.0f, 1.0f) < 0.35f ? glm::vec4(color * Random(0.45f, 0.8f), 1.0f)
                                             : glm::vec4(burnt, burnt, burnt * 1.05f, 1.0f);
        p.startSize = p.endSize = size * Random(0.4f, 1.0f);
        p.life = Random(2.5f, 4.0f);
        p.spinAxis = RandomDirection();
        p.angle = Random(0.0f, 6.28f);
        p.spin = Random(5.0f, 14.0f) * (Random(0.0f, 1.0f) < 0.5f ? -1.0f : 1.0f);
        Add(p);
    }
}

void Explosions::Ring(const glm::vec3& position, float radius, const glm::vec4& color, float life)
{
    Particle p;
    p.kind = Kind::RING;
    p.position = position + glm::vec3(0.0f, 0.15f, 0.0f);
    p.color = color;
    p.startSize = radius * 0.15f;
    p.endSize = radius * 1.3f;
    p.life = life;
    Add(p);
}

// Glowing motes from a circle round `center`, rising at about `rise` m/s and
// curling round it as they go, fading out.
void Explosions::Motes(const glm::vec3& center, float radius, int count, const glm::vec3& glow, float rise, float life,
                       float size)
{
    for (int i = 0; i < count; ++i)
    {
        Particle p;
        p.kind = Kind::FLAME;
        const float a = Random(0.0f, glm::two_pi<float>());
        const glm::vec3 out{std::cos(a), 0.0f, std::sin(a)};
        const glm::vec3 around{-out.z, 0.0f, out.x};
        p.position = center + out * radius * Random(0.6f, 1.0f) + glm::vec3(0.0f, Random(0.0f, 0.6f), 0.0f);
        p.velocity = glm::vec3(0.0f, rise * Random(0.6f, 1.2f), 0.0f) + around * Random(0.6f, 1.4f) - out * 0.3f;
        p.drag = 0.8f;
        p.gravity = -0.5f;
        p.color = {glow * Random(0.8f, 1.2f), 1.0f};
        p.endColor = glow * 0.4f;
        p.startSize = size * Random(0.7f, 1.3f);
        p.endSize = p.startSize * 0.3f;
        p.life = life * Random(0.7f, 1.2f);
        p.age = -Random(0.0f, 0.15f);
        p.spinAxis = RandomDirection();
        Add(p);
    }
}

void Explosions::EmitBurst(const glm::vec3& position, const glm::vec3& color, Burst style)
{
    // Display colours to light: brightened so bloom makes them glow.
    const glm::vec3 c = glm::pow(glm::max(color, glm::vec3(0.0f)), glm::vec3(2.2f));
    const glm::vec3 glow = c * 4.0f + glm::vec3(0.25f);
    auto flash = [&](const glm::vec3& at, float from, float to, float life, float alpha)
    {
        Particle p;
        p.kind = Kind::FLASH;
        p.position = at;
        p.color = {glow * 1.3f + glm::vec3(0.6f), alpha};
        p.startSize = from;
        p.endSize = to;
        p.life = life;
        p.spinAxis = RandomDirection();
        Add(p);
    };
    switch (style)
    {
    case Burst::PICKUP:
        flash(position + glm::vec3(0, 0.8f, 0), 0.4f, 1.3f, 0.22f, 0.8f);
        Ring(position, 2.0f, {glow * 0.8f, 0.7f}, 0.5f);
        Motes(position, 1.2f, 26, glow, 3.5f, 0.85f, 0.18f);
        break;
    case Burst::HEAL:
        Motes(position, 1.1f, 10, glow, 1.6f, 0.9f, 0.16f);
        break;
    case Burst::DRONE:
        flash(position, 0.3f, 1.4f, 0.25f, 0.85f);
        Ring(position - glm::vec3(0, 0.5f, 0), 1.4f, {glow * 0.8f, 0.6f}, 0.35f);
        Sparks(position, 6.0f, 10, glow * 1.5f, 0.0f);
        break;
    case Burst::FLAG:
        flash(position + glm::vec3(0, 1.5f, 0), 0.8f, 2.6f, 0.35f, 0.75f);
        Ring(position, 4.5f, {glow * 0.9f, 0.7f}, 0.7f);
        Motes(position, 1.0f, 44, glow, 7.0f, 1.3f, 0.24f);
        break;
    case Burst::MUZZLE:
        flash(position, 0.25f, 0.6f, 0.07f, 0.9f);
        break;
    }
}

void Explosions::Blast(const glm::vec3& position, float radius, bool onGround)
{
    radius = std::clamp(radius, 0.8f, 12.0f);
    const float scale = std::sqrt(radius / 3.0f);
    Fireball(position, radius * 0.6f, 0.0f, std::clamp(static_cast<int>(6.0f + radius * 1.5f), 6, 18));
    Smoke(position, radius * 0.5f, 0.12f, std::clamp(static_cast<int>(4.0f + radius), 4, 12), 2.2f * scale);
    Sparks(position, 10.0f + radius * 2.5f, std::clamp(static_cast<int>(8.0f + radius * 3.0f), 8, 32),
           {5.0f, 2.6f, 0.8f}, 0.0f);
    if (onGround)
    {
        Ring(position, radius);
        Debris(position, 5.0f + radius, std::clamp(static_cast<int>(radius), 2, 6), {0.3f, 0.27f, 0.22f}, 0.16f);
    }
}

void Explosions::TankDestroyed(const glm::vec3& position, const glm::vec3& paint, float smokeSeconds)
{
    const glm::vec3 centre = position + glm::vec3(0.0f, 1.0f, 0.0f);
    Fireball(centre, 3.6f, 0.0f, 18);
    Smoke(centre, 3.0f, 0.15f, 16, 3.5f);
    Sparks(centre, 22.0f, 40, {5.0f, 2.6f, 0.8f}, 0.0f);
    Debris(centre, 13.0f, 14, paint, 0.42f);
    Ring(position, 7.0f);
    // Cook-off: the ammunition goes up in bursts, just after.
    for (int i = 0; i < 3; ++i)
    {
        const float delay = Random(0.15f, 0.7f);
        const glm::vec3 at = centre + glm::vec3(Random(-1.2f, 1.2f), Random(0.0f, 0.8f), Random(-1.2f, 1.2f));
        Fireball(at, Random(1.2f, 1.8f), delay, 6);
        Sparks(at, 14.0f, 12, {5.0f, 3.0f, 1.0f}, delay);
    }
    m_emitters.push_back({position + glm::vec3(0.0f, 1.2f, 0.0f), smokeSeconds, smokeSeconds, 6.0f, 0.0f});
}

void Explosions::TargetDestroyed(const glm::vec3& position, const glm::vec3& color)
{
    Fireball(position, 1.8f, 0.0f, 10);
    Smoke(position, 1.6f, 0.1f, 8, 2.0f);
    Sparks(position, 14.0f, 16, {5.0f, 2.6f, 0.8f}, 0.0f);
    Debris(position, 9.0f, 10, color, 0.35f);
}

void Explosions::Impact(const glm::vec3& position, const glm::vec3& color)
{
    Fireball(position, 0.5f, 0.0f, 2);
    Smoke(position, 0.4f, 0.03f, 2, 0.8f);
    Sparks(position, 9.0f, 6, glm::max(color * 4.0f, glm::vec3(0.4f)), 0.0f);
}

namespace
{

struct ThrustLook
{
    glm::vec3 hot, cool;   // a lick of flame, leaving the nozzle and as it dies
    glm::vec3 outer, core; // the steady flame
    float length, radius;  // the steady flame's size (metres, at scale 1)
    float rate, speed;     // licks per second, and how fast they leave
    float lickSize, life;
};

const ThrustLook& GetThrustLook(Thrust style)
{
    // Turbo: an afterburner, blue-white at the nozzle, a long thin tongue.
    static const ThrustLook turbo{{1.6f, 2.4f, 4.8f},
                                  {0.25f, 0.4f, 1.3f},
                                  {0.7f, 1.3f, 3.6f},
                                  {4.0f, 4.4f, 5.2f},
                                  0.95f,
                                  0.15f,
                                  70.0f,
                                  9.0f,
                                  0.2f,
                                  0.22f};
    // Jets: lifting thrust, a fat yellow-orange flame and plenty of it.
    static const ThrustLook jets{{4.2f, 2.6f, 0.9f},
                                 {0.55f, 0.12f, 0.03f},
                                 {3.4f, 1.4f, 0.35f},
                                 {5.0f, 4.0f, 2.2f},
                                 1.25f,
                                 0.2f,
                                 90.0f,
                                 11.0f,
                                 0.3f,
                                 0.3f};
    return style == Thrust::TURBO ? turbo : jets;
}

// The frame of a flame pointing along `dir`: z along it.
glm::mat4 AlongMatrix(const glm::vec3& position, const glm::vec3& dir)
{
    const glm::vec3 z = glm::normalize(dir);
    const glm::vec3 up = std::abs(z.y) > 0.99f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
    const glm::vec3 x = glm::normalize(glm::cross(up, z));
    return {glm::vec4(x, 0.0f), glm::vec4(glm::cross(z, x), 0.0f), glm::vec4(z, 0.0f), glm::vec4(position, 1.0f)};
}

} // namespace

void Explosions::Trail(const glm::vec3& from, const glm::vec3& to, const glm::vec3& color, float scale)
{
    const glm::vec3 step = to - from;
    const float length = glm::length(step);
    if (length < 1e-4f)
    {
        return;
    }
    const glm::vec3 back = -step / length;
    const glm::vec3 hot = glm::pow(color, glm::vec3(2.2f)) * 5.0f + 0.4f;
    // Smoke every ~0.3 m (the fraction by chance), oldest first along the stretch.
    const float spacing = 0.3f * scale;
    const int puffs = static_cast<int>(length / spacing + Random(0.0f, 1.0f));
    for (int i = 0; i < puffs; ++i)
    {
        Particle p;
        p.kind = Kind::SMOKE;
        p.position = from + step * Random(0.0f, 1.0f) + RandomDirection() * 0.05f * scale;
        p.velocity = RandomDirection() * 0.4f + glm::vec3(0.0f, 0.3f, 0.0f);
        p.drag = 1.2f;
        p.gravity = -0.35f;
        const float tone = Random(0.45f, 0.6f); // pale exhaust smoke
        p.color = {tone, tone, tone * 0.97f, Random(0.3f, 0.42f)};
        p.startSize = Random(0.18f, 0.28f) * scale;
        p.endSize = Random(1.1f, 1.6f) * scale;
        p.life = Random(1.2f, 1.9f);
        p.spinAxis = RandomDirection();
        p.angle = Random(0.0f, 6.28f);
        p.spin = Random(-0.8f, 0.8f);
        Add(p);
    }
    // Fire: licks just behind the nozzle, gone in a blink, cooling to smoke-red.
    const int licks = std::max(1, static_cast<int>(length / (0.2f * scale)));
    for (int i = 0; i < std::min(licks, 6); ++i)
    {
        Particle p;
        p.kind = Kind::FLAME;
        p.position = to + back * Random(0.0f, std::min(length, 0.6f * scale));
        p.velocity = back * Random(2.0f, 5.0f) + RandomDirection() * 0.8f;
        p.drag = 4.0f;
        p.color = {hot, 0.9f};
        p.endColor = glm::vec3(0.5f, 0.1f, 0.03f);
        p.startSize = Random(0.16f, 0.26f) * scale;
        p.endSize = p.startSize * Random(0.5f, 0.9f);
        p.life = Random(0.08f, 0.16f);
        p.spinAxis = RandomDirection();
        Add(p);
    }
}

void Explosions::Casing(const glm::vec3& port, const glm::vec3& eject, const glm::vec3& inherit, float size,
                        const glm::vec3& color, bool metal)
{
    // 1 for a gun's casing; heavier ones fly slower and spin lazier.
    const float heavy = std::clamp(size / 0.22f, 1.0f, 4.0f);
    const glm::vec3 out = glm::length(eject) > 1e-5f ? glm::normalize(eject) : glm::vec3(0.0f, 1.0f, 0.0f);
    Particle p;
    p.kind = Kind::CASING;
    p.metal = metal;
    p.position = port;
    p.velocity = inherit +
                 (out * Random(3.5f, 5.0f) + RandomDirection() * 0.6f + glm::vec3(0.0f, 1.5f, 0.0f)) / std::sqrt(heavy);
    p.gravity = 18.0f;
    p.drag = 0.2f;
    // Some a little brighter, some tarnished.
    const float shade = Random(0.85f, 1.1f);
    p.color = {color * shade, 1.0f};
    p.endColor = glm::vec3(0.95f, 0.68f, 0.26f) * shade; // the brass head (a shotgun shell's is all that's brass)
    p.startSize = p.endSize = size;
    p.life = Random(1.6f, 2.2f) * std::sqrt(heavy);
    p.spinAxis = glm::normalize(glm::vec3(Random(-1.0f, 1.0f), Random(-1.0f, 1.0f), Random(-1.0f, 1.0f)) + out);
    p.angle = Random(0.0f, 6.28f);
    p.spin = Random(14.0f, 22.0f) / heavy * (Random(0.0f, 1.0f) < 0.5f ? -1.0f : 1.0f);
    Add(p);

    // A wisp of smoke out of the breech after it.
    Particle s;
    s.kind = Kind::SMOKE;
    s.position = port;
    s.velocity = inherit + out * Random(0.6f, 1.0f) + glm::vec3(0.0f, 0.5f, 0.0f);
    s.drag = 2.0f;
    s.gravity = -0.8f;
    const float grey = Random(0.35f, 0.45f);
    s.color = {grey, grey, grey * 0.95f, 0.22f};
    s.startSize = 0.08f * heavy;
    s.endSize = Random(0.35f, 0.5f) * heavy;
    s.life = Random(0.5f, 0.8f);
    s.spinAxis = RandomDirection();
    s.spin = Random(-1.0f, 1.0f);
    Add(s);
}

void Explosions::EmitThrust(const glm::vec3& position, const glm::vec3& dir, Thrust style, float dt, float ground,
                            float scale)
{
    const ThrustLook& look = GetThrustLook(style);
    const glm::vec3 d = glm::normalize(dir);
    // As many licks as the rate gives this frame, the fraction by chance.
    const auto count = [&](float rate)
    {
        return static_cast<int>(rate * dt + Random(0.0f, 1.0f));
    };
    for (int i = count(look.rate); i > 0; --i)
    {
        Particle p;
        p.kind = Kind::FLAME;
        p.position = position + d * (look.length * scale * Random(0.3f, 0.7f));
        const float speed = look.speed * Random(0.7f, 1.2f);
        p.velocity = (d + RandomDirection() * 0.18f) * speed;
        p.drag = 3.0f;
        p.gravity = style == Thrust::TURBO ? -1.0f : 0.0f;
        p.color = {look.hot, 0.9f};
        p.endColor = look.cool;
        p.startSize = look.lickSize * scale * Random(0.8f, 1.2f);
        p.endSize = p.startSize * Random(1.3f, 2.0f);
        p.life = look.life * Random(0.7f, 1.2f);
        // A flame that meets the ground goes out there (the dust takes over).
        if (std::isfinite(ground))
        {
            p.life = std::min(p.life, std::max(ground - look.length * scale * 0.5f, 0.05f) / speed + 0.03f);
        }
        p.spinAxis = RandomDirection();
        p.angle = Random(0.0f, 6.28f);
        Add(p);
    }
    // Thin smoke behind.
    for (int i = count(style == Thrust::TURBO ? 6.0f : 10.0f); i > 0; --i)
    {
        Smoke(position + d * (look.length * scale), 0.25f * scale, 0.05f, 1, 0.9f);
    }
    // Dust and smoke blasted out along the ground beneath jets.
    const float reach = 4.0f * scale;
    if (ground < reach)
    {
        const float strength = 1.0f - ground / reach;
        const glm::vec3 at = position + d * ground;
        for (int i = count(28.0f * strength); i > 0; --i)
        {
            Particle p;
            p.kind = Kind::SMOKE;
            const float a = Random(0.0f, glm::two_pi<float>());
            const glm::vec3 out{std::cos(a), 0.0f, std::sin(a)};
            p.position = at + out * Random(0.1f, 0.5f) + glm::vec3(0.0f, 0.15f, 0.0f);
            p.velocity = out * Random(4.0f, 8.0f) * strength + glm::vec3(0.0f, Random(0.3f, 1.2f), 0.0f);
            p.drag = 2.2f;
            p.gravity = -0.4f;
            const float tone = Random(0.28f, 0.4f);
            p.color = {tone * 1.08f, tone, tone * 0.82f, Random(0.3f, 0.45f)}; // dusty
            p.startSize = Random(0.3f, 0.5f) * scale;
            p.endSize = Random(1.2f, 1.8f) * scale;
            p.life = Random(0.6f, 1.1f);
            p.spinAxis = RandomDirection();
            p.angle = Random(0.0f, 6.28f);
            Add(p);
        }
    }
}

void Explosions::DrawFlame(Renderer& renderer, const Meshes& meshes, const glm::vec3& position, const glm::vec3& dir,
                           Thrust style, float time, float scale)
{
    const ThrustLook& look = GetThrustLook(style);
    // Flicker: a quick shiver on a slower surge, different for every nozzle.
    const float seed = position.x * 3.1f + position.z * 1.7f;
    const float flicker = 0.85f + 0.1f * std::sin(time * 53.0f + seed) + 0.05f * std::sin(time * 17.0f + seed * 2.0f);
    const float length = look.length * scale * flicker;
    const float radius = look.radius * scale;
    const glm::mat4 frame = AlongMatrix(position, dir);
    // The outer flame, then a short white-hot core inside it.
    renderer.DrawMesh(meshes.puff,
                      glm::scale(glm::translate(frame, glm::vec3(0, 0, length * 0.5f)),
                                 glm::vec3(radius * 2.0f, radius * 2.0f, length)),
                      glm::vec4(look.outer, 0.75f), Material::UNLIT);
    renderer.DrawMesh(meshes.puff,
                      glm::scale(glm::translate(frame, glm::vec3(0, 0, length * 0.22f)),
                                 glm::vec3(radius * 1.1f, radius * 1.1f, length * 0.45f)),
                      glm::vec4(look.core, 0.9f), Material::UNLIT);
}

void Explosions::Update(float dt, const Raycast& raycast)
{
    // Wrecks smoke, more at first, and lick with small flames while they're hot.
    for (Emitter& e : m_emitters)
    {
        e.timeLeft -= dt;
        const float heat = std::max(e.timeLeft / e.duration, 0.0f);
        e.carry += dt * e.rate * (0.4f + 0.6f * heat);
        while (e.carry >= 1.0f)
        {
            e.carry -= 1.0f;
            const glm::vec3 at = e.position + glm::vec3(Random(-0.7f, 0.7f), 0.0f, Random(-0.7f, 0.7f));
            Smoke(at, 0.9f, 0.0f, 1, 2.6f);
            if (heat > 0.4f && Random(0.0f, 1.0f) < 0.5f)
            {
                Fireball(at, 0.5f, 0.0f, 1);
            }
        }
    }
    std::erase_if(m_emitters,
                  [](const Emitter& e)
                  {
                      return e.timeLeft <= 0.0f;
                  });
    for (Particle& p : m_particles)
    {
        p.age += dt;
        if (p.age < 0.0f || p.resting)
        {
            continue;
        }
        p.velocity *= std::max(0.0f, 1.0f - p.drag * dt);
        p.velocity.y -= p.gravity * dt;
        p.angle += p.spin * dt;
        const glm::vec3 step = p.velocity * dt;
        if ((p.kind == Kind::DEBRIS || p.kind == Kind::CASING) && raycast)
        {
            const float length = glm::length(step);
            if (length > 1e-5f)
            {
                const glm::vec3 dir = step / length;
                const float hit = raycast(p.position, dir, length);
                if (hit < length)
                {
                    // Off the floor (falling mostly down) or a wall: bounce, losing most of it.
                    p.position += dir * std::max(hit - 0.02f, 0.0f);
                    if (-dir.y > 0.5f)
                    {
                        p.velocity.y = -p.velocity.y * 0.35f;
                        p.velocity.x *= 0.55f;
                        p.velocity.z *= 0.55f;
                    }
                    else
                    {
                        p.velocity.x = -p.velocity.x * 0.3f;
                        p.velocity.z = -p.velocity.z * 0.3f;
                    }
                    p.spin *= 0.6f;
                    // A casing pings off the ground: it keeps more of its bounce.
                    if (p.kind == Kind::CASING && -dir.y > 0.5f)
                    {
                        p.velocity.y *= 1.4f;
                    }
                    if (glm::length(p.velocity) < 1.2f)
                    {
                        p.resting = true;
                    }
                    continue;
                }
            }
        }
        p.position += step;
    }
    std::erase_if(m_particles,
                  [](const Particle& p)
                  {
                      return p.age >= p.life;
                  });
}

void Explosions::Draw(Renderer& renderer, const Meshes& meshes) const
{
    for (const Particle& p : m_particles)
    {
        if (p.age < 0.0f)
        {
            continue;
        }
        const float t = std::clamp(p.age / p.life, 0.0f, 1.0f);
        const float size = p.startSize + (p.endSize - p.startSize) * EaseOut(t);
        auto puffMatrix = [&](float s)
        {
            glm::mat4 m = glm::translate(glm::mat4(1.0f), p.position);
            m = glm::rotate(m, p.angle, p.spinAxis);
            return glm::scale(m, glm::vec3(s));
        };
        switch (p.kind)
        {
        case Kind::FLASH:
            renderer.DrawMesh(meshes.puff, puffMatrix(size), glm::vec4(glm::vec3(p.color), (1.0f - t) * 0.9f),
                              Material::UNLIT);
            break;
        case Kind::FIRE:
            renderer.DrawMesh(meshes.puff, puffMatrix(size), FireColor(t), Material::UNLIT);
            break;
        case Kind::FLAME:
            renderer.DrawMesh(meshes.puff, puffMatrix(size),
                              glm::vec4(glm::mix(glm::vec3(p.color), p.endColor, std::min(t * 1.6f, 1.0f)),
                                        p.color.a * (1.0f - t) * (1.0f - t)),
                              Material::UNLIT);
            break;
        case Kind::SMOKE:
        {
            // Fades in as the fire clears, then thins out as it spreads.
            const float alpha = p.color.a * std::min(t / 0.12f, 1.0f) * std::pow(1.0f - t, 2.0f);
            if (alpha > 0.005f)
            {
                renderer.DrawMesh(meshes.puff, puffMatrix(size), glm::vec4(glm::vec3(p.color), alpha));
            }
            break;
        }
        case Kind::SPARK:
        {
            const glm::vec3 tail = p.position - p.velocity * 0.035f;
            const float fade = 1.0f - t * t;
            renderer.DrawMesh(meshes.cube, Segment(tail, p.position, size), glm::vec4(glm::vec3(p.color) * fade, fade),
                              Material::UNLIT);
            break;
        }
        case Kind::DEBRIS:
        {
            // Shrinks away at the end (it's solid, so it can't fade).
            const float left = p.life - p.age;
            renderer.DrawMesh(meshes.cube, puffMatrix(size * std::clamp(left / 0.4f, 0.0f, 1.0f)), p.color);
            break;
        }
        case Kind::CASING:
        {
            // A cylinder (along its own Y) with a slightly wider polished
            // brass rim at its base, shrinking away at the end like debris.
            const float left = std::clamp((p.life - p.age) / 0.3f, 0.0f, 1.0f);
            const MeshId mesh = meshes.cylinder != INVALID_MESH ? meshes.cylinder : meshes.cube;
            glm::mat4 m = glm::translate(glm::mat4(1.0f), p.position);
            m = glm::rotate(m, p.angle, p.spinAxis);
            m = glm::scale(m, glm::vec3(size * left));
            renderer.DrawMesh(mesh, glm::scale(m, glm::vec3(0.35f, 1.0f, 0.35f)), p.color, Material::LIT, 2.0f,
                              p.metal ? meshes.shinyMetal : DEFAULT_MATERIAL);
            renderer.DrawMesh(mesh,
                              glm::scale(glm::translate(m, glm::vec3(0.0f, -0.46f, 0.0f)), glm::vec3(0.4f, 0.1f, 0.4f)),
                              glm::vec4(p.endColor, 1.0f), Material::LIT, 2.0f, meshes.shinyMetal);
            break;
        }
        case Kind::RING:
        {
            const float r = size;
            const float thickness = 0.05f + 0.22f * (1.0f - t);
            const float arc = glm::two_pi<float>() * r / RING_SEGMENTS * 1.08f;
            const glm::vec4 color{glm::vec3(p.color), p.color.a * (1.0f - t)};
            for (int i = 0; i < RING_SEGMENTS; ++i)
            {
                const float a = glm::two_pi<float>() * (static_cast<float>(i) + 0.5f) / RING_SEGMENTS;
                glm::mat4 m =
                    glm::translate(glm::mat4(1.0f), p.position + glm::vec3(std::cos(a), 0.0f, std::sin(a)) * r);
                m = glm::rotate(m, -a, glm::vec3(0, 1, 0));
                renderer.DrawMesh(meshes.cube, glm::scale(m, glm::vec3(thickness, 0.12f, arc)), color, Material::UNLIT);
            }
            break;
        }
        }
    }
}

std::vector<glm::vec3> Explosions::CasingPositions() const
{
    std::vector<glm::vec3> out;
    for (const Particle& p : m_particles)
    {
        if (p.kind == Kind::CASING)
        {
            out.push_back(p.position);
        }
    }
    return out;
}

std::vector<glm::vec3> Explosions::DebrisPositions() const
{
    std::vector<glm::vec3> out;
    for (const Particle& p : m_particles)
    {
        if (p.kind == Kind::DEBRIS && p.age >= 0.0f)
        {
            out.push_back(p.position);
        }
    }
    return out;
}

void Explosions::Clear()
{
    m_particles.clear();
    m_emitters.clear();
}

} // namespace tg::render
