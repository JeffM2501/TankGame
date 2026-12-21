// Game client. Phase 0: opens a window, clears it with SDL_GPU every frame and,
// with --connect, performs the Hello/Welcome handshake with a server.

#include "core/FixedTimestep.h"
#include "core/Log.h"
#include "core/Version.h"
#include "net/Messages.h"
#include "net/Net.h"
#include "sim/SimConfig.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <enet/enet.h>

#include <charconv>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace {

struct Options {
    std::string connectHost; // empty = offline
    std::uint16_t port = tg::net::kDefaultPort;
    std::string playerName = "player";
    std::uint64_t maxFrames = 0; // 0 = run until the window closes
    bool verbose = false;
};

bool parseOptions(int argc, char** argv, Options& opt)
{
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == "--connect" && hasValue) {
            std::string_view target = argv[++i];
            if (const auto colon = target.rfind(':'); colon != std::string_view::npos) {
                const auto portText = target.substr(colon + 1);
                const auto [ptr, ec] = std::from_chars(portText.data(), portText.data() + portText.size(), opt.port);
                if (ec != std::errc{} || ptr != portText.data() + portText.size())
                    return false;
                target = target.substr(0, colon);
            }
            opt.connectHost = std::string(target);
        } else if (arg == "--name" && hasValue) {
            opt.playerName = argv[++i];
        } else if (arg == "--frames" && hasValue) {
            const std::string_view text = argv[++i];
            const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), opt.maxFrames);
            if (ec != std::errc{} || ptr != text.data() + text.size())
                return false;
        } else if (arg == "-v" || arg == "--verbose") {
            opt.verbose = true;
        } else {
            return false;
        }
    }
    return true;
}

// Client side of the connection (offline if never started).
class Connection {
public:
    ~Connection()
    {
        if (m_host)
            enet_host_destroy(m_host);
    }

    bool start(const std::string& hostName, std::uint16_t port, std::string playerName)
    {
        m_playerName = std::move(playerName);
        m_host = enet_host_create(nullptr, 1, tg::net::kChannelCount, 0, 0);
        if (!m_host)
            return false;
        ENetAddress address{};
        if (enet_address_set_host(&address, hostName.c_str()) != 0) {
            TG_ERROR("cannot resolve '{}'", hostName);
            return false;
        }
        address.port = port;
        m_peer = enet_host_connect(m_host, &address, tg::net::kChannelCount, 0);
        TG_INFO("connecting to {}:{}", hostName, port);
        return m_peer != nullptr;
    }

    void poll()
    {
        if (!m_host)
            return;
        ENetEvent ev;
        while (enet_host_service(m_host, &ev, 0) > 0) {
            switch (ev.type) {
            case ENET_EVENT_TYPE_CONNECT: {
                TG_INFO("connected, sending Hello");
                const auto bytes = tg::net::encode(tg::net::Hello{tg::net::kProtocolVersion, m_playerName});
                enet_peer_send(m_peer, tg::net::kChannelReliable,
                               enet_packet_create(bytes.data(), bytes.size(), ENET_PACKET_FLAG_RELIABLE));
                break;
            }
            case ENET_EVENT_TYPE_RECEIVE: {
                const std::span<const std::uint8_t> bytes(ev.packet->data, ev.packet->dataLength);
                if (const auto welcome = tg::net::decodeWelcome(bytes))
                    TG_INFO("welcomed as client {} (server ticks at {}/s)", welcome->clientId, welcome->tickRate);
                else
                    TG_WARN("unexpected packet ({} bytes)", bytes.size());
                enet_packet_destroy(ev.packet);
                break;
            }
            case ENET_EVENT_TYPE_DISCONNECT:
                TG_INFO("disconnected from server");
                m_peer = nullptr;
                break;
            default:
                break;
            }
        }
    }

    void disconnect()
    {
        if (m_peer) {
            enet_peer_disconnect_now(m_peer, 0);
            m_peer = nullptr;
        }
    }

private:
    ENetHost* m_host = nullptr;
    ENetPeer* m_peer = nullptr;
    std::string m_playerName;
};

} // namespace

int main(int argc, char** argv)
{
    Options opt;
    if (!parseOptions(argc, argv, opt)) {
        std::fputs("usage: client [--connect host[:port]] [--name NAME] [--frames N] [-v]\n", stderr);
        return 2;
    }
    tg::log::init("client", opt.verbose);
    TG_INFO("{} client {} ({})", tg::kGameName, tg::kVersionString, tg::sim::buildInfo());

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        TG_ERROR("SDL_Init failed: {}", SDL_GetError());
        return 1;
    }

    SDL_Window* window = SDL_CreateWindow(tg::kGameName, 1280, 720, SDL_WINDOW_RESIZABLE);
    if (!window) {
        TG_ERROR("SDL_CreateWindow failed: {}", SDL_GetError());
        SDL_Quit();
        return 1;
    }

#ifdef TG_DEBUG_BUILD
    constexpr bool kGpuDebug = true;
#else
    constexpr bool kGpuDebug = false;
#endif
    SDL_GPUDevice* gpu = SDL_CreateGPUDevice(
        SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL | SDL_GPU_SHADERFORMAT_MSL, kGpuDebug, nullptr);
    if (!gpu || !SDL_ClaimWindowForGPUDevice(gpu, window)) {
        TG_ERROR("SDL_GPU setup failed: {}", SDL_GetError());
        if (gpu)
            SDL_DestroyGPUDevice(gpu);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    TG_INFO("GPU backend: {}", SDL_GetGPUDeviceDriver(gpu));

    tg::net::EnetLibrary enet;
    Connection connection;
    if (!opt.connectHost.empty() && (!enet.ok() || !connection.start(opt.connectHost, opt.port, opt.playerName))) {
        TG_ERROR("could not start connection");
    }

    std::uint64_t frames = 0;
    bool running = true;
    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT)
                running = false;
            if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE)
                running = false;
        }
        connection.poll();

        SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu);
        if (!cmd) {
            TG_ERROR("SDL_AcquireGPUCommandBuffer failed: {}", SDL_GetError());
            break;
        }
        SDL_GPUTexture* swapchain = nullptr;
        if (SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, &swapchain, nullptr, nullptr) && swapchain) {
            const float pulse = 0.5f + 0.5f * static_cast<float>(SDL_sin(tg::monotonicSeconds()));
            SDL_GPUColorTargetInfo target{};
            target.texture = swapchain;
            target.clear_color = SDL_FColor{0.08f, 0.10f + 0.05f * pulse, 0.14f, 1.0f};
            target.load_op = SDL_GPU_LOADOP_CLEAR;
            target.store_op = SDL_GPU_STOREOP_STORE;
            SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &target, 1, nullptr);
            SDL_EndGPURenderPass(pass);
        }
        SDL_SubmitGPUCommandBuffer(cmd);

        if (opt.maxFrames != 0 && ++frames >= opt.maxFrames)
            running = false;
    }

    connection.disconnect();
    SDL_ReleaseWindowFromGPUDevice(gpu, window);
    SDL_DestroyGPUDevice(gpu);
    SDL_DestroyWindow(window);
    SDL_Quit();
    TG_INFO("bye");
    return 0;
}
