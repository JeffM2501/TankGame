# RmlUi (vendored)

- Version: 6.3 (https://github.com/mikke89/RmlUi/archive/refs/tags/6.3.tar.gz,
  sha256 d977298bb6147610e5984d5db85ddf284020d655a8713913f6982074f1dbdede)
- Kept: `Include/RmlUi/{Core.h,Core,Config}`, `Source/Core`, and from `Backends/`
  the SDL3 platform layer and the SDL_GPU renderer with its precompiled shaders.
- Local patch: `Backends/RmlUi_Renderer_SDL_GPU.cpp` loads images with SDL's BMP
  loader when `RMLUI_SDL_GPU_NO_SDL_IMAGE` is defined, so SDL3_image is not needed.
- Local patch: the same file can take WGSL shaders, for SDL's WebGPU backend in
  the browser build (docs/WEB.md). They are in `Backends/RmlUi_SDL_GPU/ShadersWGSL.h`,
  written by hand from the three shaders beside it.
- License: MIT (`LICENSE.txt`).
