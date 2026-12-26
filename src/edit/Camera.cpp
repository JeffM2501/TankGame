#include "edit/Camera.h"

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/geometric.hpp>
#include <glm/matrix.hpp>

#include <algorithm>
#include <cmath>

namespace tg::edit
{

namespace
{

constexpr float ORBIT_SPEED = 0.006f; // radians per pixel
constexpr float MAX_PITCH = 1.55f;    // just short of straight down
constexpr float MIN_PITCH = -1.2f;
constexpr float ZOOM_STEP = 0.88f; // distance multiplier per wheel step

} // namespace

glm::vec3 OrbitCamera::Position() const
{
    const glm::vec3 back{std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)};
    return target + back * distance;
}

glm::vec3 OrbitCamera::Forward() const
{
    return glm::normalize(target - Position());
}

glm::vec3 OrbitCamera::Right() const
{
    return {std::cos(yaw), 0.0f, -std::sin(yaw)};
}

glm::mat4 OrbitCamera::View() const
{
    return glm::lookAtRH(Position(), target, glm::vec3(0, 1, 0));
}

glm::mat4 OrbitCamera::Projection(float aspect) const
{
    return glm::perspectiveRH_ZO(fovY, aspect, NEAR_PLANE, FAR_PLANE);
}

glm::mat4 OrbitCamera::ViewProjection(glm::vec2 viewport) const
{
    const float aspect = viewport.y > 0.0f ? viewport.x / viewport.y : 16.0f / 9.0f;
    return Projection(aspect) * View();
}

Ray OrbitCamera::GetRay(glm::vec2 pixel, glm::vec2 viewport) const
{
    const glm::mat4 inverse = glm::inverse(ViewProjection(viewport));
    const float x = viewport.x > 0.0f ? 2.0f * pixel.x / viewport.x - 1.0f : 0.0f;
    const float y = viewport.y > 0.0f ? 1.0f - 2.0f * pixel.y / viewport.y : 0.0f;
    glm::vec4 nearPoint = inverse * glm::vec4(x, y, 0.0f, 1.0f);
    glm::vec4 farPoint = inverse * glm::vec4(x, y, 1.0f, 1.0f);
    nearPoint /= nearPoint.w;
    farPoint /= farPoint.w;
    return {glm::vec3(nearPoint), glm::normalize(glm::vec3(farPoint - nearPoint))};
}

void OrbitCamera::Orbit(glm::vec2 deltaPixels)
{
    yaw -= deltaPixels.x * ORBIT_SPEED;
    pitch = std::clamp(pitch + deltaPixels.y * ORBIT_SPEED, MIN_PITCH, MAX_PITCH);
}

void OrbitCamera::Pan(glm::vec2 deltaPixels, float viewportHeight)
{
    // Metres per pixel at the target's distance, so the target stays under the mouse.
    const float perPixel = viewportHeight > 0.0f ? 2.0f * distance * std::tan(fovY * 0.5f) / viewportHeight : 0.0f;
    const glm::vec3 up = glm::normalize(glm::cross(Right(), Forward()));
    target += (-deltaPixels.x * Right() + deltaPixels.y * up) * perPixel;
}

void OrbitCamera::Zoom(float steps)
{
    distance = std::clamp(distance * std::pow(ZOOM_STEP, steps), MIN_DISTANCE, MAX_DISTANCE);
}

void OrbitCamera::Fly(const glm::vec3& move)
{
    target += Right() * move.x + glm::vec3(0, 1, 0) * move.y + Forward() * move.z;
}

void OrbitCamera::Frame(const glm::vec3& min, const glm::vec3& max)
{
    target = (min + max) * 0.5f;
    const float radius = std::max(0.5f * glm::length(max - min), 1.0f);
    distance = std::clamp(radius / std::sin(fovY * 0.5f), MIN_DISTANCE, MAX_DISTANCE);
}

} // namespace tg::edit
