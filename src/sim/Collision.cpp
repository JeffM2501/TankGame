#include "sim/Collision.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace tg::sim {

glm::vec3 forwardFromYaw(float yaw)
{
    return {std::sin(yaw), 0.0f, std::cos(yaw)};
}

glm::vec3 directionFromYawPitch(float yaw, float pitch)
{
    const float c = std::cos(pitch);
    return {std::sin(yaw) * c, std::sin(pitch), std::cos(yaw) * c};
}

glm::vec3 rotateY(const glm::vec3& v, float yaw)
{
    const float c = std::cos(yaw);
    const float s = std::sin(yaw);
    return {v.x * c + v.z * s, v.y, -v.x * s + v.z * c};
}

CollisionBox CollisionBox::fromSize(const glm::vec3& base, const glm::vec3& size, float yawRadians)
{
    return CollisionBox{base, size * 0.5f, yawRadians};
}

namespace {

// World XZ -> box-local XZ.
glm::vec2 toLocal(const glm::vec2& p, const CollisionBox& box)
{
    const float c = std::cos(box.yaw);
    const float s = std::sin(box.yaw);
    const glm::vec2 d{p.x - box.base.x, p.y - box.base.z};
    return {d.x * c - d.y * s, d.x * s + d.y * c};
}

// Box-local XZ direction -> world XZ direction.
glm::vec2 toWorldDir(const glm::vec2& v, const CollisionBox& box)
{
    const float c = std::cos(box.yaw);
    const float s = std::sin(box.yaw);
    return {v.x * c + v.y * s, -v.x * s + v.y * c};
}

} // namespace

std::optional<glm::vec2> circleBoxPushOut(const glm::vec2& center, float radius, const CollisionBox& box)
{
    const glm::vec2 local = toLocal(center, box);
    const glm::vec2 half{box.half.x, box.half.z};
    const glm::vec2 closest = glm::clamp(local, -half, half);
    const glm::vec2 delta = local - closest;
    const float distSq = glm::dot(delta, delta);

    glm::vec2 push;
    if (distSq > 1e-12f) {
        if (distSq >= radius * radius)
            return std::nullopt;
        const float dist = std::sqrt(distSq);
        push = delta / dist * (radius - dist);
    } else {
        // Centre is inside the rectangle: leave through the nearest edge.
        const float dx = half.x - std::abs(local.x);
        const float dz = half.y - std::abs(local.y);
        if (dx < dz)
            push = {(local.x < 0.0f ? -1.0f : 1.0f) * (dx + radius), 0.0f};
        else
            push = {0.0f, (local.y < 0.0f ? -1.0f : 1.0f) * (dz + radius)};
    }
    return toWorldDir(push, box);
}

bool circleOverlapsBox(const glm::vec2& center, float radius, const CollisionBox& box, float margin)
{
    const glm::vec2 local = toLocal(center, box);
    const glm::vec2 half{box.half.x, box.half.z};
    const glm::vec2 delta = local - glm::clamp(local, -half, half);
    const float r = std::max(0.0f, radius - margin);
    return glm::dot(delta, delta) < r * r;
}

std::optional<float> sweepSphereBox(const glm::vec3& from, const glm::vec3& to, float radius, const CollisionBox& box)
{
    // Approximates the swept sphere as a ray against the box grown by the
    // radius (exact on faces, slightly generous at edges and corners).
    const glm::vec3 c = box.center();
    const glm::vec2 a = toLocal({from.x, from.z}, box);
    const glm::vec2 b = toLocal({to.x, to.z}, box);
    const glm::vec3 p0{a.x, from.y - c.y, a.y};
    const glm::vec3 p1{b.x, to.y - c.y, b.y};
    const glm::vec3 half = box.half + glm::vec3(radius);
    const glm::vec3 dir = p1 - p0;

    float tMin = 0.0f;
    float tMax = 1.0f;
    for (int axis = 0; axis < 3; ++axis) {
        if (std::abs(dir[axis]) < 1e-9f) {
            if (p0[axis] < -half[axis] || p0[axis] > half[axis])
                return std::nullopt;
            continue;
        }
        const float inv = 1.0f / dir[axis];
        float t0 = (-half[axis] - p0[axis]) * inv;
        float t1 = (half[axis] - p0[axis]) * inv;
        if (t0 > t1)
            std::swap(t0, t1);
        tMin = std::max(tMin, t0);
        tMax = std::min(tMax, t1);
        if (tMin > tMax)
            return std::nullopt;
    }
    return tMin;
}

} // namespace tg::sim
