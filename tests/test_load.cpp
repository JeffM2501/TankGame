// Load measurements: a full 32-player room (Phase 5 hardening). Skipped by
// default because it is slow in Debug and its timings depend on the machine.
// Run it in Release:
//   bin\windows-Release\tests.exe --test-case="*32 players*" --no-skip

#include "core/Json.h"
#include "core/Paths.h"
#include "core/WorkerPool.h"
#include "game/ClientSession.h"
#include "game/Protocol.h"
#include "game/RoomManager.h"
#include "game/ServerRoom.h"
#include "game/Snapshot.h"
#include "net/Messages.h"
#include "net/Net.h"
#include "net/Secure.h"
#include "sim/Visibility.h"
#include "sim/MapBinary.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

using namespace tg;
using namespace tg::game;
using namespace tg::sim;

namespace
{

constexpr float DT = 1.0f / 60.0f;
using Clock = std::chrono::steady_clock;

double Ms(Clock::duration d)
{
    return std::chrono::duration<double, std::milli>(d).count();
}

double Percentile(std::vector<double> v, double p)
{
    if (v.empty())
    {
        return 0.0;
    }
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, static_cast<std::size_t>(p * static_cast<double>(v.size())))];
}

void RunLoad(const std::string& mapName)
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    std::string error;
    static const Defs defs = [&]
    {
        auto loaded = LoadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    const auto compiled = CompileMapFile(*dir / "maps" / (mapName + ".json"), &error);
    REQUIRE_MESSAGE(compiled, error);
    const Map* map = &compiled->map;

    RoomConfig config;
    config.mapName = mapName;
    config.mode = GameMode::CAPTURE_THE_FLAG;
    ServerRoom room(defs, *map, config);

    // Half the room are bots (who play the objective and fight), half are
    // network clients that wander and shoot, so every snapshot and radar
    // message a real client would get is built, encoded and decoded.
    constexpr int CLIENTS = 16;
    constexpr int BOTS = 32 - CLIENTS;
    for (int i = 0; i < BOTS; ++i)
    {
        REQUIRE(room.AddBot("medium") != 0);
    }
    std::vector<std::unique_ptr<ClientSession>> clients;
    for (int i = 0; i < CLIENTS; ++i)
    {
        net::Hello hello;
        hello.protocolVersion = net::PROTOCOL_VERSION;
        hello.playerName = "load" + std::to_string(i);
        hello.loadout = {"medium", "blaster", "", {}, ""};
        clients.push_back(std::make_unique<ClientSession>(defs, hello));
        room.OnConnect(static_cast<std::uint32_t>(i + 1));
        room.OnPacket(static_cast<std::uint32_t>(i + 1), clients.back()->HelloPacket());
    }

    constexpr int WARMUP = 60 * 5;
    constexpr int TICKS = 60 * 60;
    std::vector<double> tickMs;
    std::vector<double> visMs;
    std::map<std::uint32_t, std::size_t> bytesPerClient, packetsPerClient;
    std::size_t snapshotBytes = 0, radarBytes = 0, otherBytes = 0;
    std::size_t snapshotCount = 0, radarCount = 0;
    std::size_t biggestDelta = 0, biggestFull = 0;
    Visibility probe; // timed on its own: the line-of-sight cost

    // Phase 9: what encryption adds. Each client's packets are sealed as the
    // server would seal them, and its inputs opened as the server would.
    std::vector<net::SecureChannel> serverEnds, clientEnds;
    for (int i = 0; i < CLIENTS; ++i)
    {
        std::array<std::uint8_t, 32> down{}, up{};
        down[0] = static_cast<std::uint8_t>(i);
        up[0] = static_cast<std::uint8_t>(i + 100);
        serverEnds.emplace_back(up, down);
        clientEnds.emplace_back(down, up);
    }
    double sealMs = 0.0, openMs = 0.0;
    std::size_t sealedPackets = 0;

    for (int now = 0; now < WARMUP + TICKS; ++now)
    {
        for (int i = 0; i < CLIENTS; ++i)
        {
            ClientSession& c = *clients[static_cast<std::size_t>(i)];
            if (c.GetState() == ClientSession::State::WELCOMED)
            {
                room.OnPacket(static_cast<std::uint32_t>(i + 1), c.Start(*map));
            }
            if (c.GetState() == ClientSession::State::PLAYING)
            {
                const float t = static_cast<float>(now) * DT + static_cast<float>(i) * 1.7f;
                TankInput input;
                input.forward = std::sin(t * 0.31f) > -0.3f ? 1.0f : -1.0f;
                input.turn = std::sin(t * 0.73f);
                input.aimYaw = t * 0.9f;
                input.fire = std::sin(t * 1.3f) > 0.4f;
                auto bytes = c.Tick(input);
                if (now >= WARMUP)
                {
                    const auto sealed = clientEnds[static_cast<std::size_t>(i)].Seal(net::CHANNEL_UNRELIABLE, bytes);
                    const auto o0 = Clock::now();
                    const auto opened = serverEnds[static_cast<std::size_t>(i)].Open(net::CHANNEL_UNRELIABLE, sealed);
                    openMs += Ms(Clock::now() - o0);
                    REQUIRE(opened);
                    bytes = *opened;
                }
                room.OnPacket(static_cast<std::uint32_t>(i + 1), bytes);
            }
        }

        const auto start = Clock::now();
        room.Tick();
        auto packets = room.TakeOutgoing();
        const auto end = Clock::now();
        const bool measuring = now >= WARMUP;
        if (measuring)
        {
            tickMs.push_back(Ms(end - start));
            if (now % game::SNAPSHOT_INTERVAL == 0)
            {
                const auto v0 = Clock::now();
                probe.Update(room.GetWorld(), {}, DT * static_cast<float>(game::SNAPSHOT_INTERVAL));
                visMs.push_back(Ms(Clock::now() - v0));
            }
        }

        for (auto& packet : packets)
        {
            if (measuring)
            {
                const auto s0 = Clock::now();
                const auto sealed = serverEnds[packet.clientId - 1].Seal(net::CHANNEL_UNRELIABLE, packet.bytes);
                sealMs += Ms(Clock::now() - s0);
                ++sealedPackets;
                CHECK(sealed.size() == packet.bytes.size() + net::SEAL_OVERHEAD);
                bytesPerClient[packet.clientId] += packet.bytes.size();
                ++packetsPerClient[packet.clientId];
                if (const auto header = PeekSnapshotHeader(packet.bytes))
                {
                    snapshotBytes += packet.bytes.size();
                    ++snapshotCount;
                    std::size_t& biggest = header->baselineTick ? biggestDelta : biggestFull;
                    biggest = std::max(biggest, packet.bytes.size());
                }
                else if (net::DecodeRadarUpdate(packet.bytes))
                {
                    radarBytes += packet.bytes.size();
                    ++radarCount;
                }
                else
                {
                    otherBytes += packet.bytes.size();
                }
            }
            clients[packet.clientId - 1]->OnPacket(packet.bytes);
        }
        for (auto& c : clients)
        {
            c->AdvanceTime(DT);
        }
    }

    REQUIRE(room.GetWorld().Tanks().size() == 32);
    REQUIRE(bytesPerClient.size() == CLIENTS);
    const double seconds = TICKS * DT;
    std::size_t total = 0, worst = 0, packets = 0;
    for (const auto& [id, bytes] : bytesPerClient)
    {
        total += bytes;
        worst = std::max(worst, bytes);
        packets += packetsPerClient[id];
    }
    const double avgKBs = static_cast<double>(total) / CLIENTS / seconds / 1024.0;
    const double worstKBs = static_cast<double>(worst) / seconds / 1024.0;
    // UDP/IPv4 (28 bytes) plus an ENet command header (about 12) per packet.
    const double overheadKBs = static_cast<double>(packets) * 40.0 / CLIENTS / seconds / 1024.0;

    MESSAGE(mapName, ": 32 tanks (", CLIENTS, " clients, ", BOTS, " bots), ", seconds, " s measured");
    MESSAGE("server tick: mean ", std::accumulate(tickMs.begin(), tickMs.end(), 0.0) / tickMs.size(), " ms, p99 ",
            Percentile(tickMs, 0.99), " ms, max ", Percentile(tickMs, 1.0), " ms (budget 16.7)");
    MESSAGE("visibility update: mean ", std::accumulate(visMs.begin(), visMs.end(), 0.0) / visMs.size(), " ms, max ",
            Percentile(visMs, 1.0), " ms, every ", game::SNAPSHOT_INTERVAL, " ticks");
    MESSAGE("downstream per client: mean ", avgKBs, " KB/s, worst ", worstKBs, " KB/s payload, +", overheadKBs,
            " KB/s headers");
    MESSAGE("snapshots: ", snapshotCount, " averaging ", snapshotBytes / std::max<std::size_t>(snapshotCount, 1),
            " bytes, biggest delta ", biggestDelta, ", biggest full ", biggestFull, "; radar: ", radarCount,
            " averaging ", radarBytes / std::max<std::size_t>(radarCount, 1), " bytes; other ", otherBytes, " bytes");
    const double ticks = static_cast<double>(TICKS);
    MESSAGE("encryption: sealing ", sealMs / ticks, " ms and opening inputs ", openMs / ticks, " ms a tick (",
            100.0 * (sealMs + openMs) / ticks / 16.7, "% of the budget); +",
            static_cast<double>(sealedPackets) * net::SEAL_OVERHEAD / CLIENTS / seconds / 1024.0,
            " KB/s per client downstream");

    // Ceilings with headroom over what was measured when this was written
    // (about 20 KB/s a client; delta snapshots about 600 bytes on average).
    // Timings are only reported: they depend on the machine.
    CHECK(worstKBs < 30.0);
    CHECK(biggestDelta < 2400);
}

} // namespace

