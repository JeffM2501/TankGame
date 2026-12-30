// Networked game logic: snapshot encoding, input quantization, lag
// compensation, and a server room + client session wired through a fake
// lossy, delayed link in one process.

#include "core/Json.h"
#include "core/Paths.h"
#include "game/ClientSession.h"
#include "game/Protocol.h"
#include "game/ServerRoom.h"
#include "game/Snapshot.h"
#include "net/Net.h"
#include "sim/MapBinary.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>

using namespace tg;
using namespace tg::game;

namespace
{

constexpr float DT = 1.0f / 60.0f;

struct GameData
{
    std::filesystem::path dataDir;
    std::filesystem::path mapPath;
    sim::Defs defs;
    sim::Map map;
    ContentHash hash;
};

const GameData& GetGameData()
{
    static const GameData data = []
    {
        GameData d;
        const auto dir = FindDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        d.dataDir = *dir;
        d.mapPath = d.dataDir / "maps" / "proving_ground.json";
        std::string error;
        auto defs = sim::LoadDefs(d.dataDir, &error);
        REQUIRE_MESSAGE(defs, error);
        d.defs = std::move(*defs);
        // Rooms and sessions run the compiled map, as the server and client do.
        auto compiled = sim::CompileMapFile(d.mapPath, &error);
        REQUIRE_MESSAGE(compiled, error);
        d.map = compiled->map;
        auto hash = HashGameContent(d.dataDir, d.defs, *compiled);
        REQUIRE(hash);
        d.hash = *hash;
        return d;
    }();
    return data;
}

void CheckSameTanks(const std::vector<sim::Tank>& a, const std::vector<sim::Tank>& b)
{
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        CHECK(a[i].id == b[i].id);
        CHECK(a[i].chassis == b[i].chassis);
        CHECK(a[i].loadout == b[i].loadout);
        CHECK(a[i].weapons == b[i].weapons);
        CHECK(a[i].active == b[i].active);
        CHECK(a[i].stats.maxHitPoints == b[i].stats.maxHitPoints);
        CHECK(a[i].team == b[i].team);
        CHECK(a[i].name == b[i].name);
        CHECK(a[i].rankTier == b[i].rankTier);
        CHECK(a[i].position == b[i].position);
        CHECK(a[i].velocity == b[i].velocity);
        CHECK(a[i].hullYaw == b[i].hullYaw);
        CHECK(a[i].aimYaw == b[i].aimYaw);
        CHECK(a[i].aimPitch == b[i].aimPitch);
        CHECK(a[i].grounded == b[i].grounded);
        CHECK(a[i].alive == b[i].alive);
        CHECK(a[i].hitPoints == b[i].hitPoints);
        CHECK(a[i].charge == b[i].charge);
        CHECK(a[i].cooldown == b[i].cooldown);
        CHECK(a[i].ammo == b[i].ammo);
        CHECK(a[i].activeOn == b[i].activeOn);
        CHECK(a[i].shieldUp == b[i].shieldUp);
        CHECK(a[i].markedTimer == b[i].markedTimer);
        CHECK(a[i].respawnTimer == b[i].respawnTimer);
    }
}

void CheckSameProjectiles(const std::vector<sim::Projectile>& a, const std::vector<sim::Projectile>& b)
{
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        CHECK(a[i].id == b[i].id);
        CHECK(a[i].owner == b[i].owner);
        CHECK(a[i].position == b[i].position);
        CHECK(a[i].velocity == b[i].velocity);
        CHECK(a[i].timeLeft == b[i].timeLeft);
        CHECK(a[i].weapon == b[i].weapon);
        CHECK(a[i].radius == b[i].radius);
    }
}

// One direction of a network link: fixed delay in ticks, deterministic loss of
// unreliable packets (reliable ones always arrive, in order).
class FakeLink
{
public:
    FakeLink(int delayTicks, int lossPercent) : m_delay(delayTicks), m_loss(lossPercent)
    {
    }

    void Send(int now, std::vector<std::uint8_t> bytes, bool reliable)
    {
        m_rng = m_rng * 1664525u + 1013904223u;
        if (!reliable && static_cast<int>((m_rng >> 8) % 100) < m_loss)
        {
            ++dropped;
            return;
        }
        m_queue.push_back({now + m_delay, std::move(bytes)});
    }

    template <class Fn>
    void Deliver(int now, Fn&& fn)
    {
        while (!m_queue.empty() && m_queue.front().first <= now)
        {
            fn(m_queue.front().second);
            m_queue.pop_front();
        }
    }

    int dropped = 0;

private:
    int m_delay;
    int m_loss;
    std::uint32_t m_rng = 777;
    std::deque<std::pair<int, std::vector<std::uint8_t>>> m_queue;
};

