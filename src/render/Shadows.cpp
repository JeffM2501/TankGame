#include "render/Shadows.h"

#include <glm/common.hpp>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/geometric.hpp>
#include <glm/matrix.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace tg::render
{

const char* QualityName(Quality q)
{
    switch (q)
    {
    case Quality::LOW:
        return "low";
    case Quality::MEDIUM:
        return "medium";
    case Quality::HIGH:
        return "high";
    }
    return "high";
}

std::optional<Quality> ParseQuality(std::string_view name)
{
    for (const Quality q : {Quality::LOW, Quality::MEDIUM, Quality::HIGH})
    {
        if (name == QualityName(q))
        {
            return q;
        }
    }
    return std::nullopt;
}

ShadowSettings MakeShadowSettings(Quality q)
{
    switch (q)
    {
    case Quality::LOW:
        return {1024, 2, 60.0f};
    case Quality::MEDIUM:
        return {2048, 3, 100.0f};
    case Quality::HIGH:
        return {2048, 4, 150.0f};
    }
    return {};
}

std::vector<float> CascadeSplits(float nearDist, float farDist, int count, float lambda)
{
    count = std::max(count, 1);
    nearDist = std::max(nearDist, 1e-3f);
    farDist = std::max(farDist, nearDist * 1.001f);
    std::vector<float> splits(static_cast<std::size_t>(count) + 1);
    for (int i = 0; i <= count; ++i)
    {
        const float f = static_cast<float>(i) / static_cast<float>(count);
        const float logSplit = nearDist * std::pow(farDist / nearDist, f);
        const float evenSplit = nearDist + (farDist - nearDist) * f;
        splits[static_cast<std::size_t>(i)] = glm::mix(evenSplit, logSplit, lambda);
    }
    splits.front() = nearDist;
    splits.back() = farDist;
    return splits;
}

ViewFrustum MakeViewFrustum(const glm::mat4& viewProj, const glm::vec3& eye)
{
    const glm::mat4 inv = glm::inverse(viewProj);
    const auto unproject = [&](float x, float y, float z)
    {
        const glm::vec4 p = inv * glm::vec4(x, y, z, 1.0f);
        return glm::vec3(p) / p.w;
    };
    ViewFrustum f;
    f.eye = eye;
    const glm::vec2 xy[4] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (int i = 0; i < 4; ++i)
    {
        f.nearCorners[static_cast<std::size_t>(i)] = unproject(xy[i].x, xy[i].y, 0.0f);
        f.farCorners[static_cast<std::size_t>(i)] = unproject(xy[i].x, xy[i].y, 1.0f);
    }
    f.forward = glm::normalize(unproject(0, 0, 1) - unproject(0, 0, 0));
    f.nearDist = glm::dot(unproject(0, 0, 0) - eye, f.forward);
    f.farDist = glm::dot(unproject(0, 0, 1) - eye, f.forward);
    return f;
}

std::array<glm::vec3, 8> FrustumSlice(const ViewFrustum& frustum, float d0, float d1)
{
    std::array<glm::vec3, 8> out{};
    for (std::size_t i = 0; i < 4; ++i)
    {
        const glm::vec3 a = frustum.nearCorners[i], b = frustum.farCorners[i];
        const float da = glm::dot(a - frustum.eye, frustum.forward), db = glm::dot(b - frustum.eye, frustum.forward);
        const auto at = [&](float d)
        {
            return glm::mix(a, b, std::clamp((d - da) / std::max(db - da, 1e-6f), 0.0f, 1.0f));
        };
        out[i] = at(d0);
        out[i + 4] = at(d1);
    }
    return out;
}

Cascade FitCascade(const std::array<glm::vec3, 8>& corners, const glm::vec3& lightDirection, int mapSize,
                   float casterReach)
{
    // A sphere around the slice: its size doesn't change as the camera turns.
    glm::vec3 center(0.0f);
    for (const glm::vec3& c : corners)
    {
        center += c;
    }
    center /= 8.0f;
    float radius = 0.0f;
    for (const glm::vec3& c : corners)
    {
        radius = std::max(radius, glm::length(c - center));
    }
    radius = std::ceil(radius * 16.0f) / 16.0f;

    Cascade out;
    const glm::vec3 dir = glm::normalize(lightDirection);
    const glm::vec3 up = std::abs(dir.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
    out.lightView = glm::lookAtRH(glm::vec3(0.0f), dir, up);
    out.radius = radius;
    out.texel = 2.0f * radius / static_cast<float>(std::max(mapSize, 1));

    // Snap the centre to whole texels in light space: the map slides a texel
    // at a time, so static shadows keep their edges.
    glm::vec3 lc = glm::vec3(out.lightView * glm::vec4(center, 1.0f));
    lc.x = std::floor(lc.x / out.texel) * out.texel;
    lc.y = std::floor(lc.y / out.texel) * out.texel;
    // The light looks down -Z: depth runs from towards the sun (plus the
    // reach for casters beyond the slice) to the far side of the sphere.
    out.boundsMin = {lc.x - radius, lc.y - radius, lc.z - radius};
    out.boundsMax = {lc.x + radius, lc.y + radius, lc.z + radius + casterReach};
    const glm::mat4 proj = glm::orthoRH_ZO(out.boundsMin.x, out.boundsMax.x, out.boundsMin.y, out.boundsMax.y,
                                           -out.boundsMax.z, -out.boundsMin.z);
    out.viewProj = proj * out.lightView;

    out.cullMin = glm::vec3(std::numeric_limits<float>::max());
    out.cullMax = glm::vec3(std::numeric_limits<float>::lowest());
    for (const glm::vec3& c : corners)
    {
        const glm::vec3 p = glm::vec3(out.lightView * glm::vec4(c, 1.0f));
        out.cullMin = glm::min(out.cullMin, p);
        out.cullMax = glm::max(out.cullMax, p);
    }
    out.cullMax.z += casterReach;
    return out;
}

std::array<glm::vec4, 6> ClipPlanes(const glm::mat4& viewProj)
{
    // Gribb-Hartmann: rows of the matrix (glm is column-major).
    const glm::vec4 r0(viewProj[0][0], viewProj[1][0], viewProj[2][0], viewProj[3][0]);
    const glm::vec4 r1(viewProj[0][1], viewProj[1][1], viewProj[2][1], viewProj[3][1]);
    const glm::vec4 r2(viewProj[0][2], viewProj[1][2], viewProj[2][2], viewProj[3][2]);
    const glm::vec4 r3(viewProj[0][3], viewProj[1][3], viewProj[2][3], viewProj[3][3]);
    std::array<glm::vec4, 6> planes = {r3 + r0, r3 - r0, r3 + r1, r3 - r1, r2, r3 - r2}; // depth 0..1: near is r2
    for (glm::vec4& p : planes)
    {
        const float length = glm::length(glm::vec3(p));
        if (length > 0.0f)
        {
            p /= length;
        }
    }
    return planes;
}

bool SphereInView(const std::array<glm::vec4, 6>& planes, const glm::vec3& center, float radius)
{
    for (const glm::vec4& p : planes)
    {
        if (glm::dot(glm::vec3(p), center) + p.w < -radius)
        {
            return false;
        }
    }
    return true;
}

bool CastsInto(const Cascade& cascade, const glm::vec3& center, float radius)
{
    const glm::vec3 p = glm::vec3(cascade.lightView * glm::vec4(center, 1.0f));
    return p.x + radius >= cascade.cullMin.x && p.x - radius <= cascade.cullMax.x &&
           p.y + radius >= cascade.cullMin.y && p.y - radius <= cascade.cullMax.y &&
           p.z + radius >= cascade.cullMin.z && p.z - radius <= cascade.cullMax.z;
}

std::vector<std::vector<std::uint32_t>> AssignCasters(std::span<const Cascade> cascades,
                                                      std::span<const CasterSphere> casters)
{
    std::vector<std::vector<std::uint32_t>> out(cascades.size());
    for (std::size_t c = 0; c < cascades.size(); ++c)
    {
        for (std::size_t i = 0; i < casters.size(); ++i)
        {
            if (CastsInto(cascades[c], casters[i].center, casters[i].radius))
            {
                out[c].push_back(static_cast<std::uint32_t>(i));
            }
        }
    }
    return out;
}

} // namespace tg::render