// Twin Bases has the most props; Gatehouse has movers and triggers.
TEST_CASE("Load: a 32 players capture-the-flag room" * doctest::skip())
{
    SUBCASE("Twin Bases")
    {
        RunLoad("twin_bases");
    }
    SUBCASE("Gatehouse")
    {
        RunLoad("gatehouse");
    }
}

#ifdef NDEBUG
constexpr bool DEBUG_BUILD = false;
#else
constexpr bool DEBUG_BUILD = true;
#endif

// Phase 11 milestone 6: the server's budget, a 60 Hz tick (16.7 ms), with a
// full room of 32 bots fighting. Checked in Release builds only: Debug runs
// several times slower and says nothing about what ships.
TEST_CASE("Performance: the server's tick with 32 bots stays within budget" * doctest::skip(DEBUG_BUILD))
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    std::string error;
    const auto defs = LoadDefs(*dir, &error);
    REQUIRE_MESSAGE(defs, error);
    const auto compiled = CompileMapFile(*dir / "maps" / "gatehouse.json", &error);
    REQUIRE_MESSAGE(compiled, error);
    RoomConfig config;
    config.mapName = "gatehouse";
    config.mode = GameMode::TEAM_DEATHMATCH;
    ServerRoom room(*defs, compiled->map, config);
    std::vector<std::string> builds;
    for (const auto& [name, preset] : defs->presets)
    {
        builds.push_back(name);
    }
    for (const auto& [id, chassis] : defs->chassis)
    {
        builds.push_back(id);
    }
    REQUIRE_FALSE(builds.empty());
    for (int i = 0; i < 32; ++i)
    {
        REQUIRE(room.AddBot(builds[static_cast<std::size_t>(i) % builds.size()]) != 0);
    }

    constexpr int WARMUP = 60 * 3;
    constexpr int TICKS = 60 * 30;
    std::vector<double> tickMs;
    for (int now = 0; now < WARMUP + TICKS; ++now)
    {
        const auto start = Clock::now();
        room.Tick();
        room.TakeOutgoing();
        const auto end = Clock::now();
        if (now >= WARMUP)
        {
            tickMs.push_back(Ms(end - start));
        }
    }
    REQUIRE(room.GetWorld().Tanks().size() == 32);
    const double mean = std::accumulate(tickMs.begin(), tickMs.end(), 0.0) / static_cast<double>(tickMs.size());
    const double p99 = Percentile(tickMs, 0.99);
    MESSAGE("32 bots on Gatehouse: tick mean ", mean, " ms, p99 ", p99, " ms, max ", Percentile(tickMs, 1.0),
            " ms (budget 16.7)");
    CHECK(p99 < 1000.0 / 60.0);        // 99 ticks in 100 inside the budget
    CHECK(mean < 1000.0 / 60.0 / 2.0); // and room to spare on average
}