net::Hello MakeHello(const std::string& chassis = "medium")
{
    net::Hello hello;
    hello.protocolVersion = net::PROTOCOL_VERSION;
    hello.playerName = "tester";
    hello.loadout.chassis = chassis;
    hello.loadout.main = "blaster";
    return hello;
}

} // namespace

TEST_CASE("Input quantization is stable")
{
    sim::TankInput in;
    in.forward = 0.73f;
    in.turn = -1.4f; // clamped
    in.aimYaw = 1.25f;
    in.aimPitch = -0.1f;
    in.fire = true;
    const net::InputFrame q = Quantize(in);
    CHECK(q.turn == -127);
    const sim::TankInput back = ToTankInput(q);
    CHECK(back.forward == doctest::Approx(0.73f).epsilon(0.01));
    CHECK(back.turn == -1.0f);
    CHECK(back.aimYaw == 1.25f);
    CHECK(back.fire);
    CHECK_FALSE(back.fireAlt);
    CHECK_FALSE(back.active);
    // Quantizing what the server will see gives the same frame again.
    CHECK(Quantize(back) == q);

    net::InputFrame bad;
    bad.aimYaw = std::nanf("");
    CHECK(ToTankInput(bad).aimYaw == 0.0f);
}

TEST_CASE("Snapshots round-trip, full and delta")
{
    const GameData& d = GetGameData();
    sim::World world(d.defs, d.map);
    const std::uint32_t a = world.AddTank("medium", "blaster", 0);
    const std::uint32_t b = world.AddTank("heavy", "blaster", 1);
    REQUIRE(a != 0);
    REQUIRE(b != 0);
    world.SetTankName(b, "Bert");
    world.SetTankRankTier(b, 4); // rank tiers travel with the name

    sim::TankInput drive;
    drive.forward = 1.0f;
    drive.turn = 0.5f;
    for (int i = 0; i < 20; ++i)
    {
        world.SetInput(a, drive);
        world.Step(DT);
    }
    const WorldSnapshot first = CaptureSnapshot(world, {});
    drive.fire = true; // backwards
    drive.aimYaw = glm::pi<float>();
    // The first shot hits a target behind the spawn; after the cooldown the
    // second one is still in flight when the snapshot is taken.
    for (int i = 0; i < 18; ++i)
    {
        world.SetInput(a, drive);
        world.Step(DT);
    }
    auto events = world.Events();
    world.SetTankRankTier(a, 2); // and their changes, in deltas
    const WorldSnapshot second = CaptureSnapshot(world, events);
    REQUIRE_FALSE(second.projectiles.empty());
    REQUIRE(second.targets != first.targets);

    SnapshotHeader header{second.tick, 0, 17};
    const auto full = EncodeSnapshot(header, second, nullptr);
    const auto peeked = PeekSnapshotHeader(full);
    REQUIRE(peeked);
    CHECK(peeked->tick == second.tick);
    CHECK(peeked->ackInputSeq == 17);
    const auto fromFull = DecodeSnapshot(full, nullptr, d.defs);
    REQUIRE(fromFull);
    CheckSameTanks(fromFull->tanks, second.tanks);
    CheckSameProjectiles(fromFull->projectiles, second.projectiles);
    CHECK(fromFull->targets == second.targets);
    CHECK(fromFull->events.size() == second.events.size());

    header.baselineTick = first.tick;
    const auto delta = EncodeSnapshot(header, second, &first);
    CHECK(delta.size() < full.size());
    const auto fromDelta = DecodeSnapshot(delta, &first, d.defs);
    REQUIRE(fromDelta);
    CheckSameTanks(fromDelta->tanks, second.tanks);
    CheckSameProjectiles(fromDelta->projectiles, second.projectiles);
    CHECK(fromDelta->targets == second.targets);

    // Delta against an unchanged world is tiny.
    const auto empty = EncodeSnapshot({second.tick, second.tick, 0}, CaptureSnapshot(world, {}), &second);
    CHECK(empty.size() < 32);

    // A delta without its baseline (or a corrupted one) is refused.
    CHECK_FALSE(DecodeSnapshot(delta, nullptr, d.defs));
    CHECK_FALSE(DecodeSnapshot(delta, &second, d.defs));
    auto truncated = full;
    truncated.resize(truncated.size() / 2);
    CHECK_FALSE(DecodeSnapshot(truncated, nullptr, d.defs));

    // Removed tanks disappear from the delta.
    world.RemoveTank(b);
    world.Step(DT);
    const WorldSnapshot third = CaptureSnapshot(world, {});
    const auto removed = DecodeSnapshot(EncodeSnapshot({third.tick, second.tick, 0}, third, &second), &second, d.defs);
    REQUIRE(removed);
    CHECK(removed->FindTank(b) == nullptr);
    CHECK(removed->FindTank(a) != nullptr);
}

