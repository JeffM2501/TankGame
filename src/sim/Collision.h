#pragma once

// Collision primitives for the arcade tank controller and projectiles.
// World boxes only rotate about the Y axis (yaw), which keeps the maths simple.

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <optional>

namespace tg::sim {

// Yaw convention used everywhere: yaw 0 faces +Z, positive yaw turns toward +X
// (counter-clockwise seen from above).
glm::vec3 forwardFromYaw(float yawRadians);
glm::vec3 directionFromYawPitch(float yawRadians, float pitchRadians);
glm::vec3 rotateY(const glm::vec3& v, float yawRadians);

struct CollisionBox {
    glm::vec3 base{0.0f};  // bottom centre
    glm::vec3 half{0.5f};  // half extents (x, y, z)
    float yaw = 0.0f;      // radians

    static CollisionBox fromSize(const glm::vec3& base, const glm::vec3& size, float yawRadians);

    [[nodiscard]] float bottom() const { return base.y; }
    [[nodiscard]] float top() const { return base.y + 2.0f * half.y; }
    [[nodiscard]] glm::vec3 center() const { return {base.x, base.y + half.y, base.z}; }
};

// If a circle (in XZ) overlaps the box footprint, returns the XZ offset that
// moves the circle out of it along the shortest path.
std::optional<glm::vec2> circleBoxPushOut(const glm::vec2& center, float radius, const CollisionBox& box);

// True if the circle overlaps the box footprint by more than `margin`.
bool circleOverlapsBox(const glm::vec2& center, float radius, const CollisionBox& box, float margin = 0.01f);

// Sweeps a sphere of `radius` from `from` to `to`. Returns the hit fraction in
// [0, 1] of the first contact with the box, or nullopt.
std::optional<float> sweepSphereBox(const glm::vec3& from, const glm::vec3& to, float radius, const CollisionBox& box);

} // namespace tg::sim
