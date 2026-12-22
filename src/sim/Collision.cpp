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

// ---- Shapes ---------------------------------------------------------------

namespace {

// World point -> shape-local (x, y above base, z).
glm::vec3 toShapeLocal(const glm::vec3& p, const CollisionShape& s)
{
    const float c = std::cos(s.yaw);
    const float sn = std::sin(s.yaw);
    const glm::vec2 d{p.x - s.base.x, p.z - s.base.z};
    return {d.x * c - d.y * sn, p.y - s.base.y, d.x * sn + d.y * c};
}

// Clips the segment p0 + t*d, t in [0, 1], to the half-spaces n.p <= dist
// (n unit length; every dist already grown by the sweep radius).
struct Plane {
    glm::vec3 n;
    float d;
};

template <std::size_t N>
std::optional<ShapeHit> clipConvex(const glm::vec3& p0, const glm::vec3& dir, const Plane (&planes)[N],
                                   std::size_t slopePlane)
{
    float tEnter = 0.0f, tExit = 1.0f;
    std::size_t entered = N;
    for (std::size_t i = 0; i < N; ++i) {
        const float denom = glm::dot(planes[i].n, dir);
        const float dist = planes[i].d - glm::dot(planes[i].n, p0);
        if (std::abs(denom) < 1e-9f) {
            if (dist < 0.0f)
                return std::nullopt;
            continue;
        }
        const float t = dist / denom;
        if (denom < 0.0f) {
            if (t > tEnter) {
                tEnter = t;
                entered = i;
            }
        } else {
            tExit = std::min(tExit, t);
        }
        if (tEnter > tExit)
            return std::nullopt;
    }
    return ShapeHit{tEnter, entered == slopePlane};
}

} // namespace

CollisionShape CollisionShape::make(ShapeKind kind, const glm::vec3& base, const glm::vec3& size, float yawRadians)
{
    CollisionShape s;
    s.kind = kind;
    s.base = base;
    s.half = size * 0.5f;
    if (kind == ShapeKind::Cylinder)
        s.half.z = s.half.x;
    s.yaw = yawRadians;
    return s;
}

CollisionShape CollisionShape::fromBox(const CollisionBox& box)
{
    return {ShapeKind::Box, box.base, box.half, box.yaw};
}

float CollisionShape::footprintRadius() const
{
    return kind == ShapeKind::Cylinder ? half.x : std::sqrt(half.x * half.x + half.z * half.z);
}

float CollisionShape::slope() const
{
    return kind == ShapeKind::Ramp ? half.y / half.z : 0.0f;
}

float CollisionShape::surfaceAt(const glm::vec2& xz) const
{
    if (kind != ShapeKind::Ramp)
        return 2.0f * half.y;
    const float z = std::clamp(toShapeLocal({xz.x, base.y, xz.y}, *this).z, -half.z, half.z);
    return half.y * (z + half.z) / half.z;
}

float CollisionShape::surfaceMaxAt(const glm::vec2& xz, float radius) const
{
    if (kind != ShapeKind::Ramp)
        return 2.0f * half.y;
    const float z = std::clamp(toShapeLocal({xz.x, base.y, xz.y}, *this).z + radius, -half.z, half.z);
    return half.y * (z + half.z) / half.z;
}

std::optional<glm::vec2> circleShapePushOut(const glm::vec2& center, float radius, const CollisionShape& shape)
{
    if (shape.kind != ShapeKind::Cylinder)
        return circleBoxPushOut(center, radius, shape.bounds());
    const glm::vec2 d = center - glm::vec2(shape.base.x, shape.base.z);
    const float reach = radius + shape.half.x;
    const float distSq = glm::dot(d, d);
    if (distSq >= reach * reach)
        return std::nullopt;
    if (distSq < 1e-12f)
        return glm::vec2(reach, 0.0f);
    const float dist = std::sqrt(distSq);
    return d / dist * (reach - dist);
}

bool circleOverlapsShape(const glm::vec2& center, float radius, const CollisionShape& shape, float margin)
{
    if (shape.kind != ShapeKind::Cylinder)
        return circleOverlapsBox(center, radius, shape.bounds(), margin);
    const float reach = std::max(0.0f, radius + shape.half.x - margin);
    const glm::vec2 d = center - glm::vec2(shape.base.x, shape.base.z);
    return glm::dot(d, d) < reach * reach;
}

std::optional<ShapeHit> sweepSphereShape(const glm::vec3& from, const glm::vec3& to, float radius,
                                         const CollisionShape& shape)
{
    switch (shape.kind) {
    case ShapeKind::Box:
        if (const auto t = sweepSphereBox(from, to, radius, shape.bounds()))
            return ShapeHit{*t, false};
        return std::nullopt;

    case ShapeKind::Cylinder: {
        // XZ: the circle grown by the radius; Y: the slab grown by the radius.
        const glm::vec2 p{from.x - shape.base.x, from.z - shape.base.z};
        const glm::vec2 d{to.x - from.x, to.z - from.z};
        const float reach = shape.half.x + radius;
        const float a = glm::dot(d, d);
        const float b = 2.0f * glm::dot(p, d);
        const float c = glm::dot(p, p) - reach * reach;
        float tMin = 0.0f, tMax = 1.0f;
        if (a < 1e-12f) {
            if (c > 0.0f)
                return std::nullopt;
        } else {
            const float disc = b * b - 4.0f * a * c;
            if (disc < 0.0f)
                return std::nullopt;
            const float root = std::sqrt(disc);
            tMin = std::max(tMin, (-b - root) / (2.0f * a));
            tMax = std::min(tMax, (-b + root) / (2.0f * a));
        }
        const float dy = to.y - from.y;
        const float lo = shape.bottom() - radius, hi = shape.top() + radius;
        if (std::abs(dy) < 1e-9f) {
            if (from.y < lo || from.y > hi)
                return std::nullopt;
        } else {
            float t0 = (lo - from.y) / dy, t1 = (hi - from.y) / dy;
            if (t0 > t1)
                std::swap(t0, t1);
            tMin = std::max(tMin, t0);
            tMax = std::min(tMax, t1);
        }
        if (tMin > tMax)
            return std::nullopt;
        return ShapeHit{tMin, false};
    }

    case ShapeKind::Ramp: {
        const glm::vec3 p0 = toShapeLocal(from, shape);
        const glm::vec3 dir = toShapeLocal(to, shape) - p0;
        const float H = 2.0f * shape.half.y, hz = shape.half.z;
        // Top: y <= H (z + hz) / (2 hz), i.e. (0, 2hz, -H).p <= H hz.
        const float len = std::sqrt(4.0f * hz * hz + H * H);
        const Plane planes[] = {
            {{1, 0, 0}, shape.half.x + radius},
            {{-1, 0, 0}, shape.half.x + radius},
            {{0, 0, 1}, hz + radius},
            {{0, 0, -1}, hz + radius},
            {{0, -1, 0}, radius},
            {glm::vec3(0.0f, 2.0f * hz, -H) / len, H * hz / len + radius},
        };
        return clipConvex(p0, dir, planes, 5);
    }
    }
    return std::nullopt;
}

} // namespace tg::sim
