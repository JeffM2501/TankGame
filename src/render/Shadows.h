#pragma once

// Cascaded shadow maps for the sun, worked out on the CPU: where the view
// splits into cascades, the light's projection fitted around each slice of
// the view (stable: a sphere around the slice, snapped to whole shadow-map
// texels, so edges don't shimmer as the camera moves or turns), and which
// casters each cascade needs. Quality presets choose map size, cascade
// count and distance.

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace tg::render {

enum class Quality { Low, Medium, High };

[[nodiscard]] const char* qualityName(Quality q); // "low", "medium", "high"
[[nodiscard]] std::optional<Quality> parseQuality(std::string_view name);

inline constexpr int kMaxCascades = 4;

struct ShadowSettings {
    int mapSize = 2048;      // texels a side, per cascade
    int cascades = 3;        // 1..kMaxCascades
    float distance = 100.0f; // metres from the camera that get shadows
};
[[nodiscard]] ShadowSettings shadowSettings(Quality q);

// count + 1 view distances from near to far: a blend (lambda 0..1) of even
// and logarithmic splits, so the near cascades are small and sharp.
[[nodiscard]] std::vector<float> cascadeSplits(float nearDist, float farDist, int count, float lambda = 0.75f);

// The camera's frustum from its view-projection (depth 0..1) and position.
struct ViewFrustum {
    glm::vec3 eye{0.0f};
    glm::vec3 forward{0.0f, 0.0f, -1.0f};
    std::array<glm::vec3, 4> nearCorners{};
    std::array<glm::vec3, 4> farCorners{};
    float nearDist = 0.0f; // along forward
    float farDist = 0.0f;
};
[[nodiscard]] ViewFrustum viewFrustum(const glm::mat4& viewProj, const glm::vec3& eye);
// The 8 corners of the part of the frustum between two view distances.
[[nodiscard]] std::array<glm::vec3, 8> frustumSlice(const ViewFrustum& frustum, float d0, float d1);

struct Cascade {
    glm::mat4 lightView{1.0f}; // rotation only: world -> light space
    glm::mat4 viewProj{1.0f};  // world -> the cascade's clip space (depth 0..1)
    glm::vec3 boundsMin{0.0f}; // the box in light space it covers
    glm::vec3 boundsMax{0.0f};
    // The tighter box around the slice itself (plus the caster reach towards
    // the sun): only casters in it can shadow what this cascade shows.
    glm::vec3 cullMin{0.0f};
    glm::vec3 cullMax{0.0f};
    float radius = 0.0f;
    float texel = 0.0f; // world size of a shadow-map texel
};
// `casterReach`: how far up the sun's rays beyond the slice casters may
// stand (50 m covers anything up to about 40 m tall under a high sun).
[[nodiscard]] Cascade fitCascade(const std::array<glm::vec3, 8>& corners, const glm::vec3& lightDirection,
                                 int mapSize, float casterReach = 50.0f);
// Whether a sphere can cast a shadow in the cascade.
[[nodiscard]] bool castsInto(const Cascade& cascade, const glm::vec3& center, float radius);

// The view's six clip planes (left, right, bottom, top, near, far) from its
// view-projection (depth 0..1), each (normal, d) with the normal pointing in
// and normalized: a point p is inside when dot(n, p) + d >= 0.
[[nodiscard]] std::array<glm::vec4, 6> clipPlanes(const glm::mat4& viewProj);
// Whether any of a sphere can be in view.
[[nodiscard]] bool sphereInView(const std::array<glm::vec4, 6>& planes, const glm::vec3& center, float radius);

// The world bounds of something that casts a shadow.
struct CasterSphere {
    glm::vec3 center{0.0f};
    float radius = 0.0f;
};
// For each cascade, the casters (indices into `casters`) it has to draw.
[[nodiscard]] std::vector<std::vector<std::uint32_t>> assignCasters(std::span<const Cascade> cascades,
                                                                     std::span<const CasterSphere> casters);

} // namespace tg::render