TEST_CASE("Lag compensation hits where the shooter saw the target")
{
    const GameData& d = GetGameData();
    // Shooter (team 0) 12 m south of a light tank (team 1) that faces +X.
    const Json entities = Json::array({
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, -12}}, {"yaw", 0}}}, {"spawn", {{"team", 0}}}},
        {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, 0}}, {"yaw", 90}}}, {"spawn", {{"team", 1}}}},
    });
    std::string error;
    const auto map =
        sim::ParseMap({{"format", 1}, {"name", "lagcomp"}, {"size", {100, 100}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);

    auto hits = [&](std::uint32_t rewindTicks)
    {
        sim::World world(d.defs, *map);
        const std::uint32_t shooter = world.AddTank("medium", "blaster", 0);
        const std::uint32_t runner = world.AddTank("light", "blaster", 1);
        const sim::Tank& s = *world.FindTank(shooter);
        const sim::Tank& r = *world.FindTank(runner);

        sim::TankInput aim;
        auto step = [&](const sim::TankInput& shooterInput, const sim::TankInput& runnerInput)
        {
            world.SetInput(shooter, shooterInput);
            world.SetInput(runner, runnerInput);
            world.Step(DT);
            for (const sim::SimEvent& e : world.Events())
            {
                if (e.type == sim::SimEvent::Type::TANK_DAMAGED && e.a == runner)
                {
                    return true;
                }
            }
            return false;
        };
        // Settle, then aim at the runner's hull centre while it stands still.
        for (int i = 0; i < 30; ++i)
        {
            step(aim, {});
        }
        const glm::vec3 to = r.Hitbox().Center() - s.Muzzle();
        aim.aimYaw = std::atan2(to.x, to.z);
        aim.aimPitch = std::atan2(to.y, std::sqrt(to.x * to.x + to.z * to.z));
        for (int i = 0; i < 25; ++i)
        {
            step(aim, {});
        }

        // The runner bolts sideways; the shooter fires a couple of ticks later,
        // having seen (rewindTicks ago) the runner still in its sights.
        sim::TankInput run;
        run.forward = 1.0f;
        bool hit = false;
        for (int i = 0; i < 2; ++i)
        {
            hit |= step(aim, run);
        }
        sim::TankInput fire = aim;
        fire.fire = true;
        fire.rewindTicks = rewindTicks;
        hit |= step(fire, run);
        for (int i = 0; i < 40; ++i)
        {
            hit |= step(aim, run);
        }
        return hit;
    };

    CHECK(hits(sim::MAX_REWIND_TICKS));
    CHECK_FALSE(hits(0));
}

TEST_CASE("Server rejects bad hellos")
{
    const GameData& d = GetGameData();
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});
    room.OnConnect(1);
    room.OnPacket(1, net::Encode(MakeHello("hovercraft")));
    auto out = room.TakeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(out[0].disconnectAfter);
    CHECK(net::DecodeReject(out[0].bytes));
    CHECK(room.GetWorld().Tanks().empty());

    room.OnConnect(2);
    net::Hello old = MakeHello();
    old.protocolVersion = net::PROTOCOL_VERSION - 1;
    room.OnPacket(2, net::Encode(old));
    out = room.TakeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(net::DecodeReject(out[0].bytes));

    // Garbage is ignored rather than crashing.
    room.OnPacket(2, std::vector<std::uint8_t>{5, 1, 2, 3});
    room.OnPacket(3, std::vector<std::uint8_t>{1});
    room.Tick();
}

TEST_CASE("Server validates loadouts in hellos and loadout requests")
{
    const GameData& d = GetGameData();
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});

    room.OnConnect(1);
    net::Hello illegal = MakeHello("light");
    illegal.loadout.main = "laser"; // not available on light
    room.OnPacket(1, net::Encode(illegal));
    auto out = room.TakeOutgoing();
    REQUIRE(out.size() == 1);
    const auto reject = net::DecodeReject(out[0].bytes);
    REQUIRE(reject);
    CHECK(reject->reason.find("invalid loadout") != std::string::npos);

    room.OnConnect(2);
    room.OnPacket(2, net::Encode(MakeHello("medium")));
    out = room.TakeOutgoing();
    const auto welcome = net::DecodeWelcome(out.at(0).bytes);
    REQUIRE(welcome);
    CHECK(welcome->teams == 2);
    room.OnPacket(2, net::Encode(net::Ready{}));
    out = room.TakeOutgoing();
    const auto joined = net::DecodeJoined(out.at(0).bytes);
    REQUIRE(joined);
    room.Tick(); // spawns in its zone

    auto request = [&](const sim::Loadout& l)
    {
        room.OnPacket(2, net::Encode(net::LoadoutRequest{ToWire(l)}));
        for (const auto& packet : room.TakeOutgoing())
        {
            if (net::PeekType(packet.bytes) == net::MessageType::LOADOUT_RESULT)
            {
                return net::DecodeLoadoutResult(packet.bytes);
            }
        }
        return std::optional<net::LoadoutResult>{};
    };
    auto result = request(d.defs.presets.at("sniper").loadout);
    REQUIRE(result);
    CHECK(result->status == net::LoadoutResult::Status::APPLIED);
    const sim::Tank* t = room.GetWorld().FindTank(joined->tankId);
    REQUIRE(t);
    CHECK(t->weapons[0]->id == "laser");

    result = request({"light", "laser", "", {}, ""});
    REQUIRE(result);
    CHECK(result->status == net::LoadoutResult::Status::REFUSED);
    CHECK(t->weapons[0]->id == "laser");
}

