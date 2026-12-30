// Milestone 1 of docs/WEB.md: the game's own renderer drawing one fixed scene,
// in a browser (SDL's WebGPU backend) or on the desktop, to compare the two.
// Every pipeline is used: shadows, sky, world, SSAO, decals, transparent,
// bloom, tone mapping, FXAA and HUD rectangles.

#include "core/Log.h"
#include "render/Model.h"
#include "render/Renderer.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <glm/gtc/matrix_transform.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>

// Suspends the program (JSPI) until the browser wants the next frame.
EM_ASYNC_JS(void, WaitForNextFrame, (), { await new Promise((done) => requestAnimationFrame(done)); });
EM_JS(void, Report, (const char* key, const char* value), { window.spike[UTF8ToString(key)] = UTF8ToString(value); });
#else
#ifdef _WIN32
#include <windows.h>
#endif
static void WaitForNextFrame()
{
}
static void Report(const char* key, const char* value)
{
    TG_INFO("{} = {}", key, value);
}
#endif

namespace
{

constexpr int WIDTH = 960, HEIGHT = 540;

// Exceptions thrown and caught with a suspension in between, ours and a library's.
std::string TestExceptions()
{
    int caught = 0;
    for (int i = 0; i < 3; ++i)
    {
        try
        {
            WaitForNextFrame();
            throw std::runtime_error("after a wait");
        }
        catch (const std::exception&)
        {
            WaitForNextFrame();
            ++caught;
        }
        try
        {
            WaitForNextFrame();
            (void)nlohmann::json::parse("{ broken");
        }
        catch (const nlohmann::json::exception&)
        {
            ++caught;
        }
    }
    return caught == 6 ? "ok" : "caught " + std::to_string(caught) + " of 6";
}

struct Scene
{
    tg::render::MeshId cube, ground, sphere, shield, beam;
    tg::render::MaterialId checker, metal, painted;
    tg::render::Model tank;
};

Scene MakeScene(tg::render::Renderer& r, const char* tankFile)
{
    using namespace tg::render;
    Scene s{};
    s.cube = r.CreateMesh(MakeCube());
    s.ground = r.CreateMesh(MakeGroundPlane(60.0f));
    s.sphere = r.CreateMesh(MakeSphere(48, 32));
    s.shield = s.sphere;
    s.beam = r.CreateMesh(MakeBeamTube());
    std::vector<std::uint8_t> pixels(128 * 128 * 4), normals(pixels.size());
    for (int y = 0; y < 128; ++y)
    {
        for (int x = 0; x < 128; ++x)
        {
            const std::size_t at = static_cast<std::size_t>(y * 128 + x) * 4;
            const bool light = ((x / 16) + (y / 16)) % 2 == 0;
            pixels[at] = light ? 220 : 60;
            pixels[at + 1] = light ? 200 : 90;
            pixels[at + 2] = light ? 170 : 110;
            pixels[at + 3] = 255;
            normals[at] = x % 16 < 2 ? 70 : x % 16 > 13 ? 186 : 128;
            normals[at + 1] = y % 16 < 2 ? 186 : y % 16 > 13 ? 70 : 128;
            normals[at + 2] = 240;
            normals[at + 3] = 255;
        }
    }
    PbrMaterial checker;
    checker.roughness = 0.6f;
    checker.baseColorTexture = r.CreateTexture(pixels.data(), 128, 128, true);
    checker.normalTexture = r.CreateTexture(normals.data(), 128, 128, false);
    s.checker = r.CreateMaterial(checker);
    PbrMaterial metal;
    metal.metallic = 1.0f;
    metal.roughness = 0.2f;
    s.metal = r.CreateMaterial(metal);
    PbrMaterial painted;
    painted.roughness = 0.5f;
    painted.teamPaint = 1.0f;
    s.painted = r.CreateMaterial(painted);
    std::string error;
    auto tank = LoadModel(r, tankFile, &error);
    if (!tank)
    {
        throw std::runtime_error("tank: " + error);
    }
    s.tank = std::move(*tank);
    return s;
}

bool DrawScene(tg::render::Renderer& r, const Scene& s)
{
    using tg::render::Material;
    const auto at = [](glm::vec3 p, glm::vec3 scale, float turn = 0.0f)
    {
        return glm::scale(glm::rotate(glm::translate(glm::mat4(1.0f), p), turn, {0, 1, 0}), scale);
    };
    r.DrawMesh(s.ground, glm::mat4(1.0f), {0.55f, 0.6f, 0.5f, 1.0f}, Material::GRID, 2.0f);
    r.DrawMesh(s.cube, at({0, 1, 0}, glm::vec3(2.0f), 0.6f), glm::vec4(1.0f), Material::LIT, 2.0f, s.checker);
    r.DrawMesh(s.sphere, at({3.2f, 1, 0.5f}, glm::vec3(2.0f)), {0.95f, 0.75f, 0.4f, 1.0f}, Material::LIT, 2.0f, s.metal);
    r.DrawMesh(s.cube, at({-3.4f, 0.75f, 0.8f}, {1.5f, 1.5f, 1.5f}, 0.2f), {0.8f, 0.15f, 0.1f, 1.0f}, Material::LIT, 2.0f,
               s.painted, 1.0f);
    r.DrawMesh(s.cube, at({1, 1.5f, -7}, {12.0f, 3.0f, 0.6f}), glm::vec4(1.0f), Material::TILED, 2.0f, s.checker);
    for (int i = 0; i < 12; ++i)
    { // casters into the far cascades
        const auto f = static_cast<float>(i);
        r.DrawMesh(s.cube, at({-22.0f + f * 4.0f, 1.5f, -18.0f - f * 2.0f}, {0.8f, 3.0f, 0.8f}, f), glm::vec4(0.8f, 0.8f, 0.8f, 1.0f));
    }
    DrawModel(r, s.tank, at({-1.0f, 0.0f, -4.0f}, glm::vec3(1.0f), 2.4f), {}, {0.2f, 0.4f, 0.9f, 1.0f}, 1.0f);
    r.DrawMesh(s.shield, at({-3.4f, 0.9f, 0.8f}, glm::vec3(3.2f)), {0.3f, 0.6f, 1.0f, 0.5f}, Material::SHIELD, 8.0f,
               tg::render::DEFAULT_MATERIAL, 0.0f, {1.0f, 0.0f});
    r.DrawMesh(s.beam, at({0.5f, 2.9f, 0.5f}, {0.25f, 0.25f, 9.0f}, 1.3f), {1.0f, 0.3f, 0.2f, 0.9f}, Material::BEAM, 9.0f,
               tg::render::DEFAULT_MATERIAL, 0.0f, {1.0f, 0.0f});
    r.AddLight({{1.6f, 0.7f, 2.4f}, glm::vec3(6.0f, 2.4f, 0.8f), 6.0f});
    r.AddDecal({{-0.8f, 0.0f, 2.8f}, 1.1f, 1.0f});
    r.DrawRect({20, 20}, {220, 44}, {0.0f, 0.0f, 0.0f, 0.6f});
    r.DrawRect({24, 24}, {150, 40}, {0.35f, 0.75f, 1.0f, 0.9f});
    const glm::vec3 eye{2.5f, 3.6f, 9.5f};
    const glm::mat4 view = glm::lookAtRH(eye, glm::vec3(0.0f, 0.8f, 0.0f), glm::vec3(0, 1, 0));
    const float aspect = static_cast<float>(WIDTH) / static_cast<float>(HEIGHT);
    return r.Render(glm::perspectiveRH_ZO(glm::radians(50.0f), aspect, 0.1f, 800.0f) * view, eye);
}

#ifdef _WIN32
// The window as the desktop shows it, whatever covers it.
bool Capture(SDL_Window* window, const char* file)
{
    auto* hwnd = static_cast<HWND>(
        SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), WIDTH, -HEIGHT, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    SelectObject(memory, bitmap);
    bool ok = PrintWindow(hwnd, memory, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT */) != 0;
    GdiFlush();
    SDL_Surface* surface = SDL_CreateSurfaceFrom(WIDTH, HEIGHT, SDL_PIXELFORMAT_XRGB8888, bits, WIDTH * 4);
    ok = ok && surface && SDL_SaveBMP(surface, file);
    SDL_DestroySurface(surface);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return ok;
}
#endif

int Run(int argc, char** argv)
{
    Report("exceptions", TestExceptions().c_str());
    if (!SDL_Init(SDL_INIT_VIDEO))
    {
        throw std::runtime_error(std::string("SDL_Init: ") + SDL_GetError());
    }
    SDL_Window* window = SDL_CreateWindow("web-spike", WIDTH, HEIGHT, 0);
    if (!window)
    {
        throw std::runtime_error(std::string("window: ") + SDL_GetError());
    }
    std::string error;
    auto renderer = std::make_unique<tg::render::Renderer>();
    if (!renderer->Init(window, argc > 1 ? argv[1] : "/shaders", &error))
    {
        throw std::runtime_error(error);
    }
    Report("backend", renderer->BackendName());
    renderer->lightDirection = {-0.6f, -0.7f, 0.45f}; // shadows toward the camera
    const Scene scene = MakeScene(*renderer, argc > 3 ? argv[3] : "/tank.glb");
    const std::uint64_t start = SDL_GetTicksNS();
    std::uint64_t frames = 0;
    for (;;)
    {
        SDL_Event event;
        while (SDL_PollEvent(&event))
        {
            if (event.type == SDL_EVENT_QUIT)
            {
                return 0;
            }
        }
        if (!DrawScene(*renderer, scene))
        {
            throw std::runtime_error(std::string("render: ") + SDL_GetError());
        }
        ++frames;
#ifdef __EMSCRIPTEN__
        EM_ASM({ window.spikeFrame($0, $1); }, static_cast<double>(frames),
               static_cast<double>(SDL_GetTicksNS() - start) / 1e9);
#endif
        WaitForNextFrame();
#ifdef _WIN32
        if (argc > 2 && frames == 60)
        {
            return Capture(window, argv[2]) ? 0 : 1;
        }
#endif
    }
}

} // namespace

int main(int argc, char** argv)
{
    try
    {
        return Run(argc, argv);
    }
    catch (const std::exception& e)
    {
        TG_ERROR("{}", e.what());
        Report("error", e.what());
        return 1;
    }
}
