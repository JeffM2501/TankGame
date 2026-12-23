#include "edit/Camera.h"

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/geometric.hpp>
#include <glm/matrix.hpp>

#include <algorithm>
#include <cmath>

namespace tg::edit {

namespace {

constexpr float kOrbitSpeed = 0.006f;  // radians per pixel
constexpr float kMaxPitch = 1.55f;     // just short of straight down
constexpr float kMinPitch = -1.2f;
constexpr float kZoomStep = 0.88f;     // distance multiplier per wheel step

} // namespace

glm::vec3 OrbitCamera::position() const
{
    const glm::vec3 back{std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)};
    return target + back * distance;
}

glm::vec3 OrbitCamera::forward() const
{
    return glm::normalize(target - position());
}

glm::vec3 OrbitCamera::right() const
{
    return {std::cos(yaw), 0.0f, -std::sin(yaw)};
}

glm::mat4 OrbitCamera::view() const
{
    return glm::lookAtRH(position(), target, glm::vec3(0, 1, 0));
}

glm::mat4 OrbitCamera::projection(float aspect) const
{
    return glm::perspectiveRH_ZO(fovY, aspect, kNear, kFar);
}

glm::mat4 OrbitCamera::viewProjection(glm::vec2 viewport) const
{
    const float aspect = viewport.y > 0.0f ? viewport.x / viewport.y : 16.0f / 9.0f;
    return projection(aspect) * view();
}

Ray OrbitCamera::ray(glm::vec2 pixel, glm::vec2 viewport) const
{
    const glm::mat4 inverse = glm::inverse(viewProjection(viewport));
    const float x = viewport.x > 0.0f ? 2.0f * pixel.x / viewport.x - 1.0f : 0.0f;
    const float y = viewport.y > 0.0f ? 1.0f - 2.0f * pixel.y / viewport.y : 0.0f;
    glm::vec4 nearPoint = inverse * glm::vec4(x, y, 0.0f, 1.0f);
    glm::vec4 farPoint = inverse * glm::vec4(x, y, 1.0f, 1.0f);
    nearPoint /= nearPoint.w;
    farPoint /= farPoint.w;
    return {glm::vec3(nearPoint), glm::normalize(glm::vec3(farPoint - nearPoint))};
}

void OrbitCamera::orbit(glm::vec2 deltaPixels)
{
    yaw -= deltaPixels.x * kOrbitSpeed;
    pitch = std::clamp(pitch + deltaPixels.y * kOrbitSpeed, kMinPitch, kMaxPitch);
}

void OrbitCamera::pan(glm::vec2 deltaPixels, float viewportHeight)
{
    // Metres per pixel at the target's distance, so the target stays under the mouse.
    const float perPixel = viewportHeight > 0.0f ? 2.0f * distance * std::tan(fovY * 0.5f) / viewportHeight : 0.0f;
    const glm::vec3 up = glm::normalize(glm::cross(right(), forward()));
    target += (-deltaPixels.x * right() + deltaPixels.y * up) * perPixel;
}

void OrbitCamera::zoom(float steps)
{
    distance = std::clamp(distance * std::pow(kZoomStep, steps), kMinDistance, kMaxDistance);
}

void OrbitCamera::fly(const glm::vec3& move)
{
    target += right() * move.x + glm::vec3(0, 1, 0) * move.y + forward() * move.z;
}

void OrbitCamera::frame(const glm::vec3& min, const glm::vec3& max)
{
    target = (min + max) * 0.5f;
    const float radius = std::max(0.5f * glm::length(max - min), 1.0f);
    distance = std::clamp(radius / std::sin(fovY * 0.5f), kMinDistance, kMaxDistance);
}

} // namespace tg::edit
