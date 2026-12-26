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

namespace
{

game::RoomManager& Rooms()
{
    static std::unique_ptr<game::RoomManager> manager = []
    {
        auto m = std::make_unique<game::RoomManager>(fuzz::GetDefs(), *FindDataDir());
        game::ServerConfig config;
        game::RoomSpec ffa;
        ffa.name = "Free for all";
        ffa.mode = sim::GameMode::FREE_FOR_ALL;
        ffa.bots = 1;
        config.rooms = {ffa};
        config.playerRooms.maps = {"proving_ground"};
        config.playerRooms.closeAfter = 0.1f; // so the next inputs can open more
        std::string error;
        if (!m->Configure(config, &error))
        {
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
    fuzz::Quiet();
    (void)Rooms();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    static std::uint32_t nextClient = 1;
    auto& manager = Rooms();
    const std::uint32_t client = nextClient++;
    manager.OnConnect(client);
    net::Hello hello;
    hello.protocolVersion = net::PROTOCOL_VERSION;
    hello.playerName = "Fuzz";
    hello.loadout = game::ToWire(fuzz::GetDefs().DefaultLoadout("medium"));
    hello.room = (size > 0 && (data[0] & 1)) ? "Free for all" : "";
    manager.OnPacket(client, net::Encode(hello));
    // Building a room takes a tenth of a second: only some inputs may.
    const bool mayOpen = size > 0 && (data[0] & 0x1e) == 0;
    for (std::size_t i = 0; i < size;)
    {
        const std::size_t length = std::min<std::size_t>(data[i], size - i - 1);
        const std::span packet(data + i + 1, length);
        if (mayOpen || net::PeekType(packet) != net::MessageType::CREATE_ROOM)
        {
            manager.OnPacket(client, packet);
        }
        i += 1 + length;
        if (length % 4 == 0)
        {
            manager.Tick();
        }
    }
    manager.FinishBuilds(); // rooms the client asked for open too
    manager.Tick();
    // What players chose goes to the account service as JSON: it must be
    // valid UTF-8 (dump() throws if not).
    for (const auto& room : manager.GetRoomList(client).rooms)
    {
        (void)nlohmann::json(room.name).dump();
    }
    (void)nlohmann::json(manager.NameOf(client)).dump();
    manager.OnDisconnect(client);
    for (int i = 0; i < 8; ++i)
    {
        manager.Tick();
    }
    (void)manager.TakeOutgoing();
    for (const auto& result : manager.TakeResults())
    {
        (void)game::MatchReportJson(result, {}, 0);
    }
    for (const auto& report : manager.TakeReports())
    {
        (void)game::PlayerReportJson(report);
    }
    return 0;
}
