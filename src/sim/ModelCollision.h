#pragma once

// Collision primitives authored in a glTF model. A node whose name starts with
// "col_box", "col_ramp" or "col_cyl" is a collider (never drawn): the unit
// primitive (a cube, wedge or cylinder spanning -0.5..0.5 on each axis, the
// wedge rising from -Z to +Z as the renderer's) under that node's transform
// in the model. The transform may only scale, turn about the vertical axis and
// move; a cylinder's X and Z scales must match (its diameter). Any other name
// starting with "col_" is an error, so typos don't silently vanish.

#include "sim/Map.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tg::sim
{

inline constexpr std::size_t MAX_MODEL_COLLIDERS = 256;

// True for node names the renderer must skip.
bool IsColliderNodeName(std::string_view name);

// Colliders in model space, from glTF or glb bytes (the .glb's own nodes). Mesh buffers are not
// needed, so a .gltf without its .bin parses too.
std::optional<std::vector<PlacedShape>> ParseModelColliders(const void* data, std::size_t size,
                                                            std::string* error = nullptr);
// A model file's colliders: its sidecar's when that lists colliders
// (sim/ModelSetup.h), else its collider nodes.
std::optional<std::vector<PlacedShape>> LoadModelColliders(const std::filesystem::path& file,
                                                           std::string* error = nullptr);

} // namespace tg::sim
