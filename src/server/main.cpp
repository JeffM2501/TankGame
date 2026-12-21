// Dedicated server: accepts connections, does the Hello/Welcome handshake and
// steps the simulation for the loaded map at a fixed rate. Players join the
// simulation in Phase 2.

#include "core/FixedTimestep.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/Version.h"
#include "net/Messages.h"
#include "net/Net.h"
#include "sim/SimConfig.h"
#include "sim/World.h"

#include <enet/enet.h>

#include <atomic>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace {

std::atomic<bool> g_quit{false};

void onSignal(int)
{
    g_quit = true;
}

struct Options {
    std::uint16_t port = tg::net::kDefaultPort;
    std::uint64_t maxTicks = 0; // 0 = run until Ctrl+C
    std::string map = "proving_ground";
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
        if (arg == "--port" && hasValue) {
            if (!parseNumber(argv[++i], opt.port))
                return false;
        } else if (arg == "--ticks" && hasValue) {
            if (!parseNumber(argv[++i], opt.maxTicks))
                return false;
        } else if (arg == "--map" && hasValue) {
            opt.map = argv[++i];
        } else if (arg == "-v" || arg == "--verbose") {
            opt.verbose = true;
        } else {
            return false;
        }
    }
    return true;
}

void sendPacket(ENetPeer* peer, const std::vector<std::uint8_t>& bytes, std::uint8_t channel)
{
    ENetPacket* packet = enet_packet_create(bytes.data(), bytes.size(),
                                            channel == tg::net::kChannelReliable ? ENET_PACKET_FLAG_RELIABLE : 0);
    enet_peer_send(peer, channel, packet);
}

class Server {
public:
    explicit Server(ENetHost* host) : m_host(host) {}

    void handle(const ENetEvent& ev)
    {
        switch (ev.type) {
        case ENET_EVENT_TYPE_CONNECT:
            TG_INFO("peer {} connected", peerName(ev.peer));
            break;
        case ENET_EVENT_TYPE_RECEIVE:
            onReceive(ev.peer, std::span<const std::uint8_t>(ev.packet->data, ev.packet->dataLength));
            enet_packet_destroy(ev.packet);
            break;
        case ENET_EVENT_TYPE_DISCONNECT:
            TG_INFO("peer {} disconnected", peerName(ev.peer));
            ev.peer->data = nullptr;
            break;
        default:
            break;
        }
    }

private:
    void onReceive(ENetPeer* peer, std::span<const std::uint8_t> bytes)
    {
        const auto type = tg::net::peekType(bytes);
        if (type == tg::net::MessageType::Hello) {
            const auto hello = tg::net::decodeHello(bytes);
            if (!hello) {
                TG_WARN("peer {}: malformed Hello, disconnecting", peerName(peer));
                enet_peer_disconnect(peer, 0);
                return;
            }
            if (hello->protocolVersion != tg::net::kProtocolVersion) {
                TG_WARN("peer {}: protocol {} != {}, disconnecting", peerName(peer), hello->protocolVersion,
                        tg::net::kProtocolVersion);
                enet_peer_disconnect(peer, 0);
                return;
            }
            const std::uint32_t id = ++m_nextClientId;
            TG_INFO("peer {} is '{}', assigned client id {}", peerName(peer), hello->playerName, id);
            sendPacket(peer, tg::net::encode(tg::net::Welcome{id, static_cast<std::uint16_t>(tg::sim::kTickRate)}),
                       tg::net::kChannelReliable);
            return;
        }
        TG_WARN("peer {}: unexpected message type {}", peerName(peer), bytes.empty() ? -1 : int(bytes[0]));
    }

    static std::string peerName(const ENetPeer* peer)
    {
        char ip[64] = {};
        enet_address_get_host_ip(&peer->address, ip, sizeof(ip));
        return std::string(ip) + ":" + std::to_string(peer->address.port);
    }

    ENetHost* m_host;
    std::uint32_t m_nextClientId = 0;
};

} // namespace

int main(int argc, char** argv)
{
    Options opt;
    if (!parseOptions(argc, argv, opt)) {
        std::fputs("usage: server [--port N] [--map NAME|FILE] [--ticks N] [-v]\n", stderr);
        return 2;
    }
    tg::log::init("server", opt.verbose);
    TG_INFO("{} server {} ({})", tg::kGameName, tg::kVersionString, tg::sim::buildInfo());

    const auto dataDir = tg::findDataDir();
    if (!dataDir) {
        TG_ERROR("data/ directory not found (set TANKGAME_DATA)");
        return 1;
    }
    std::string error;
    const auto defs = tg::sim::loadDefs(*dataDir, &error);
    std::filesystem::path mapPath = opt.map;
    if (!mapPath.has_extension())
        mapPath = *dataDir / "maps" / (opt.map + ".json");
    const auto map = defs ? tg::sim::loadMapFile(mapPath, &error) : std::nullopt;
    if (!map) {
        TG_ERROR("{}", error);
        return 1;
    }
    auto world = std::make_unique<tg::sim::World>(*defs, *map);
    TG_INFO("map '{}' by {} ({}): {} solids, {} targets, {} spawns", map->name, map->author, map->license,
            world->solids().size(), world->targets().size(), world->spawnPoints().size());

    tg::net::EnetLibrary enet;
    if (!enet.ok()) {
        TG_ERROR("failed to initialize ENet");
        return 1;
    }

    ENetAddress address{};
    address.host = ENET_HOST_ANY;
    address.port = opt.port;
    ENetHost* host = enet_host_create(&address, tg::sim::kMaxPlayersPerRoom, tg::net::kChannelCount, 0, 0);
    if (!host) {
        TG_ERROR("failed to listen on UDP port {}", opt.port);
        return 1;
    }
    TG_INFO("listening on UDP port {} at {} ticks/s", opt.port, tg::sim::kTickRate);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    Server server(host);
    tg::FixedTimestep clock(tg::sim::kTickRate);
    double last = tg::monotonicSeconds();
    int exitCode = 0;

    while (!g_quit) {
        // Sleep in the network wait until the next tick is due.
        const auto waitMs = static_cast<enet_uint32>(clock.timeUntilNextTick() * 1000.0);
        ENetEvent ev;
        int got = enet_host_service(host, &ev, waitMs);
        while (got > 0) {
            server.handle(ev);
            got = enet_host_service(host, &ev, 0);
        }
        if (got < 0) {
            TG_ERROR("network error");
            exitCode = 1;
            break;
        }

        const double now = tg::monotonicSeconds();
        const int ticks = clock.advance(now - last);
        last = now;
        for (int i = 0; i < ticks; ++i)
            world->step(static_cast<float>(clock.stepSeconds()));
        if (opt.maxTicks != 0 && clock.tickCount() >= opt.maxTicks)
            break;
    }

    TG_INFO("shutting down after {} ticks", clock.tickCount());
    for (std::size_t i = 0; i < host->peerCount; ++i)
        if (host->peers[i].state == ENET_PEER_STATE_CONNECTED)
            enet_peer_disconnect_now(&host->peers[i], 0);
    enet_host_destroy(host);
    return exitCode;
}
