#pragma once

// What the Add panel hands the viewport in an ImGui drag and drop.

namespace tg::editor {

inline constexpr const char* kPlaceablePayload = "TG_PLACEABLE";

struct PlaceablePayload {
    char kind[16] = {};  // entity, prefab or model
    char name[240] = {}; // the entity kind, prefab name or model name
};

} // namespace tg::editor