TEST_CASE("Snapshots carry drones, pickups and combat state")
{
    const GameData& d = GetGameData();
    sim::World world(d.defs, d.map);
    const std::uint32_t a = world.AddTank({"heavy", "rockets", "repairfield", {"armor"}, "droneturret"}, 0);
    const std::uint32_t b = world.AddTank({"medium", "machinegun", "designator", {}, "jamming"}, 1);
    world.Step(DT);
    const WorldSnapshot first = CaptureSnapshot(world, {});

    sim::TankInput press;
    press.active = true;
    press.fire = true;
    world.SetInput(a, press);
    world.SetInput(b, press);
    world.Step(DT);
    world.SpawnPickup(sim::PickupType::AMMO, {10, 0, 10});
    world.Step(DT);
    const WorldSnapshot second = CaptureSnapshot(world, world.Events());
    REQUIRE(second.drones.size() == 1);
    REQUIRE_FALSE(second.pickups.empty());

    for (const WorldSnapshot* baseline : {static_cast<const WorldSnapshot*>(nullptr), &first})
    {
        const auto bytes = EncodeSnapshot({second.tick, baseline ? baseline->tick : 0, 0}, second, baseline);
        const auto back = DecodeSnapshot(bytes, baseline, d.defs);
        REQUIRE(back);
        CheckSameTanks(back->tanks, second.tanks);
        REQUIRE(back->drones.size() == 1);
        CHECK(back->drones[0].id == second.drones[0].id);
        CHECK(back->drones[0].owner == a);
        CHECK(back->drones[0].position == second.drones[0].position);
        REQUIRE(back->pickups.size() == second.pickups.size());
        CHECK(back->pickups[0].type == second.pickups[0].type);
        CHECK(back->pickups[0].position == second.pickups[0].position);
    }
}

TEST_CASE("Compact snapshots: own tank exact, the rest on a fine grid, no drift along a delta chain")
{
    const GameData& d = GetGameData();
    sim::World world(d.defs, d.map);
    const std::uint32_t me = world.AddTank({"medium", "blaster", "", {}, ""}, 0);
    const std::uint32_t other = world.AddTank({"light", "machinegun", "", {}, ""}, 1);
    sim::TankInput drive;
    drive.forward = 1.0f;
    drive.turn = 0.4f;
    drive.fire = true;
    world.SetInput(me, drive);
    world.SetInput(other, drive);

    // The client decodes a chain of deltas, each against the previous decoded
    // snapshot; the server deltas against its own (exact) copy of that tick.
    std::optional<WorldSnapshot> serverBase, clientBase;
    std::size_t compactBytes = 0, exactBytes = 0;
    for (int i = 0; i < 120; ++i)
    {
        world.SetInput(me, drive);
        world.SetInput(other, drive);
        world.Step(DT);
        if (i % 2)
        {
            continue;
        }
        const WorldSnapshot now = CaptureSnapshot(world, {});
        SnapshotHeader header{now.tick, serverBase ? serverBase->tick : 0, 0};
        header.compact = true;
        header.exactTank = me;
        const auto bytes = EncodeSnapshot(header, now, serverBase ? &*serverBase : nullptr);
        compactBytes += bytes.size();
        exactBytes +=
            EncodeSnapshot({now.tick, serverBase ? serverBase->tick : 0, 0}, now, serverBase ? &*serverBase : nullptr)
                .size();
        auto back = DecodeSnapshot(bytes, clientBase ? &*clientBase : nullptr, d.defs);
        REQUIRE(back);

        const sim::Tank* mine = back->FindTank(me);
        const sim::Tank* theirs = back->FindTank(other);
        REQUIRE(mine);
        REQUIRE(theirs);
        const sim::Tank& truth = *world.FindTank(other);
        CHECK(mine->position == world.FindTank(me)->position); // bit-exact for prediction
        CHECK(mine->hullYaw == world.FindTank(me)->hullYaw);
        CHECK(glm::distance(theirs->position, truth.position) <= 0.5f / 256.0f * 1.8f);
        CHECK(glm::distance(theirs->velocity, truth.velocity) <= 0.5f / 256.0f * 1.8f);
        CHECK(std::abs(theirs->hullYaw - truth.hullYaw) <= 0.5f / 4096.0f + 1e-6f);
        CHECK(std::abs(theirs->aimYaw - truth.aimYaw) <= 0.5f / 4096.0f + 1e-6f);
        CHECK(theirs->hitPoints == truth.hitPoints);
        REQUIRE(back->projectiles.size() == now.projectiles.size());
        for (std::size_t p = 0; p < now.projectiles.size(); ++p)
        {
            const sim::Projectile& got = back->projectiles[p];
            const sim::Projectile& want = now.projectiles[p];
            if (want.owner == me)
            {
                CHECK(got.position == want.position);
                CHECK(got.timeLeft == want.timeLeft);
            }
            else
            {
                CHECK(glm::distance(got.position, want.position) <= 0.5f / 256.0f * 1.8f);
                CHECK(std::abs(got.timeLeft - want.timeLeft) <= 0.5f / 512.0f + 1e-6f);
            }
        }
        serverBase = now;
        clientBase = std::move(*back);
    }
    MESSAGE("compact ", compactBytes, " bytes vs exact ", exactBytes);
    CHECK(compactBytes < exactBytes);
}

