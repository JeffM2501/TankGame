#pragma once

// The editor's camera: it orbits a point (the target), pans across the view
// and zooms towards it; flying moves the target and camera together.

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace tg::edit {

struct Ray {
    glm::vec3 origin{0.0f};
    glm::vec3 dir{0.0f, 0.0f, -1.0f}; // unit length
};

class OrbitCamera {
public:
    inline static constexpr float kMinDistance = 1.0f;
    inline static constexpr float kMaxDistance = 2000.0f;
    inline static constexpr float kNear = 0.1f;
    inline static constexpr float kFar = 5000.0f;

    glm::vec3 target{0.0f};
    float yaw = 0.6f;       // radians about +Y; 0 looks along -Z
    float pitch = 0.75f;    // radians above the target's horizon
    float distance = 120.0f;
    float fovY = 0.9f;      // radians

    [[nodiscard]] glm::vec3 position() const;
    [[nodiscard]] glm::vec3 forward() const; // unit, from the camera to the target
    [[nodiscard]] glm::vec3 right() const;   // unit, level with the ground
    [[nodiscard]] glm::mat4 view() const;
    [[nodiscard]] glm::mat4 projection(float aspect) const;
    [[nodiscard]] glm::mat4 viewProjection(glm::vec2 viewport) const;

    // The ray under a pixel (origin top left) of a viewport that size.
    [[nodiscard]] Ray ray(glm::vec2 pixel, glm::vec2 viewport) const;

    // Mouse drags in pixels.
    void orbit(glm::vec2 deltaPixels);
    void pan(glm::vec2 deltaPixels, float viewportHeight);
    // Wheel steps: positive zooms in.
    void zoom(float steps);
    // Moves target and camera: x right, y up, z forward (metres).
    void fly(const glm::vec3& move);
    // Looks at a box from the current direction, near enough to fill the view.
    void frame(const glm::vec3& min, const glm::vec3& max);
};

} // namespace tg::edit
