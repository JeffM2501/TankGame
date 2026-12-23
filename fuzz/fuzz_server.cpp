// A game server's whole packet handling: one connection says Hello, then
// sends whatever the input holds (packets as [length byte][bytes]), with
// ticks between, through the RoomManager and its rooms.

#include "FuzzCommon.h"

#include "game/Protocol.h"
#include "game/RoomManager.h"
#include "net/Messages.h"
#include "net/Net.h"

#include <memory>

using namespace tg;

namespace {

game::RoomManager& rooms()
{
    static std::unique_ptr<game::RoomManager> manager = [] {
        auto m = std::make_unique<game::RoomManager>(fuzz::defs(), *findDataDir());
        game::ServerConfig config;
        game::RoomSpec ffa;
        ffa.name = "Free for all";
        ffa.mode = sim::GameMode::FreeForAll;
        ffa.bots = 1;
        config.rooms = {ffa};
        std::string error;
        if (!m->configure(config, &error)) {
            std::fprintf(stderr, "fuzz: rooms: %s\n", error.c_str());
            std::abort();
        }
        return m;
    }();
    return *manager;
}

} // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    fuzz::quiet();
    (void)rooms();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    static std::uint32_t nextClient = 1;
    auto& manager = rooms();
    const std::uint32_t client = nextClient++;
    manager.onConnect(client);
    net::Hello hello;
    hello.protocolVersion = net::kProtocolVersion;
    hello.playerName = "Fuzz";
    hello.loadout = game::toWire(fuzz::defs().defaultLoadout("medium"));
    hello.room = (size > 0 && (data[0] & 1)) ? "Free for all" : "";
    manager.onPacket(client, net::encode(hello));
    for (std::size_t i = 0; i < size;) {
        const std::size_t length = std::min<std::size_t>(data[i], size - i - 1);
        manager.onPacket(client, std::span(data + i + 1, length));
        i += 1 + length;
        if (length % 4 == 0)
            manager.tick();
    }
    manager.tick();
    manager.onDisconnect(client);
    (void)manager.takeOutgoing();
    (void)manager.takeResults();
    (void)manager.takeReports();
    return 0;
}