TEST_CASE("A compact snapshot's step can't leave the grid, whatever a server sends")
{
    const GameData& d = GetGameData();
    sim::World world(d.defs, d.map);
    world.AddTank({"medium", "blaster", "", {}, ""}, 0);
    WorldSnapshot snapshot = CaptureSnapshot(world, {});
    REQUIRE(snapshot.tanks.size() == 1);
    snapshot.tanks[0].position.x = 12345.5f;
    SnapshotHeader header{snapshot.tick, 0, 0};
    header.compact = true;
    auto bytes = EncodeSnapshot(header, snapshot, nullptr);

    // Swap that position, 12345.5 * 256 on the grid, for the lowest number there is.
    BinaryWriter step, lowest;
    step.WriteVarI64(3160448);
    lowest.WriteVarI64(std::numeric_limits<std::int64_t>::min());
    const auto at = std::search(bytes.begin(), bytes.end(), step.GetData().begin(), step.GetData().end());
    REQUIRE(at != bytes.end());
    const auto after = bytes.erase(at, at + static_cast<std::ptrdiff_t>(step.GetData().size()));
    bytes.insert(after, lowest.GetData().begin(), lowest.GetData().end());

    const auto back = DecodeSnapshot(bytes, nullptr, d.defs);
    REQUIRE(back);
    REQUIRE(back->tanks.size() == 1);
    CHECK(std::abs(back->tanks[0].position.x) <= 65536.0f);
}

TEST_CASE("Client prediction converges with the server over a lossy link")
{
    const GameData& d = GetGameData();
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});
    room.AddBot("heavy");
    ClientSession client(d.defs, MakeHello());

    FakeLink up(5, 10);   // client -> server: ~83 ms, 10% loss
    FakeLink down(5, 10); // server -> client
    constexpr std::uint32_t CLIENT_ID = 9;
    room.OnConnect(CLIENT_ID);
    up.Send(0, client.HelloPacket(), true);

    float maxCorrection = 0.0f;
    for (int now = 0; now < 480; ++now)
    {
        up.Deliver(now,
                   [&](const auto& bytes)
                   {
                       room.OnPacket(CLIENT_ID, bytes);
                   });
        down.Deliver(now,
                     [&](const auto& bytes)
                     {
                         client.OnPacket(bytes);
                     });

        if (client.GetState() == ClientSession::State::WELCOMED)
        {
            CHECK(client.GetWelcome().mapName == "proving_ground");
            CHECK(client.GetWelcome().contentHash == d.hash);
            up.Send(now, client.Start(d.map), true);
        }
        if (client.GetState() == ClientSession::State::PLAYING)
        {
            sim::TankInput input;
            if (now < 200)
            {
                input.forward = 1.0f;
                input.turn = now < 100 ? 0.4f : -0.2f;
                input.aimYaw = 0.01f * static_cast<float>(now);
                input.fire = now % 30 == 0;
            }
            up.Send(now, client.Tick(input), false);
        }

        room.Tick();
        for (auto& packet : room.TakeOutgoing())
        {
            down.Send(now, std::move(packet.bytes), packet.reliable);
        }
        client.AdvanceTime(DT);
        if (now > 60 && now < 300)
        {
            maxCorrection = std::max(maxCorrection, client.Stats().lastCorrection);
        }
    }

    REQUIRE(client.GetState() == ClientSession::State::PLAYING);
    CHECK(up.dropped > 0);
    CHECK(down.dropped > 0);
    const ClientStats stats = client.Stats();
    CHECK(stats.snapshotsReceived > 150);
    CHECK(stats.pendingInputs < 20);

    const sim::Tank* server = room.GetWorld().FindTank(client.LocalTankId());
    const sim::Tank* predicted = client.PredictedTank();
    REQUIRE(server);
    REQUIRE(predicted);
    // After inputs stop, prediction and the authoritative state agree.
    CHECK(glm::distance(predicted->position, server->position) < 0.01f);
    CHECK(predicted->hullYaw == doctest::Approx(server->hullYaw).epsilon(0.001));
    // Corrections stay small: replaying the same inputs gives the same result.
    MESSAGE("largest correction: " << maxCorrection << " m");
    CHECK(maxCorrection < 1.0f);

    // The view contains the local tank and the bot.
    const ClientView view = client.View(1.0f);
    CHECK(view.tanks.size() == 2);
}

