#pragma once

// Owners for the SDL objects that live in a scope: each frees its object when
// it goes out of scope, and moves but doesn't copy. (GPU objects belong to the
// Renderer, which releases them with its device.)

#include <SDL3/SDL.h>

#include <memory>

namespace tg::render
{

struct SdlDeleter
{
    void operator()(SDL_Window* window) const
    {
        SDL_DestroyWindow(window);
    }
    void operator()(SDL_Surface* surface) const
    {
        SDL_DestroySurface(surface);
    }
    void operator()(void* memory) const
    {
        SDL_free(memory);
    }
};

using WindowHandle = std::unique_ptr<SDL_Window, SdlDeleter>;
using SurfaceHandle = std::unique_ptr<SDL_Surface, SdlDeleter>;
using SdlMemory = std::unique_ptr<void, SdlDeleter>;

// SDL itself: initialized while this lives. Declare it before any window.
class SdlLibrary
{
public:
    explicit SdlLibrary(SDL_InitFlags flags) : m_ok(SDL_Init(flags))
    {
    }
    ~SdlLibrary()
    {
        SDL_Quit();
    }
    SdlLibrary(const SdlLibrary&) = delete;
    SdlLibrary& operator=(const SdlLibrary&) = delete;

    [[nodiscard]] bool Ok() const
    {
        return m_ok;
    }

private:
    bool m_ok = false;
};

} // namespace tg::render
