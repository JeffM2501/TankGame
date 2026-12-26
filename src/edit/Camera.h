#pragma once

// The editor's camera: it orbits a point (the target), pans across the view
// and zooms towards it; flying moves the target and camera together.

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace tg::edit
{

struct Ray
{
    glm::vec3 origin{0.0f};
    glm::vec3 dir{0.0f, 0.0f, -1.0f}; // unit length
};

class OrbitCamera
{
public:
    inline static constexpr float MIN_DISTANCE = 1.0f;
    inline static constexpr float MAX_DISTANCE = 2000.0f;
    inline static constexpr float NEAR_PLANE = 0.1f;
    inline static constexpr float FAR_PLANE = 5000.0f;

    glm::vec3 target{0.0f};
    float yaw = 0.6f;    // radians about +Y; 0 looks along -Z
    float pitch = 0.75f; // radians above the target's horizon
    float distance = 120.0f;
    float fovY = 0.9f; // radians

    [[nodiscard]] glm::vec3 Position() const;
    [[nodiscard]] glm::vec3 Forward() const; // unit, from the camera to the target
    [[nodiscard]] glm::vec3 Right() const;   // unit, level with the ground
    [[nodiscard]] glm::mat4 View() const;
    [[nodiscard]] glm::mat4 Projection(float aspect) const;
    [[nodiscard]] glm::mat4 ViewProjection(glm::vec2 viewport) const;

    // The ray under a pixel (origin top left) of a viewport that size.
    [[nodiscard]] Ray GetRay(glm::vec2 pixel, glm::vec2 viewport) const;

    // Mouse drags in pixels.
    void Orbit(glm::vec2 deltaPixels);
    void Pan(glm::vec2 deltaPixels, float viewportHeight);
    // Wheel steps: positive zooms in.
    void Zoom(float steps);
    // Moves target and camera: x right, y up, z forward (metres).
    void Fly(const glm::vec3& move);
    // Looks at a box from the current direction, near enough to fill the view.
    void Frame(const glm::vec3& min, const glm::vec3& max);
};

} // namespace tg::edit
