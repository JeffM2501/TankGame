# Dear ImGui (vendored)

- Version: 1.93.1, docking branch
  (https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1-docking.zip).
- Kept: the core sources and headers from the top folder, and from `backends/`
  the SDL3 platform layer and the SDL_GPU renderer (`imgui_impl_sdl3.*`,
  `imgui_impl_sdlgpu3*`). No local patches.
- Used by the map editor only (`src/editor`); the game's UI stays on RmlUi.
- License: MIT (`LICENSE.txt`).