TEST_CASE("Your own projectiles are drawn ahead of your muzzle, not behind it")
{
    // A chain gun on a tank driving forward: the drawn tank is predicted ahead of
    // the server, so its projectiles must be drawn on that timeline too.
    const GameData& d = GetGameData();
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});
    net::Hello hello = MakeHello();
    hello.loadout.main = "chaingun";
    ClientSession client(d.defs, hello);

    FakeLink up(3, 0); // ~50 ms each way
    FakeLink down(3, 0);
    constexpr std::uint32_t CLIENT_ID = 9;
    room.OnConnect(CLIENT_ID);
    up.Send(0, client.HelloPacket(), true);

    int seen = 0;
    float worst = 0.0f; // most negative distance along the barrel
    for (int now = 0; now < 300; ++now)
    {
        up.Deliver(now,
                   [&](const auto& bytes)
                   {
                       room.OnPacket(CLIENT_ID, bytes);
                   });
        down.Deliver(now,
                     [&](const auto& bytes)
                     {
                         client.OnPacket(bytes);
                     });
        if (client.GetState() == ClientSession::State::WELCOMED)
        {
            up.Send(now, client.Start(d.map), true);
        }
        if (client.GetState() == ClientSession::State::PLAYING)
        {
            sim::TankInput input;
            input.forward = 1.0f;
            if (const sim::Tank* me = client.PredictedTank())
            {
                input.aimYaw = me->hullYaw;
                input.fire = now > 60;
            }
            up.Send(now, client.Tick(input), false);
        }
        room.Tick();
        for (auto& packet : room.TakeOutgoing())
        {
            down.Send(now, std::move(packet.bytes), packet.reliable);
        }
        client.AdvanceTime(DT);

        for (const float alpha : {0.0f, 0.5f, 1.0f})
        {
            const ClientView view = client.View(alpha);
            const auto me = std::find_if(view.tanks.begin(), view.tanks.end(),
                                         [&](const sim::Tank& t)
                                         {
                                             return t.id == client.LocalTankId();
                                         });
            if (me == view.tanks.end() || !me->alive)
            {
                continue;
            }
            for (const sim::Projectile& p : view.projectiles)
            {
                if (p.owner != client.LocalTankId())
                {
                    continue;
                }
                ++seen;
                worst = std::min(worst, glm::dot(p.position - me->Muzzle(), me->AimDirection()));
            }
        }
    }
    MESSAGE(seen, " own projectiles drawn; furthest behind the muzzle: ", -worst, " m");
    CHECK(seen > 100);
    CHECK(worst > -0.5f);
}

TEST_CASE("Bots drive and shoot without a human")
{
    const GameData& d = GetGameData();
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash, 2});
    // Every role preset and starter build.
    for (const char* build : {"scout", "support", "sniper", "tank", "light", "medium", "heavy", "medium"})
    {
        REQUIRE(room.AddBot(build) != 0);
    }
    CHECK(room.AddBot("hovercraft") == 0);

    int shots = 0;
    for (int i = 0; i < 60 * 20; ++i)
    {
        room.Tick();
        for (const sim::SimEvent& e : room.GetWorld().Events())
        {
            shots += e.type == sim::SimEvent::Type::SHOT_FIRED;
        }
    }
    CHECK(room.GetWorld().Tanks().size() == 8);
    CHECK(shots > 0);
    int teams[2] = {0, 0};
    for (const sim::Tank& t : room.GetWorld().Tanks())
    {
        ++teams[t.team];
    }
    CHECK(teams[0] == 4);
    CHECK(teams[1] == 4);
}

