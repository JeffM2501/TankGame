#pragma once

// The procedural sky and the ambient light it gives, worked out on the CPU
// at start-up (and whenever the sky changes): radiance in any direction, its
// diffuse irradiance as 9 spherical-harmonic coefficients, and a small cube
// map prefiltered for GGX reflections, one mip level per roughness step.
// sky.hlsl and world.hlsl evaluate the same model on the GPU.
//
// Everything here is linear light.

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <array>
#include <vector>

namespace tg::render {

struct SkyParams {
    glm::vec3 zenith{0.0f};
    glm::vec3 horizon{0.0f};
    glm::vec3 ground{0.0f};
    glm::vec3 toSun{0.0f, 1.0f, 0.0f}; // normalised, towards the sun
    glm::vec3 sunColor{0.0f};           // the sun's light: irradiance on a surface facing it
    float sunDisc = 0.0f;                 // radiance of the disc as drawn (not lighting)
};

// The sky for a display (sRGB) colour, the one the map or editor chooses, and
// the direction sunlight travels.
[[nodiscard]] SkyParams makeSky(const glm::vec3& displayColor, const glm::vec3& lightDirection);

// Radiance from direction `dir` (normalised), without the sun disc: the
// gradient and the glow around the sun. What fog fades to, and what
// reflections and ambient light see.
[[nodiscard]] glm::vec3 skyRadiance(const SkyParams& sky, const glm::vec3& dir);

// Irradiance on a surface facing `n`, as SH9 (already convolved with the
// cosine lobe): evaluate with evalIrradiance.
using IrradianceSH = std::array<glm::vec3, 9>;
[[nodiscard]] IrradianceSH skyIrradiance(const SkyParams& sky);
[[nodiscard]] glm::vec3 evalIrradiance(const IrradianceSH& sh, const glm::vec3& n);

// A cube map of skyRadiance, prefiltered with the GGX lobe: level l is
// (size >> l) texels a side, for roughness l / (levels - 1). Faces in the
// order +X, -X, +Y, -Y, +Z, -Z; texels row by row from the top (RGBA, A = 1).
struct SkyCube {
    int size = 0;
    int levels = 0;
    // [level][face] -> size_l * size_l texels
    std::vector<std::array<std::vector<glm::vec4>, 6>> texels;
};
[[nodiscard]] SkyCube prefilterSky(const SkyParams& sky, int size, int levels, int samples = 64);

// The direction through texel (x, y) of a cube face of `size` texels.
[[nodiscard]] glm::vec3 cubeTexelDirection(int face, int x, int y, int size);

} // namespace tg::render