namespace
{

struct ParallelResult
{
    double meanMs = 0, p99Ms = 0, maxMs = 0; // the whole tick (every room)
    double worstRoomP99Ms = 0;               // the slowest room's own p99
};

// 4 rooms of 16 (8 bots, 8 network clients each) on a RoomManager with the
// given workers; the clients play as in the 32-player test.
ParallelResult RunParallel(std::size_t workers)
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    std::string error;
    static const Defs defs = [&]
    {
        auto loaded = LoadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    game::ServerConfig config;
    const std::pair<const char*, GameMode> rooms[] = {{"twin_bases", GameMode::CAPTURE_THE_FLAG},
                                                      {"gatehouse", GameMode::TEAM_DEATHMATCH},
                                                      {"proving_ground", GameMode::FREE_FOR_ALL},
                                                      {"gatehouse", GameMode::CAPTURE_THE_FLAG}};
    for (std::size_t i = 0; i < 4; ++i)
    {
        game::RoomSpec spec;
        spec.name = "Room " + std::to_string(i + 1);
        spec.map = rooms[i].first;
        spec.mode = rooms[i].second;
        spec.bots = 8;
        spec.botLoadout = "medium";
        config.rooms.push_back(spec);
    }
    game::RoomManager manager(defs, *dir, workers);
    REQUIRE_MESSAGE(manager.Configure(config, &error), error);

    constexpr int PER_ROOM = 8;
    std::vector<std::unique_ptr<ClientSession>> clients;
    for (int r = 0; r < 4; ++r)
    {
        for (int i = 0; i < PER_ROOM; ++i)
        {
            net::Hello hello;
            hello.protocolVersion = net::PROTOCOL_VERSION;
            hello.playerName = std::format("load{}-{}", r + 1, i);
            hello.loadout = {"medium", "blaster", "", {}, ""};
            hello.room = "Room " + std::to_string(r + 1);
            clients.push_back(std::make_unique<ClientSession>(defs, hello));
            const auto id = static_cast<std::uint32_t>(clients.size());
            manager.OnConnect(id);
            manager.OnPacket(id, clients.back()->HelloPacket());
        }
    }

    constexpr int WARMUP = 60 * 3;
    constexpr int TICKS = 60 * 30;
    std::vector<double> tickMs;
    std::vector<std::vector<double>> roomMs(manager.RoomCount());
    for (int now = 0; now < WARMUP + TICKS; ++now)
    {
        for (std::size_t i = 0; i < clients.size(); ++i)
        {
            ClientSession& c = *clients[i];
            const auto id = static_cast<std::uint32_t>(i + 1);
            if (c.GetState() == ClientSession::State::WELCOMED)
            {
                manager.OnPacket(id, c.Start(manager.RoomOf(id)->GetMap()));
            }
            if (c.GetState() == ClientSession::State::PLAYING)
            {
                const float t = static_cast<float>(now) * DT + static_cast<float>(i) * 1.7f;
                TankInput input;
                input.forward = std::sin(t * 0.31f) > -0.3f ? 1.0f : -1.0f;
                input.turn = std::sin(t * 0.73f);
                input.aimYaw = t * 0.9f;
                input.fire = std::sin(t * 1.3f) > 0.4f;
                manager.OnPacket(id, c.Tick(input));
            }
        }
        const auto start = Clock::now();
        manager.Tick();
        auto packets = manager.TakeOutgoing();
        const auto end = Clock::now();
        if (now >= WARMUP)
        {
            tickMs.push_back(Ms(end - start));
            for (std::size_t r = 0; r < manager.RoomCount(); ++r)
            {
                roomMs[r].push_back(manager.GetRoom(r).LastTickSeconds() * 1000.0);
            }
        }
        for (auto& packet : packets)
        {
            clients[packet.clientId - 1]->OnPacket(packet.bytes);
        }
        for (auto& c : clients)
        {
            c->AdvanceTime(DT);
        }
    }
    for (std::size_t r = 1; r < manager.RoomCount(); ++r)
    {
        REQUIRE(manager.GetRoom(r).GetRoom().GetWorld().Tanks().size() == 16);
    }

    ParallelResult result;
    result.meanMs = std::accumulate(tickMs.begin(), tickMs.end(), 0.0) / static_cast<double>(tickMs.size());
    result.p99Ms = Percentile(tickMs, 0.99);
    result.maxMs = Percentile(tickMs, 1.0);
    for (const auto& v : roomMs)
    {
        result.worstRoomP99Ms = std::max(result.worstRoomP99Ms, Percentile(v, 0.99));
    }
    return result;
}

} // namespace