namespace
{

// A client by hand in a room: Hello, Ready, its tank id.
std::uint32_t Enter(ServerRoom& room, std::uint32_t id, net::Hello hello)
{
    room.OnConnect(id);
    room.OnPacket(id, net::Encode(hello));
    room.OnPacket(id, net::Encode(net::Ready{}));
    return room.TankOf(id);
}

void SendInput(ServerRoom& room, std::uint32_t id, std::uint32_t seq, const sim::TankInput& input,
               std::uint32_t viewTick)
{
    net::InputMessage msg;
    msg.firstSeq = seq;
    msg.viewTick = viewTick;
    msg.frames.push_back(Quantize(input));
    room.OnPacket(id, net::Encode(msg));
}

} // namespace

TEST_CASE("Lag compensation reaches back as far as the connection explains, and no further")
{
    CHECK(AllowedRewind({0, 0, 0}) < sim::MAX_REWIND_TICKS);
    CHECK(AllowedRewind({100, 0, 0}) > AllowedRewind({0, 0, 0}));
    CHECK(AllowedRewind({100000, 100000, 0}) == sim::MAX_REWIND_TICKS);

    // What an honest client says it sees is always within it.
    const GameData& d = GetGameData();
    for (const int delay : {0, 1, 3})
    { // ticks each way
        CAPTURE(delay);
        ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});
        ClientSession client(d.defs, MakeHello());
        FakeLink up(delay, 5), down(delay, 5);
        room.OnConnect(1);
        up.Send(0, client.HelloPacket(), true);
        std::uint32_t most = 0;
        for (int now = 0; now < 600; ++now)
        {
            up.Deliver(now,
                       [&](const auto& bytes)
                       {
                           const auto input = net::DecodeInput(bytes);
                           const auto tick = static_cast<std::uint32_t>(room.GetWorld().TickCount());
                           if (input && now > 120)
                           {
                               most = std::max(most, tick - std::min(tick, input->viewTick));
                           }
                           room.OnPacket(1, bytes);
                       });
            down.Deliver(now,
                         [&](const auto& bytes)
                         {
                             client.OnPacket(bytes);
                         });
            if (client.GetState() == ClientSession::State::WELCOMED)
            {
                up.Send(now, client.Start(d.map), true);
            }
            if (client.GetState() == ClientSession::State::PLAYING)
            {
                up.Send(now, client.Tick({}), false);
            }
            room.Tick();
            for (auto& packet : room.TakeOutgoing())
            {
                down.Send(now, std::move(packet.bytes), packet.reliable);
            }
            client.AdvanceTime(DT);
        }
        REQUIRE(most > 0);
        CHECK(most <= AllowedRewind({static_cast<std::uint32_t>(2 * delay * 1000 / 60), 0, 0}));
    }

    // One that claims to see far into the past gets only that much.
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});
    const std::uint32_t tankId = Enter(room, 1, MakeHello());
    REQUIRE(tankId != 0);
    for (int i = 0; i < 120; ++i)
    {
        room.Tick();
    }
    room.SetLink(1, {20, 0, 0});
    sim::TankInput fire;
    fire.fire = true;
    fire.aimPitch = 0.3f; // over everything
    SendInput(room, 1, 1, fire, 5);
    room.Tick();
    REQUIRE_FALSE(room.GetWorld().Projectiles().empty());
    CHECK(room.GetWorld().Projectiles()[0].rewindTicks == AllowedRewind({20, 0, 0}));
}

TEST_CASE("Leaving a room mid-fight costs the life, and coming back doesn't skip the respawn")
{
    const GameData& d = GetGameData();
    RoomConfig config{"proving_ground", d.hash};
    config.teams = 1;
    config.mode = sim::GameMode::FREE_FOR_ALL;
    ServerRoom room(d.defs, d.map, config);
    net::Hello sniper = MakeHello();
    sniper.loadout.main = "laser";
    const std::uint32_t shooter = Enter(room, 1, sniper);
    net::Hello heavy = MakeHello("heavy");
    heavy.loadout.main = "cannon";
    const std::uint32_t victim = Enter(room, 2, heavy);
    REQUIRE(shooter != 0);
    REQUIRE(victim != 0);
    for (int i = 0; i < 5; ++i)
    {
        room.Tick();
    }

    // Side by side in the open, the shooter aiming at the victim.
    auto& world = const_cast<sim::World&>(room.GetWorld());
    const glm::vec3 at = world.FindTank(shooter)->position;
    world.SetTankState(victim, at + glm::vec3(0.0f, 0.0f, 8.0f), 0.0f);
    room.Tick();
    const glm::vec3 to = world.FindTank(victim)->Hitbox().Center() - world.FindTank(shooter)->TurretPivot();
    sim::TankInput fire;
    fire.aimYaw = std::atan2(to.x, to.z);
    fire.aimPitch = std::atan2(to.y, std::sqrt(to.x * to.x + to.z * to.z));
    fire.fire = true;
    SendInput(room, 1, 1, fire, static_cast<std::uint32_t>(world.TickCount()));
    room.Tick();
    REQUIRE(world.FindTank(victim)->hitPoints < world.FindTank(victim)->stats.maxHitPoints);

    room.OnDisconnect(2);
    CHECK(world.FindTank(victim) == nullptr);
    CHECK(world.FindTank(shooter)->kills == 1);

    // Back at once: destroyed still, until the respawn time is up.
    const std::uint32_t again = Enter(room, 2, heavy);
    REQUIRE(world.FindTank(again));
    CHECK_FALSE(world.FindTank(again)->alive);
    for (int i = 0; i < 9 * 60; ++i)
    {
        room.Tick();
    }
    CHECK_FALSE(world.FindTank(again)->alive);
    for (int i = 0; i < 70; ++i)
    {
        room.Tick();
    }
    CHECK(world.FindTank(again)->alive);

    // Left in peace, nothing is held against anyone.
    room.OnDisconnect(1);
    const std::uint32_t back = Enter(room, 1, sniper);
    CHECK(world.FindTank(back)->alive);
}

