#pragma once

// Collision primitives for the arcade tank controller and projectiles.
// Shapes only rotate about the Y axis (yaw), which keeps the maths simple.

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <cstdint>
#include <optional>

namespace tg::sim
{

// Yaw convention used everywhere: yaw 0 faces +Z, positive yaw turns toward +X
// (counter-clockwise seen from above).
glm::vec3 ForwardFromYaw(float yawRadians);
glm::vec3 DirectionFromYawPitch(float yawRadians, float pitchRadians);
glm::vec3 RotateY(const glm::vec3& v, float yawRadians);

struct CollisionBox
{
    glm::vec3 base{0.0f}; // bottom centre
    glm::vec3 half{0.5f}; // half extents (x, y, z)
    float yaw = 0.0f;     // radians

    static CollisionBox FromSize(const glm::vec3& base, const glm::vec3& size, float yawRadians);

    [[nodiscard]] float Bottom() const
    {
        return base.y;
    }
    [[nodiscard]] float Top() const
    {
        return base.y + 2.0f * half.y;
    }
    [[nodiscard]] glm::vec3 Center() const
    {
        return {base.x, base.y + half.y, base.z};
    }
};

// If a circle (in XZ) overlaps the box footprint, returns the XZ offset that
// moves the circle out of it along the shortest path.
std::optional<glm::vec2> CircleBoxPushOut(const glm::vec2& center, float radius, const CollisionBox& box);

// True if the circle overlaps the box footprint by more than `margin`.
bool CircleOverlapsBox(const glm::vec2& center, float radius, const CollisionBox& box, float margin = 0.01f);

// Sweeps a sphere of `radius` from `from` to `to`. Returns the hit fraction in
// [0, 1] of the first contact with the box, or nullopt.
std::optional<float> SweepSphereBox(const glm::vec3& from, const glm::vec3& to, float radius, const CollisionBox& box);

enum class ShapeKind : std::uint8_t
{
    BOX,
    RAMP,
    CYLINDER
};

// A static solid of the map. All kinds have a footprint centred on `base`
// (the bottom centre) and a height of 2 * half.y.
//   Box:      a yawed box.
//   Ramp:     a wedge on the box's footprint whose top rises from 0 at the
//             local -z edge to full height at the local +z edge: you drive up
//             it facing the ramp's yaw.
//   Cylinder: upright, radius half.x (half.z == half.x).
struct CollisionShape
{
    ShapeKind kind = ShapeKind::BOX;
    glm::vec3 base{0.0f};
    glm::vec3 half{0.5f};
    float yaw = 0.0f; // radians

    // size: (width, height, depth) for boxes and ramps, (diameter, height, -) for cylinders.
    static CollisionShape Make(ShapeKind kind, const glm::vec3& base, const glm::vec3& size, float yawRadians);
    static CollisionShape FromBox(const CollisionBox& box);

    [[nodiscard]] float Bottom() const
    {
        return base.y;
    }
    [[nodiscard]] float Top() const
    {
        return base.y + 2.0f * half.y;
    }
    [[nodiscard]] glm::vec3 Center() const
    {
        return {base.x, base.y + half.y, base.z};
    }
    // The box around it (for a cylinder, the square around its circle).
    [[nodiscard]] CollisionBox GetBounds() const
    {
        return {base, half, yaw};
    }
    // Radius of the circle about (base.x, base.z) that holds the footprint.
    [[nodiscard]] float FootprintRadius() const;
    // Ramps: rise over run. Other kinds: 0.
    [[nodiscard]] float Slope() const;
    // Height of the top surface above the ground at a world XZ point, the
    // point clamped onto the footprint (a ramp's slope; flat for the others).
    [[nodiscard]] float SurfaceAt(const glm::vec2& xz) const;
    // The highest that surface gets under a circle at xz (a ramp's uphill edge).
    [[nodiscard]] float SurfaceMaxAt(const glm::vec2& xz, float radius) const;
};

std::optional<glm::vec2> CircleShapePushOut(const glm::vec2& center, float radius, const CollisionShape& shape);
bool CircleOverlapsShape(const glm::vec2& center, float radius, const CollisionShape& shape, float margin = 0.01f);

struct ShapeHit
{
    float t = 0.0f;     // fraction of the sweep, [0, 1]
    bool slope = false; // entered through a ramp's sloped top
};
// As SweepSphereBox, for any shape (same generous approximation at edges).
std::optional<ShapeHit> SweepSphereShape(const glm::vec3& from, const glm::vec3& to, float radius,
                                         const CollisionShape& shape);

} // namespace tg::sim
