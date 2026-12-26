// A game server's whole packet handling: one connection says Hello, then
// sends whatever the input holds (packets as [length byte][bytes]), with
// ticks between, through the RoomManager and its rooms.

#include "FuzzCommon.h"

#include "game/Protocol.h"
#include "game/RoomManager.h"
#include "net/Messages.h"
#include "net/Net.h"

#include <nlohmann/json.hpp>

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
        config.playerRooms.maps = {"proving_ground"};
        config.playerRooms.closeAfter = 0.1f; // so the next inputs can open more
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
    // Building a room takes a tenth of a second: only some inputs may.
    const bool mayOpen = size > 0 && (data[0] & 0x1e) == 0;
    for (std::size_t i = 0; i < size;) {
        const std::size_t length = std::min<std::size_t>(data[i], size - i - 1);
        const std::span packet(data + i + 1, length);
        if (mayOpen || net::peekType(packet) != net::MessageType::CreateRoom)
            manager.onPacket(client, packet);
        i += 1 + length;
        if (length % 4 == 0)
            manager.tick();
    }
    manager.finishBuilds(); // rooms the client asked for open too
    manager.tick();
    // What players chose goes to the account service as JSON: it must be
    // valid UTF-8 (dump() throws if not).
    for (const auto& room : manager.roomList(client).rooms)
        (void)nlohmann::json(room.name).dump();
    (void)nlohmann::json(manager.nameOf(client)).dump();
    manager.onDisconnect(client);
    for (int i = 0; i < 8; ++i)
        manager.tick();
    (void)manager.takeOutgoing();
    for (const auto& result : manager.takeResults())
        (void)game::matchReportJson(result, {}, 0);
    for (const auto& report : manager.takeReports())
        (void)game::playerReportJson(report);
    return 0;
}