// Phase 8: rooms tick in parallel. Skipped by default (slow in Debug, timings
// depend on the machine); run it in Release:
//   bin\windows-Release\tests.exe --test-case="*4 rooms*" --no-skip
TEST_CASE("Load: 4 rooms of 16 players, in turn and in parallel" * doctest::skip())
{
    const ParallelResult serial = RunParallel(0);
    const std::size_t workers = std::max<std::size_t>(WorkerPool::DefaultThreads(), 1);
    const ParallelResult parallel = RunParallel(workers);
    MESSAGE("4 rooms of 16 (8 clients, 8 bots each), 30 s measured, lobby included");
    MESSAGE("in turn:          tick mean ", serial.meanMs, " ms, p99 ", serial.p99Ms, " ms, max ", serial.maxMs,
            " ms; slowest room p99 ", serial.worstRoomP99Ms, " ms");
    MESSAGE("on ", workers, " worker(s): tick mean ", parallel.meanMs, " ms, p99 ", parallel.p99Ms, " ms, max ",
            parallel.maxMs, " ms; slowest room p99 ", parallel.worstRoomP99Ms, " ms (budget 16.7)");
    // Every room keeps up: the whole tick, all rooms together, fits the budget.
    CHECK(parallel.p99Ms < 16.7);
}
