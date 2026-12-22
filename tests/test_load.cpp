// Load measurements: a full 32-player room (Phase 5 hardening). Skipped by
// default because it is slow in Debug and its timings depend on the machine.
// Run it in Release:
//   bin\windows-Release\tests.exe --test-case="*32 players*" --no-skip

#include "core/Json.h"
#include "core/Paths.h"
#include "game/ClientSession.h"
#include "game/Protocol.h"
#include "game/ServerRoom.h"
#include "game/Snapshot.h"
#include "net/Messages.h"
#include "net/Net.h"
#include "sim/Visibility.h"
#include "sim/MapBinary.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

using namespace tg;
using namespace tg::game;
using namespace tg::sim;

namespace {

constexpr float kDt = 1.0f / 60.0f;
using Clock = std::chrono::steady_clock;

double ms(Clock::duration d)
{
    return std::chrono::duration<double, std::milli>(d).count();
}

double percentile(std::vector<double> v, double p)
{
    if (v.empty())
        return 0.0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, static_cast<std::size_t>(p * static_cast<double>(v.size())))];
}

void runLoad(const std::string& mapName)
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    std::string error;
    static const Defs defs = [&] {
        auto loaded = loadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    const auto compiled = compileMapFile(*dir / "maps" / (mapName + ".json"), &error);
    REQUIRE_MESSAGE(compiled, error);
    const Map* map = &compiled->map;

    RoomConfig config;
    config.mapName = mapName;
    config.mode = GameMode::CaptureTheFlag;
    ServerRoom room(defs, *map, config);

    // Half the room are bots (who play the objective and fight), half are
    // network clients that wander and shoot, so every snapshot and radar
    // message a real client would get is built, encoded and decoded.
    constexpr int kClients = 16;
    constexpr int kBots = 32 - kClients;
    for (int i = 0; i < kBots; ++i)
        REQUIRE(room.addBot("medium") != 0);
    std::vector<std::unique_ptr<ClientSession>> clients;
    for (int i = 0; i < kClients; ++i) {
        net::Hello hello;
        hello.protocolVersion = net::kProtocolVersion;
        hello.playerName = "load" + std::to_string(i);
        hello.loadout = {"medium", "blaster", "", {}, ""};
        clients.push_back(std::make_unique<ClientSession>(defs, hello));
        room.onConnect(static_cast<std::uint32_t>(i + 1));
        room.onPacket(static_cast<std::uint32_t>(i + 1), clients.back()->helloPacket());
    }

    constexpr int kWarmup = 60 * 5;
    constexpr int kTicks = 60 * 60;
    std::vector<double> tickMs;
    std::vector<double> visMs;
    std::map<std::uint32_t, std::size_t> bytesPerClient, packetsPerClient;
    std::size_t snapshotBytes = 0, radarBytes = 0, otherBytes = 0;
    std::size_t snapshotCount = 0, radarCount = 0;
    std::size_t biggestDelta = 0, biggestFull = 0;
    Visibility probe; // timed on its own: the line-of-sight cost

    for (int now = 0; now < kWarmup + kTicks; ++now) {
        for (int i = 0; i < kClients; ++i) {
            ClientSession& c = *clients[static_cast<std::size_t>(i)];
            if (c.state() == ClientSession::State::Welcomed)
                room.onPacket(static_cast<std::uint32_t>(i + 1), c.start(*map));
            if (c.state() == ClientSession::State::Playing) {
                const float t = static_cast<float>(now) * kDt + static_cast<float>(i) * 1.7f;
                TankInput input;
                input.forward = std::sin(t * 0.31f) > -0.3f ? 1.0f : -1.0f;
                input.turn = std::sin(t * 0.73f);
                input.aimYaw = t * 0.9f;
                input.fire = std::sin(t * 1.3f) > 0.4f;
                room.onPacket(static_cast<std::uint32_t>(i + 1), c.tick(input));
            }
        }

        const auto start = Clock::now();
        room.tick();
        auto packets = room.takeOutgoing();
        const auto end = Clock::now();
        const bool measuring = now >= kWarmup;
        if (measuring) {
            tickMs.push_back(ms(end - start));
            if (now % game::kSnapshotInterval == 0) {
                const auto v0 = Clock::now();
                probe.update(room.world(), {}, kDt * static_cast<float>(game::kSnapshotInterval));
                visMs.push_back(ms(Clock::now() - v0));
            }
        }

        for (auto& packet : packets) {
            if (measuring) {
                bytesPerClient[packet.clientId] += packet.bytes.size();
                ++packetsPerClient[packet.clientId];
                if (const auto header = peekSnapshotHeader(packet.bytes)) {
                    snapshotBytes += packet.bytes.size();
                    ++snapshotCount;
                    std::size_t& biggest = header->baselineTick ? biggestDelta : biggestFull;
                    biggest = std::max(biggest, packet.bytes.size());
                } else if (net::decodeRadarUpdate(packet.bytes)) {
                    radarBytes += packet.bytes.size();
                    ++radarCount;
                } else {
                    otherBytes += packet.bytes.size();
                }
            }
            clients[packet.clientId - 1]->onPacket(packet.bytes);
        }
        for (auto& c : clients)
            c->advanceTime(kDt);
    }

    REQUIRE(room.world().tanks().size() == 32);
    REQUIRE(bytesPerClient.size() == kClients);
    const double seconds = kTicks * kDt;
    std::size_t total = 0, worst = 0, packets = 0;
    for (const auto& [id, bytes] : bytesPerClient) {
        total += bytes;
        worst = std::max(worst, bytes);
        packets += packetsPerClient[id];
    }
    const double avgKBs = static_cast<double>(total) / kClients / seconds / 1024.0;
    const double worstKBs = static_cast<double>(worst) / seconds / 1024.0;
    // UDP/IPv4 (28 bytes) plus an ENet command header (about 12) per packet.
    const double overheadKBs = static_cast<double>(packets) * 40.0 / kClients / seconds / 1024.0;

    MESSAGE(mapName, ": 32 tanks (", kClients, " clients, ", kBots, " bots), ", seconds, " s measured");
    MESSAGE("server tick: mean ", std::accumulate(tickMs.begin(), tickMs.end(), 0.0) / tickMs.size(),
            " ms, p99 ", percentile(tickMs, 0.99), " ms, max ", percentile(tickMs, 1.0), " ms (budget 16.7)");
    MESSAGE("visibility update: mean ", std::accumulate(visMs.begin(), visMs.end(), 0.0) / visMs.size(),
            " ms, max ", percentile(visMs, 1.0), " ms, every ", game::kSnapshotInterval, " ticks");
    MESSAGE("downstream per client: mean ", avgKBs, " KB/s, worst ", worstKBs, " KB/s payload, +", overheadKBs,
            " KB/s headers");
    MESSAGE("snapshots: ", snapshotCount, " averaging ", snapshotBytes / std::max<std::size_t>(snapshotCount, 1),
            " bytes, biggest delta ", biggestDelta, ", biggest full ", biggestFull, "; radar: ", radarCount, " averaging ",
            radarBytes / std::max<std::size_t>(radarCount, 1), " bytes; other ", otherBytes, " bytes");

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
    SUBCASE("Twin Bases") { runLoad("twin_bases"); }
    SUBCASE("Gatehouse") { runLoad("gatehouse"); }
}
