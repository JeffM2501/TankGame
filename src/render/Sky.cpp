#include "render/Sky.h"

#include <glm/common.hpp>
#include <glm/vec2.hpp>
#include <glm/exponential.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cstdint>
#include <cmath>

namespace tg::render
{

namespace
{

float SrgbToLinear(float c)
{
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// The real SH basis, bands 0..2.
std::array<float, 9> ShBasis(const glm::vec3& d)
{
    return {0.282095f,
            0.488603f * d.y,
            0.488603f * d.z,
            0.488603f * d.x,
            1.092548f * d.x * d.y,
            1.092548f * d.y * d.z,
            0.315392f * (3.0f * d.z * d.z - 1.0f),
            1.092548f * d.x * d.z,
            0.546274f * (d.x * d.x - d.y * d.y)};
}

glm::vec2 Hammersley(std::uint32_t i, std::uint32_t n)
{
    std::uint32_t bits = i;
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return {static_cast<float>(i) / static_cast<float>(n), static_cast<float>(bits) * 2.3283064365386963e-10f};
}

// A half vector around `n` drawn from the GGX distribution of `alpha`.
glm::vec3 SampleGgx(const glm::vec2& xi, const glm::vec3& n, float alpha)
{
    const float phi = glm::two_pi<float>() * xi.x;
    const float cosTheta = std::sqrt((1.0f - xi.y) / (1.0f + (alpha * alpha - 1.0f) * xi.y));
    const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
    const glm::vec3 h{sinTheta * std::cos(phi), sinTheta * std::sin(phi), cosTheta};
    const glm::vec3 up = std::abs(n.z) < 0.999f ? glm::vec3(0, 0, 1) : glm::vec3(1, 0, 0);
    const glm::vec3 tx = glm::normalize(glm::cross(up, n));
    const glm::vec3 ty = glm::cross(n, tx);
    return glm::normalize(tx * h.x + ty * h.y + n * h.z);
}

} // namespace

SkyParams MakeSky(const glm::vec3& displayColor, const glm::vec3& lightDirection)
{
    const glm::vec3 c{SrgbToLinear(displayColor.r), SrgbToLinear(displayColor.g), SrgbToLinear(displayColor.b)};
    SkyParams s;
    s.zenith = c * glm::vec3(0.75f, 0.85f, 1.0f);
    s.horizon = glm::mix(c, glm::vec3(1.0f), 0.25f);
    s.ground = glm::vec3(0.11f, 0.10f, 0.09f);
    const float len = glm::length(lightDirection);
    s.toSun = len > 0.0f ? -lightDirection / len : glm::vec3(0, 1, 0);
    s.sunColor = glm::vec3(1.0f, 0.96f, 0.88f) * 2.8f;
    s.sunDisc = 40.0f;
    return s;
}

// Keep in step with SkyRadiance in sky.hlsl and world.hlsl.
glm::vec3 SkyRadiance(const SkyParams& sky, const glm::vec3& dir)
{
    glm::vec3 c;
    if (dir.y >= 0.0f)
    {
        c = glm::mix(sky.horizon, sky.zenith, std::pow(dir.y, 0.6f));
    }
    else
    {
        c = glm::mix(sky.horizon, sky.ground, std::sqrt(std::min(-dir.y * 3.0f, 1.0f)));
    }
    const float toward = std::max(glm::dot(dir, sky.toSun), 0.0f);
    c += sky.sunColor * (0.02f * std::pow(toward, 8.0f) + 0.06f * std::pow(toward, 64.0f));
    return c;
}

IrradianceSH SkyIrradiance(const SkyParams& sky)
{
    // Project the radiance on the SH basis over a latitude-longitude grid.
    IrradianceSH sh{};
    constexpr int THETA = 64, PHI = 128;
    const float dTheta = glm::pi<float>() / THETA, dPhi = glm::two_pi<float>() / PHI;
    for (int t = 0; t < THETA; ++t)
    {
        const float theta = (static_cast<float>(t) + 0.5f) * dTheta;
        const float solidAngle = std::sin(theta) * dTheta * dPhi;
        for (int p = 0; p < PHI; ++p)
        {
            const float phi = (static_cast<float>(p) + 0.5f) * dPhi;
            // y up: theta from +Y.
            const glm::vec3 d{std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi)};
            const glm::vec3 l = SkyRadiance(sky, d) * solidAngle;
            const auto y = ShBasis(d);
            for (int i = 0; i < 9; ++i)
            {
                sh[static_cast<std::size_t>(i)] += l * y[static_cast<std::size_t>(i)];
            }
        }
    }
    // Convolve with the cosine lobe: radiance -> irradiance.
    constexpr float BAND[3] = {glm::pi<float>(), glm::two_pi<float>() / 3.0f, glm::pi<float>() / 4.0f};
    for (int i = 0; i < 9; ++i)
    {
        sh[static_cast<std::size_t>(i)] *= BAND[i == 0 ? 0 : (i < 4 ? 1 : 2)];
    }
    return sh;
}

glm::vec3 EvalIrradiance(const IrradianceSH& sh, const glm::vec3& n)
{
    const auto y = ShBasis(n);
    glm::vec3 e(0.0f);
    for (int i = 0; i < 9; ++i)
    {
        e += sh[static_cast<std::size_t>(i)] * y[static_cast<std::size_t>(i)];
    }
    return glm::max(e, glm::vec3(0.0f));
}

glm::vec3 CubeTexelDirection(int face, int x, int y, int size)
{
    const float u = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(size) - 1.0f;
    const float v = 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(size) - 1.0f;
    glm::vec3 d;
    switch (face)
    {
    case 0:
        d = {1.0f, -v, -u};
        break;
    case 1:
        d = {-1.0f, -v, u};
        break;
    case 2:
        d = {u, 1.0f, v};
        break;
    case 3:
        d = {u, -1.0f, -v};
        break;
    case 4:
        d = {u, -v, 1.0f};
        break;
    default:
        d = {-u, -v, -1.0f};
        break;
    }
    return glm::normalize(d);
}

SkyCube PrefilterSky(const SkyParams& sky, int size, int levels, int samples)
{
    SkyCube cube;
    cube.size = size;
    cube.levels = levels;
    cube.texels.resize(static_cast<std::size_t>(levels));
    for (int level = 0; level < levels; ++level)
    {
        const int s = std::max(size >> level, 1);
        const float roughness = levels > 1 ? static_cast<float>(level) / static_cast<float>(levels - 1) : 0.0f;
        const float alpha = roughness * roughness;
        for (int face = 0; face < 6; ++face)
        {
            auto& out = cube.texels[static_cast<std::size_t>(level)][static_cast<std::size_t>(face)];
            out.resize(static_cast<std::size_t>(s) * static_cast<std::size_t>(s));
            for (int y = 0; y < s; ++y)
            {
                for (int x = 0; x < s; ++x)
                {
                    const glm::vec3 n = CubeTexelDirection(face, x, y, s);
                    glm::vec3 sum(0.0f);
                    float weight = 0.0f;
                    if (level == 0)
                    {
                        sum = SkyRadiance(sky, n);
                        weight = 1.0f;
                    }
                    else
                    {
                        // N = V = R, as is usual for prefiltered environments.
                        for (int i = 0; i < samples; ++i)
                        {
                            const glm::vec3 h = SampleGgx(
                                Hammersley(static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(samples)), n,
                                alpha);
                            const glm::vec3 l = 2.0f * glm::dot(n, h) * h - n;
                            const float ndl = glm::dot(n, l);
                            if (ndl > 0.0f)
                            {
                                sum += SkyRadiance(sky, l) * ndl;
                                weight += ndl;
                            }
                        }
                    }
                    out[static_cast<std::size_t>(y * s + x)] = glm::vec4(sum / std::max(weight, 1e-6f), 1.0f);
                }
            }
        }
    }
    return cube;
}

} // namespace tg::render