TEST_CASE("A player who asks to wait spawns when they first fire, in the build they chose meanwhile")
{
    const GameData& d = GetGameData();
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash, 2});
    const net::Hello hello = MakeHello();
    room.OnConnect(1);
    room.OnPacket(1, net::Encode(hello));
    room.OnPacket(1, net::Encode(net::Ready{true}));
    const std::uint32_t id = room.TankOf(1);
    REQUIRE(id != 0);
    const auto tank = [&]() -> const sim::Tank&
    {
        return *room.GetWorld().FindTank(id);
    };

    std::uint32_t seq = 0;
    int spawned = 0, shots = 0;
    const auto run = [&](int ticks, const sim::TankInput& input)
    {
        for (int i = 0; i < ticks; ++i)
        {
            SendInput(room, 1, ++seq, input, 0);
            room.Tick();
            for (const sim::SimEvent& e : room.GetWorld().Events())
            {
                spawned += e.type == sim::SimEvent::Type::TANK_SPAWNED && e.a == id;
                shots += e.type == sim::SimEvent::Type::SHOT_FIRED && e.a == id;
            }
        }
    };

    // However long they take, and whatever else they press.
    sim::TankInput idle;
    sim::TankInput drive;
    drive.forward = 1.0f;
    drive.fireAlt = true;
    const glm::vec3 at = tank().position;
    run(300, idle);
    run(60, drive);
    CHECK(tank().waiting);
    CHECK_FALSE(tank().alive);
    CHECK(tank().position == at);
    CHECK(spawned == 0);

    // Changes apply at once, one after another.
    for (const char* chassis : {"heavy", "light"})
    {
        room.OnPacket(1, net::Encode(net::LoadoutRequest{ToWire(d.defs.DefaultLoadout(chassis))}));
        CHECK(tank().loadout == d.defs.DefaultLoadout(chassis));
        CHECK_FALSE(tank().pendingLoadout);
    }
    CHECK(tank().waiting);

    // Firing brings them in; that press isn't a shot, the next one is.
    sim::TankInput fire;
    fire.fire = true;
    run(30, fire);
    CHECK(tank().alive);
    CHECK_FALSE(tank().waiting);
    CHECK(tank().loadout.chassis == "light");
    CHECK(spawned == 1);
    CHECK(shots == 0);
    run(2, idle);
    run(2, fire);
    CHECK(shots > 0);
}

TEST_CASE("Waiting to spawn: a delay still counts, a new match doesn't bring them in, and only the first spawn waits")
{
    const GameData& d = GetGameData();
    sim::WorldRules rules;
    rules.teams = 2;
    rules.timeLimit = 3.0f;
    sim::World world(d.defs, d.map, rules);
    const std::uint32_t id = world.AddTank(d.defs.DefaultLoadout("medium"), 0, 1.0f, true);
    sim::TankInput fire;
    fire.fire = true;
    world.SetInput(id, fire);
    for (int i = 0; i < 30; ++i)
    {
        world.Step(1.0f / 60.0f);
    }
    CHECK_FALSE(world.FindTank(id)->alive); // half a second left
    for (int i = 0; i < 40; ++i)
    {
        world.Step(1.0f / 60.0f);
    }
    CHECK(world.FindTank(id)->alive);

    const std::uint32_t other = world.AddTank(d.defs.DefaultLoadout("medium"), 1, 0.0f, true);
    const auto match = world.Match().number;
    for (int i = 0; i < 60 * 60 && world.Match().number == match; ++i)
    {
        world.Step(1.0f / 60.0f);
    }
    REQUIRE(world.Match().number != match);
    CHECK(world.FindTank(id)->alive);
    CHECK_FALSE(world.FindTank(other)->alive);
    CHECK(world.FindTank(other)->waiting);
}
