// Game client. Phase 1: offline vertical slice (drive, aim, shoot targets on a
// test map). --connect still performs the network handshake with a server.

#include "client/Connection.h"
#include "client/Game.h"
#include "core/FixedTimestep.h"
#include "core/Log.h"
#include "core/Version.h"
#include "net/Net.h"
#include "sim/SimConfig.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace {

struct Options {
    tg::client::GameOptions game;
    std::string connectHost; // empty = offline
    std::uint16_t port = tg::net::kDefaultPort;
    std::string playerName = "player";
    std::uint64_t maxFrames = 0; // 0 = run until the window closes
    bool verbose = false;
};

template <class T>
bool parseNumber(std::string_view text, T& out)
{
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc{} && ptr == text.data() + text.size();
}

bool parseOptions(int argc, char** argv, Options& opt)
{
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == "--connect" && hasValue) {
            std::string_view target = argv[++i];
            if (const auto colon = target.rfind(':'); colon != std::string_view::npos) {
                if (!parseNumber(target.substr(colon + 1), opt.port))
                    return false;
                target = target.substr(0, colon);
            }
            opt.connectHost = std::string(target);
        } else if (arg == "--name" && hasValue) {
            opt.playerName = argv[++i];
        } else if (arg == "--chassis" && hasValue) {
            opt.game.chassis = argv[++i];
        } else if (arg == "--map" && hasValue) {
            opt.game.map = argv[++i];
        } else if (arg == "--autopilot") {
            opt.game.autopilot = true;
        } else if (arg == "--frames" && hasValue) {
            if (!parseNumber(std::string_view(argv[++i]), opt.maxFrames))
                return false;
        } else if (arg == "-v" || arg == "--verbose") {
            opt.verbose = true;
        } else {
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    Options opt;
    if (!parseOptions(argc, argv, opt)) {
        std::fputs("usage: client [--chassis light|medium|heavy] [--map NAME|FILE] [--autopilot]\n"
                   "              [--connect host[:port]] [--name NAME] [--frames N] [-v]\n",
                   stderr);
        return 2;
    }
    tg::log::init("client", opt.verbose);
    TG_INFO("{} client {} ({})", tg::kGameName, tg::kVersionString, tg::sim::buildInfo());

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        TG_ERROR("SDL_Init failed: {}", SDL_GetError());
        return 1;
    }
    SDL_Window* window = SDL_CreateWindow(tg::kGameName, 1280, 720, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        TG_ERROR("SDL_CreateWindow failed: {}", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    int exitCode = 0;
    {
        tg::client::Game game;
        std::string error;
        if (!game.init(window, opt.game, &error)) {
            TG_ERROR("{}", error);
            exitCode = 1;
        } else {
            TG_INFO("GPU backend: {}", game.backendName());

            tg::net::EnetLibrary enet;
            tg::client::Connection connection;
            if (!opt.connectHost.empty() &&
                (!enet.ok() || !connection.start(opt.connectHost, opt.port, opt.playerName)))
                TG_ERROR("could not start connection");

            std::uint64_t frames = 0;
            double last = tg::monotonicSeconds();
            double fpsTimer = 0.0;
            int fpsFrames = 0;
            while (!game.wantsQuit()) {
                SDL_Event event;
                while (SDL_PollEvent(&event))
                    game.handleEvent(event);
                connection.poll();

                const double now = tg::monotonicSeconds();
                const double elapsed = now - last;
                last = now;
                if (!game.frame(elapsed)) {
                    exitCode = 1;
                    break;
                }

                fpsTimer += elapsed;
                ++fpsFrames;
                if (fpsTimer >= 1.0) {
                    const std::string title = std::string(tg::kGameName) + " - " + std::to_string(fpsFrames) +
                                              " fps - " + game.backendName();
                    SDL_SetWindowTitle(window, title.c_str());
                    fpsTimer = 0.0;
                    fpsFrames = 0;
                }
                if (opt.maxFrames != 0 && ++frames >= opt.maxFrames)
                    break;
            }
            connection.disconnect();
        }
    }

    SDL_DestroyWindow(window);
    SDL_Quit();
    TG_INFO("bye");
    return exitCode;
}
