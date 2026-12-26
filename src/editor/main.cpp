// The TankGame editor: opens a map (or prefab) file, shows it as the game
// does, and edits it with undo and redo. Usage:
//   editor [map.json] [--verbose] [--max-frames N]

#include "core/Log.h"
#include "core/Version.h"
#include "editor/Editor.h"
#include "editor/LogSink.h"
#include "render/SdlHandles.h"

#include <SDL3/SDL.h>

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace
{

// Says why the editor stopped, if it stops by an exception nothing caught.
void OnTerminate()
{
    std::string why = "unknown";
    if (const std::exception_ptr e = std::current_exception())
    {
        try
        {
            std::rethrow_exception(e);
        }
        catch (const std::exception& ex)
        {
            why = ex.what();
        }
        catch (...)
        {
            why = "not a std::exception";
        }
    }
    else
    {
        why = "no exception (std::terminate called)";
    }
    TG_ERROR("the editor stopped: uncaught exception: {}", why);
    spdlog::default_logger()->flush();
    std::abort();
}

} // namespace

int main(int argc, char** argv)
{
    std::set_terminate(OnTerminate);
    tg::editor::EditorOptions options;
    bool verbose = false;
    std::uint64_t maxFrames = 0; // 0: until closed (a number makes a quick smoke test)
    for (int i = 1; i < argc; ++i)
    {
        const char* a = argv[i];
        if (std::strcmp(a, "--verbose") == 0)
        {
            verbose = true;
        }
        else if (std::strcmp(a, "--max-frames") == 0 && i + 1 < argc)
        {
            maxFrames = std::strtoull(argv[++i], nullptr, 10);
        }
        else if (std::strcmp(a, "--help") == 0 || a[0] == '-')
        {
            std::fprintf(stderr, "usage: editor [map.json] [--verbose] [--max-frames N]\n");
            return a[0] == '-' && std::strcmp(a, "--help") != 0 ? 2 : 0;
        }
        else
        {
            options.file = a;
        }
    }
    tg::log::Init("editor", verbose);
    auto sink = std::make_shared<tg::editor::LogSink>();
    spdlog::default_logger()->sinks().push_back(sink);
    TG_INFO("{} editor {}", tg::GAME_NAME, tg::VERSION_STRING);

    const tg::render::SdlLibrary sdl(SDL_INIT_VIDEO);
    if (!sdl.Ok())
    {
        TG_ERROR("SDL_Init failed: {}", SDL_GetError());
        return 1;
    }
    const tg::render::WindowHandle window(
        SDL_CreateWindow("TankGame Editor", 1600, 900, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY));
    if (!window)
    {
        TG_ERROR("SDL_CreateWindow failed: {}", SDL_GetError());
        return 1;
    }

    int exitCode = 0;
    {
        tg::editor::Editor editor;
        std::string error;
        if (!editor.Init(window.get(), options, sink, &error))
        {
            TG_ERROR("{}", error);
            exitCode = 1;
        }
        else
        {
            TG_INFO("GPU backend: {}", editor.BackendName());
            std::uint64_t frames = 0;
            std::uint64_t last = SDL_GetTicksNS();
            while (!editor.WantsQuit())
            {
                SDL_Event event;
                while (SDL_PollEvent(&event))
                {
                    editor.HandleEvent(event);
                }
                const std::uint64_t now = SDL_GetTicksNS();
                const double dt = static_cast<double>(now - last) * 1e-9;
                last = now;
                if (!editor.Frame(dt))
                {
                    exitCode = 1;
                    break;
                }
                if (maxFrames != 0 && ++frames >= maxFrames)
                {
                    break;
                }
            }
        }
    }
    spdlog::default_logger()->sinks().pop_back(); // the sink goes with the editor's panels
    TG_INFO("bye");
    return exitCode;
}
