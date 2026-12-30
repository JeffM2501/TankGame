// Game client. Offline by default (local World on a test map); with --connect
// it joins a server and plays with prediction and interpolation.

#include "client/Browser.h"
#include "client/Game.h"
#include "core/CrashReport.h"
#include "core/FixedTimestep.h"
#include "core/Log.h"
#include "core/Version.h"
#include "net/Net.h"
#include "render/SdlHandles.h"
#include "sim/SimConfig.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace
{

struct Options
{
    tg::client::GameOptions game;
    std::uint64_t maxFrames = 0; // 0 = run until the window closes
    bool verbose = false;
    std::string testCrash; // --test-crash: how
};

template <class T>
bool ParseNumber(std::string_view text, T& out)
{
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc{} && ptr == text.data() + text.size();
}

bool ParseOptions(int argc, char** argv, Options& opt)
{
    bool offline = false; // --offline, --map, --mode or --autopilot: straight into an offline game
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == "--connect" && hasValue)
        {
            std::string_view target = argv[++i];
            if (const auto colon = target.rfind(':'); colon != std::string_view::npos)
            {
                if (!ParseNumber(target.substr(colon + 1), opt.game.port))
                {
                    return false;
                }
                target = target.substr(0, colon);
            }
            opt.game.connectHost = std::string(target);
        }
        else if (arg == "--name" && hasValue)
        {
            opt.game.playerName = argv[++i];
            opt.game.nameSet = true;
        }
        else if (arg == "--room" && hasValue)
        {
            opt.game.room = argv[++i];
        }
        else if (arg == "--central" && hasValue)
        {
            opt.game.centralUrl = argv[++i];
        }
        else if (arg == "--no-auth")
        {
            opt.game.noAuth = true;
        }
        else if (arg == "--claim-server" && hasValue)
        {
            opt.game.claimServer = argv[++i];
        }
        else if (arg == "--no-remember")
        {
            opt.game.noRemember = true;
        }
        else if (arg == "--sim-latency" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.game.link.latencyMs))
            {
                return false;
            }
        }
        else if (arg == "--sim-jitter" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.game.link.jitterMs))
            {
                return false;
            }
        }
        else if (arg == "--sim-loss" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.game.link.lossPercent))
            {
                return false;
            }
        }
        else if (arg == "--chassis" && hasValue)
        {
            opt.game.chassis = argv[++i];
        }
        else if (arg == "--loadout-screen")
        {
            opt.game.openLoadoutScreen = true;
        }
        else if (arg == "--preset" && hasValue)
        {
            opt.game.preset = argv[++i];
        }
        else if (arg == "--main" && hasValue)
        {
            opt.game.mainWeapon = argv[++i];
        }
        else if (arg == "--alt" && hasValue)
        {
            opt.game.altWeapon = argv[++i];
        }
        else if (arg == "--active" && hasValue)
        {
            opt.game.active = argv[++i];
        }
        else if (arg == "--passive" && hasValue)
        {
            if (!opt.game.passives)
            {
                opt.game.passives.emplace();
            }
            if (std::string_view(argv[++i]) != "none")
            {
                opt.game.passives->push_back(argv[i]);
            }
        }
        else if (arg == "--map" && hasValue)
        {
            opt.game.map = argv[++i];
            offline = true;
        }
        else if (arg == "--offline")
        {
            offline = true;
        }
        else if (arg == "--cache" && hasValue)
        {
            opt.game.cacheDir = argv[++i];
        }
        else if (arg == "--mode" && hasValue)
        {
            opt.game.mode = argv[++i];
            offline = true;
        }
        else if (arg == "--bots" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.game.bots) || opt.game.bots < 1)
            {
                return false;
            }
            offline = true;
        }
        else if (arg == "--bot-skill" && hasValue)
        {
            opt.game.botSkill = argv[++i];
        }
        else if (arg == "--no-sound")
        {
            opt.game.sound = false;
        }
        else if (arg == "--perf")
        {
            opt.game.perfOverlay = true;
        }
        else if (arg == "--autopilot")
        {
            opt.game.autopilot = true;
            offline = true; // without --connect: plays offline, never waits at a menu
        }
        else if (arg == "--reticle" && hasValue)
        {
            // hit, fixed, or fixed:METRES
            const std::string_view v = argv[++i];
            opt.game.reticleSet = true;
            if (v == "hit")
            {
                opt.game.reticleOnHit = true;
            }
            else if (v == "fixed")
            {
                opt.game.reticleOnHit = false;
            }
            else if (v.starts_with("fixed:"))
            {
                double metres = 0.0;
                if (!ParseNumber(v.substr(6), metres) || metres < 1.0 || metres > 1000.0)
                {
                    return false;
                }
                opt.game.reticleOnHit = false;
                opt.game.reticleDistance = static_cast<float>(metres);
            }
            else
            {
                return false;
            }
        }
        else if (arg == "--frames" && hasValue)
        {
            if (!ParseNumber(std::string_view(argv[++i]), opt.maxFrames))
            {
                return false;
            }
        }
        else if (arg == "--test-crash" && hasValue)
        {
            opt.testCrash = argv[++i];
        }
        else if (arg == "-v" || arg == "--verbose")
        {
            opt.verbose = true;
        }
        else
        {
            return false;
        }
    }
    // Otherwise, without --connect, the main menu.
    opt.game.startInMenu = opt.game.connectHost.empty() && !offline;
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    Options opt;
    if (!ParseOptions(argc, argv, opt))
    {
        std::fputs(
            "usage: client [--preset scout|support|sniper|tank] [--chassis light|medium|heavy]\n"
            "              [--main ID] [--alt ID|none] [--active ID|none] [--passive ID|none]...\n"
            "              [--offline] [--map NAME|FILE] [--mode ffa|tdm|ctf|lobby] [--autopilot] [--loadout-screen] "
            "[--no-sound] [--perf]\n"
            "              [--bots N] [--bot-skill easy|normal|hard]   (a match against bots on this computer)\n"
            "              [--reticle hit|fixed|fixed:METRES]\n"
            "              [--connect host[:port]] [--name NAME] [--room NAME] [--cache DIR] [--frames N] [-v]\n"
            "              [--central URL]   (the account service for signing in; kept in the settings)\n"
            "              [--no-auth]   (--connect to a local server that checks no tickets)\n"
            "              [--claim-server CODE]   (claim the game server that printed CODE for your account)\n"
            "              [--no-remember]   (start signed out and keep no sign-in: a second account for testing)\n"
            "              [--test-crash access|throw|abort|overflow|thread]   (crash, to try the crash reports)\n"
            "              [--sim-latency MS] [--sim-jitter MS] [--sim-loss PERCENT]\n",
            stderr);
        return 2;
    }
    tg::log::Init("client", opt.verbose);
    TG_INFO("{} client {} ({})", tg::GAME_NAME, tg::VERSION_STRING, tg::sim::BuildInfo());
    tg::crash::OnPurpose(opt.testCrash);

    const tg::render::SdlLibrary sdl(SDL_INIT_VIDEO);
    if (!sdl.Ok())
    {
        TG_ERROR("SDL_Init failed: {}", SDL_GetError());
        return 1;
    }
    const tg::render::WindowHandle window(
        SDL_CreateWindow(tg::GAME_NAME, 1280, 720, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY));
    if (!window)
    {
        TG_ERROR("SDL_CreateWindow failed: {}", SDL_GetError());
        return 1;
    }

    int exitCode = 0;
    tg::net::EnetLibrary enet;
    if (!enet.Ok())
    {
        TG_ERROR("ENet initialization failed");
        exitCode = 1;
    }
    else
    {
        tg::client::Game game;
        std::string error;
        if (!game.Init(window.get(), opt.game, &error))
        {
            TG_ERROR("{}", error);
            exitCode = 1;
        }
        else
        {
            TG_INFO("GPU backend: {}", game.BackendName());

            std::uint64_t frames = 0;
            double last = tg::MonotonicSeconds();
            double fpsTimer = 0.0;
            int fpsFrames = 0;
            while (!game.WantsQuit())
            {
                SDL_Event event;
                while (SDL_PollEvent(&event))
                {
                    game.HandleEvent(event);
                }

                const double now = tg::MonotonicSeconds();
                double elapsed = now - last;
                last = now;
                if (tg::client::browser::ACTIVE)
                {
                    elapsed = std::min(elapsed, 0.25); // the page was hidden: no time passed in the game
                }
                if (!game.Frame(elapsed))
                {
                    exitCode = 1;
                    break;
                }
                tg::client::browser::WaitForNextFrame();

                fpsTimer += elapsed;
                ++fpsFrames;
                if (fpsTimer >= 1.0)
                {
                    const std::string title = std::string(tg::GAME_NAME) + " - " + std::to_string(fpsFrames) +
                                              " fps - " + game.BackendName() + " - " + game.StatusText();
                    SDL_SetWindowTitle(window.get(), title.c_str());
                    fpsTimer = 0.0;
                    fpsFrames = 0;
                }
                if (opt.maxFrames != 0 && ++frames >= opt.maxFrames)
                {
                    break;
                }
            }
        }
    }

    TG_INFO("bye");
    return exitCode;
}
