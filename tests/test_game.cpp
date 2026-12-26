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

using namespace tg;
using namespace tg::game;

namespace {

constexpr float kDt = 1.0f / 60.0f;

struct GameData {
    std::filesystem::path dataDir;
    std::filesystem::path mapPath;
    sim::Defs defs;
    sim::Map map;
    ContentHash hash;
};

const GameData& gameData()
{
    static const GameData data = [] {
        GameData d;
        const auto dir = findDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        d.dataDir = *dir;
        d.mapPath = d.dataDir / "maps" / "proving_ground.json";
        std::string error;
        auto defs = sim::loadDefs(d.dataDir, &error);
        REQUIRE_MESSAGE(defs, error);
        d.defs = std::move(*defs);
        // Rooms and sessions run the compiled map, as the server and client do.
        auto compiled = sim::compileMapFile(d.mapPath, &error);
        REQUIRE_MESSAGE(compiled, error);
        d.map = compiled->map;
        auto hash = hashGameContent(d.dataDir, d.defs, *compiled);
        REQUIRE(hash);
        d.hash = *hash;
        return d;
    }();
    return data;
}

void checkSameTanks(const std::vector<sim::Tank>& a, const std::vector<sim::Tank>& b)
{
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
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

void checkSameProjectiles(const std::vector<sim::Projectile>& a, const std::vector<sim::Projectile>& b)
{
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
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
class FakeLink {
public:
    FakeLink(int delayTicks, int lossPercent) : m_delay(delayTicks), m_loss(lossPercent) {}

    void send(int now, std::vector<std::uint8_t> bytes, bool reliable)
    {
        m_rng = m_rng * 1664525u + 1013904223u;
        if (!reliable && static_cast<int>((m_rng >> 8) % 100) < m_loss) {
            ++dropped;
            return;
        }
        m_queue.push_back({now + m_delay, std::move(bytes)});
    }

    template <class Fn>
    void deliver(int now, Fn&& fn)
    {
        while (!m_queue.empty() && m_queue.front().first <= now) {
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

net::Hello makeHello(const std::string& chassis = "medium")
{
    net::Hello hello;
    hello.protocolVersion = net::kProtocolVersion;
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
    const net::InputFrame q = quantize(in);
    CHECK(q.turn == -127);
    const sim::TankInput back = toTankInput(q);
    CHECK(back.forward == doctest::Approx(0.73f).epsilon(0.01));
    CHECK(back.turn == -1.0f);
    CHECK(back.aimYaw == 1.25f);
    CHECK(back.fire);
    CHECK_FALSE(back.fireAlt);
    CHECK_FALSE(back.active);
    // Quantizing what the server will see gives the same frame again.
    CHECK(quantize(back) == q);

    net::InputFrame bad;
    bad.aimYaw = std::nanf("");
    CHECK(toTankInput(bad).aimYaw == 0.0f);
}

TEST_CASE("Snapshots round-trip, full and delta")
{
    const GameData& d = gameData();
    sim::World world(d.defs, d.map);
    const std::uint32_t a = world.addTank("medium", "blaster", 0);
    const std::uint32_t b = world.addTank("heavy", "blaster", 1);
    REQUIRE(a != 0);
    REQUIRE(b != 0);
    world.setTankName(b, "Bert");
    world.setTankRankTier(b, 4); // rank tiers travel with the name

    sim::TankInput drive;
    drive.forward = 1.0f;
    drive.turn = 0.5f;
    for (int i = 0; i < 20; ++i) {
        world.setInput(a, drive);
        world.step(kDt);
    }
    const WorldSnapshot first = captureSnapshot(world, {});
    drive.fire = true; // backwards
    drive.aimYaw = glm::pi<float>();
    // The first shot hits a target behind the spawn; after the cooldown the
    // second one is still in flight when the snapshot is taken.
    for (int i = 0; i < 18; ++i) {
        world.setInput(a, drive);
        world.step(kDt);
    }
    auto events = world.events();
    world.setTankRankTier(a, 2); // and their changes, in deltas
    const WorldSnapshot second = captureSnapshot(world, events);
    REQUIRE_FALSE(second.projectiles.empty());
    REQUIRE(second.targets != first.targets);

    SnapshotHeader header{second.tick, 0, 17};
    const auto full = encodeSnapshot(header, second, nullptr);
    const auto peeked = peekSnapshotHeader(full);
    REQUIRE(peeked);
    CHECK(peeked->tick == second.tick);
    CHECK(peeked->ackInputSeq == 17);
    const auto fromFull = decodeSnapshot(full, nullptr, d.defs);
    REQUIRE(fromFull);
    checkSameTanks(fromFull->tanks, second.tanks);
    checkSameProjectiles(fromFull->projectiles, second.projectiles);
    CHECK(fromFull->targets == second.targets);
    CHECK(fromFull->events.size() == second.events.size());

    header.baselineTick = first.tick;
    const auto delta = encodeSnapshot(header, second, &first);
    CHECK(delta.size() < full.size());
    const auto fromDelta = decodeSnapshot(delta, &first, d.defs);
    REQUIRE(fromDelta);
    checkSameTanks(fromDelta->tanks, second.tanks);
    checkSameProjectiles(fromDelta->projectiles, second.projectiles);
    CHECK(fromDelta->targets == second.targets);

    // Delta against an unchanged world is tiny.
    const auto empty = encodeSnapshot({second.tick, second.tick, 0}, captureSnapshot(world, {}), &second);
    CHECK(empty.size() < 32);

    // A delta without its baseline (or a corrupted one) is refused.
    CHECK_FALSE(decodeSnapshot(delta, nullptr, d.defs));
    CHECK_FALSE(decodeSnapshot(delta, &second, d.defs));
    auto truncated = full;
    truncated.resize(truncated.size() / 2);
    CHECK_FALSE(decodeSnapshot(truncated, nullptr, d.defs));

    // Removed tanks disappear from the delta.
    world.removeTank(b);
    world.step(kDt);
    const WorldSnapshot third = captureSnapshot(world, {});
    const auto removed = decodeSnapshot(encodeSnapshot({third.tick, second.tick, 0}, third, &second), &second, d.defs);
    REQUIRE(removed);
    CHECK(removed->findTank(b) == nullptr);
    CHECK(removed->findTank(a) != nullptr);
}

TEST_CASE("Lag compensation hits where the shooter saw the target")
{
    const GameData& d = gameData();
    // Shooter (team 0) 12 m south of a light tank (team 1) that faces +X.
    const Json entities = Json::array({
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, -12}}, {"yaw", 0}}}, {"spawn", {{"team", 0}}}},
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, 0}}, {"yaw", 90}}}, {"spawn", {{"team", 1}}}},
    });
    std::string error;
    const auto map = sim::parseMap({{"format", 1}, {"name", "lagcomp"}, {"size", {100, 100}}, {"entities", entities}},
                                   &error);
    REQUIRE_MESSAGE(map, error);

    auto hits = [&](std::uint32_t rewindTicks) {
        sim::World world(d.defs, *map);
        const std::uint32_t shooter = world.addTank("medium", "blaster", 0);
        const std::uint32_t runner = world.addTank("light", "blaster", 1);
        const sim::Tank& s = *world.findTank(shooter);
        const sim::Tank& r = *world.findTank(runner);

        sim::TankInput aim;
        auto step = [&](const sim::TankInput& shooterInput, const sim::TankInput& runnerInput) {
            world.setInput(shooter, shooterInput);
            world.setInput(runner, runnerInput);
            world.step(kDt);
            for (const sim::SimEvent& e : world.events())
                if (e.type == sim::SimEvent::Type::TankDamaged && e.a == runner)
                    return true;
            return false;
        };
        // Settle, then aim at the runner's hull centre while it stands still.
        for (int i = 0; i < 30; ++i)
            step(aim, {});
        const glm::vec3 to = r.hitbox().center() - s.muzzle();
        aim.aimYaw = std::atan2(to.x, to.z);
        aim.aimPitch = std::atan2(to.y, std::sqrt(to.x * to.x + to.z * to.z));
        for (int i = 0; i < 25; ++i)
            step(aim, {});

        // The runner bolts sideways; the shooter fires a couple of ticks later,
        // having seen (rewindTicks ago) the runner still in its sights.
        sim::TankInput run;
        run.forward = 1.0f;
        bool hit = false;
        for (int i = 0; i < 2; ++i)
            hit |= step(aim, run);
        sim::TankInput fire = aim;
        fire.fire = true;
        fire.rewindTicks = rewindTicks;
        hit |= step(fire, run);
        for (int i = 0; i < 40; ++i)
            hit |= step(aim, run);
        return hit;
    };

    CHECK(hits(sim::kMaxRewindTicks));
    CHECK_FALSE(hits(0));
}

TEST_CASE("Server rejects bad hellos")
{
    const GameData& d = gameData();
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});
    room.onConnect(1);
    room.onPacket(1, net::encode(makeHello("hovercraft")));
    auto out = room.takeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(out[0].disconnectAfter);
    CHECK(net::decodeReject(out[0].bytes));
    CHECK(room.world().tanks().empty());

    room.onConnect(2);
    net::Hello old = makeHello();
    old.protocolVersion = net::kProtocolVersion - 1;
    room.onPacket(2, net::encode(old));
    out = room.takeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(net::decodeReject(out[0].bytes));

    // Garbage is ignored rather than crashing.
    room.onPacket(2, std::vector<std::uint8_t>{5, 1, 2, 3});
    room.onPacket(3, std::vector<std::uint8_t>{1});
    room.tick();
}

TEST_CASE("Server validates loadouts in hellos and loadout requests")
{
    const GameData& d = gameData();
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});

    room.onConnect(1);
    net::Hello illegal = makeHello("light");
    illegal.loadout.main = "laser"; // not available on light
    room.onPacket(1, net::encode(illegal));
    auto out = room.takeOutgoing();
    REQUIRE(out.size() == 1);
    const auto reject = net::decodeReject(out[0].bytes);
    REQUIRE(reject);
    CHECK(reject->reason.find("invalid loadout") != std::string::npos);

    room.onConnect(2);
    room.onPacket(2, net::encode(makeHello("medium")));
    out = room.takeOutgoing();
    const auto welcome = net::decodeWelcome(out.at(0).bytes);
    REQUIRE(welcome);
    CHECK(welcome->teams == 2);
    room.onPacket(2, net::encode(net::Ready{}));
    out = room.takeOutgoing();
    const auto joined = net::decodeJoined(out.at(0).bytes);
    REQUIRE(joined);
    room.tick(); // spawns in its zone

    auto request = [&](const sim::Loadout& l) {
        room.onPacket(2, net::encode(net::LoadoutRequest{toWire(l)}));
        for (const auto& packet : room.takeOutgoing())
            if (net::peekType(packet.bytes) == net::MessageType::LoadoutResult)
                return net::decodeLoadoutResult(packet.bytes);
        return std::optional<net::LoadoutResult>{};
    };
    auto result = request(d.defs.presets.at("sniper").loadout);
    REQUIRE(result);
    CHECK(result->status == net::LoadoutResult::Status::Applied);
    const sim::Tank* t = room.world().findTank(joined->tankId);
    REQUIRE(t);
    CHECK(t->weapons[0]->id == "laser");

    result = request({"light", "laser", "", {}, ""});
    REQUIRE(result);
    CHECK(result->status == net::LoadoutResult::Status::Refused);
    CHECK(t->weapons[0]->id == "laser");
}

TEST_CASE("Snapshots carry drones, pickups and combat state")
{
    const GameData& d = gameData();
    sim::World world(d.defs, d.map);
    const std::uint32_t a = world.addTank({"heavy", "rockets", "repairfield", {"armor"}, "droneturret"}, 0);
    const std::uint32_t b = world.addTank({"medium", "machinegun", "designator", {}, "jamming"}, 1);
    world.step(kDt);
    const WorldSnapshot first = captureSnapshot(world, {});

    sim::TankInput press;
    press.active = true;
    press.fire = true;
    world.setInput(a, press);
    world.setInput(b, press);
    world.step(kDt);
    world.spawnPickup(sim::PickupType::Ammo, {10, 0, 10});
    world.step(kDt);
    const WorldSnapshot second = captureSnapshot(world, world.events());
    REQUIRE(second.drones.size() == 1);
    REQUIRE_FALSE(second.pickups.empty());

    for (const WorldSnapshot* baseline : {static_cast<const WorldSnapshot*>(nullptr), &first}) {
        const auto bytes = encodeSnapshot({second.tick, baseline ? baseline->tick : 0, 0}, second, baseline);
        const auto back = decodeSnapshot(bytes, baseline, d.defs);
        REQUIRE(back);
        checkSameTanks(back->tanks, second.tanks);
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
    const GameData& d = gameData();
    sim::World world(d.defs, d.map);
    const std::uint32_t me = world.addTank({"medium", "blaster", "", {}, ""}, 0);
    const std::uint32_t other = world.addTank({"light", "machinegun", "", {}, ""}, 1);
    sim::TankInput drive;
    drive.forward = 1.0f;
    drive.turn = 0.4f;
    drive.fire = true;
    world.setInput(me, drive);
    world.setInput(other, drive);

    // The client decodes a chain of deltas, each against the previous decoded
    // snapshot; the server deltas against its own (exact) copy of that tick.
    std::optional<WorldSnapshot> serverBase, clientBase;
    std::size_t compactBytes = 0, exactBytes = 0;
    for (int i = 0; i < 120; ++i) {
        world.setInput(me, drive);
        world.setInput(other, drive);
        world.step(kDt);
        if (i % 2)
            continue;
        const WorldSnapshot now = captureSnapshot(world, {});
        SnapshotHeader header{now.tick, serverBase ? serverBase->tick : 0, 0};
        header.compact = true;
        header.exactTank = me;
        const auto bytes = encodeSnapshot(header, now, serverBase ? &*serverBase : nullptr);
        compactBytes += bytes.size();
        exactBytes += encodeSnapshot({now.tick, serverBase ? serverBase->tick : 0, 0}, now,
                                     serverBase ? &*serverBase : nullptr)
                          .size();
        auto back = decodeSnapshot(bytes, clientBase ? &*clientBase : nullptr, d.defs);
        REQUIRE(back);

        const sim::Tank* mine = back->findTank(me);
        const sim::Tank* theirs = back->findTank(other);
        REQUIRE(mine);
        REQUIRE(theirs);
        const sim::Tank& truth = *world.findTank(other);
        CHECK(mine->position == world.findTank(me)->position); // bit-exact for prediction
        CHECK(mine->hullYaw == world.findTank(me)->hullYaw);
        CHECK(glm::distance(theirs->position, truth.position) <= 0.5f / 256.0f * 1.8f);
        CHECK(glm::distance(theirs->velocity, truth.velocity) <= 0.5f / 256.0f * 1.8f);
        CHECK(std::abs(theirs->hullYaw - truth.hullYaw) <= 0.5f / 4096.0f + 1e-6f);
        CHECK(std::abs(theirs->aimYaw - truth.aimYaw) <= 0.5f / 4096.0f + 1e-6f);
        CHECK(theirs->hitPoints == truth.hitPoints);
        REQUIRE(back->projectiles.size() == now.projectiles.size());
        for (std::size_t p = 0; p < now.projectiles.size(); ++p) {
            const sim::Projectile& got = back->projectiles[p];
            const sim::Projectile& want = now.projectiles[p];
            if (want.owner == me) {
                CHECK(got.position == want.position);
                CHECK(got.timeLeft == want.timeLeft);
            } else {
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

TEST_CASE("Client prediction converges with the server over a lossy link")
{
    const GameData& d = gameData();
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});
    room.addBot("heavy");
    ClientSession client(d.defs, makeHello());

    FakeLink up(5, 10);   // client -> server: ~83 ms, 10% loss
    FakeLink down(5, 10); // server -> client
    constexpr std::uint32_t kClientId = 9;
    room.onConnect(kClientId);
    up.send(0, client.helloPacket(), true);

    float maxCorrection = 0.0f;
    for (int now = 0; now < 480; ++now) {
        up.deliver(now, [&](const auto& bytes) { room.onPacket(kClientId, bytes); });
        down.deliver(now, [&](const auto& bytes) { client.onPacket(bytes); });

        if (client.state() == ClientSession::State::Welcomed) {
            CHECK(client.welcome().mapName == "proving_ground");
            CHECK(client.welcome().contentHash == d.hash);
            up.send(now, client.start(d.map), true);
        }
        if (client.state() == ClientSession::State::Playing) {
            sim::TankInput input;
            if (now < 200) {
                input.forward = 1.0f;
                input.turn = now < 100 ? 0.4f : -0.2f;
                input.aimYaw = 0.01f * static_cast<float>(now);
                input.fire = now % 30 == 0;
            }
            up.send(now, client.tick(input), false);
        }

        room.tick();
        for (auto& packet : room.takeOutgoing())
            down.send(now, std::move(packet.bytes), packet.reliable);
        client.advanceTime(kDt);
        if (now > 60 && now < 300)
            maxCorrection = std::max(maxCorrection, client.stats().lastCorrection);
    }

    REQUIRE(client.state() == ClientSession::State::Playing);
    CHECK(up.dropped > 0);
    CHECK(down.dropped > 0);
    const ClientStats stats = client.stats();
    CHECK(stats.snapshotsReceived > 150);
    CHECK(stats.pendingInputs < 20);

    const sim::Tank* server = room.world().findTank(client.localTankId());
    const sim::Tank* predicted = client.predictedTank();
    REQUIRE(server);
    REQUIRE(predicted);
    // After inputs stop, prediction and the authoritative state agree.
    CHECK(glm::distance(predicted->position, server->position) < 0.01f);
    CHECK(predicted->hullYaw == doctest::Approx(server->hullYaw).epsilon(0.001));
    // Corrections stay small: replaying the same inputs gives the same result.
    MESSAGE("largest correction: " << maxCorrection << " m");
    CHECK(maxCorrection < 1.0f);

    // The view contains the local tank and the bot.
    const ClientView view = client.view(1.0f);
    CHECK(view.tanks.size() == 2);
}

TEST_CASE("Your own projectiles are drawn ahead of your muzzle, not behind it")
{
    // A chain gun on a tank driving forward: the drawn tank is predicted ahead of
    // the server, so its projectiles must be drawn on that timeline too.
    const GameData& d = gameData();
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});
    net::Hello hello = makeHello();
    hello.loadout.main = "chaingun";
    ClientSession client(d.defs, hello);

    FakeLink up(3, 0); // ~50 ms each way
    FakeLink down(3, 0);
    constexpr std::uint32_t kClientId = 9;
    room.onConnect(kClientId);
    up.send(0, client.helloPacket(), true);

    int seen = 0;
    float worst = 0.0f; // most negative distance along the barrel
    for (int now = 0; now < 300; ++now) {
        up.deliver(now, [&](const auto& bytes) { room.onPacket(kClientId, bytes); });
        down.deliver(now, [&](const auto& bytes) { client.onPacket(bytes); });
        if (client.state() == ClientSession::State::Welcomed)
            up.send(now, client.start(d.map), true);
        if (client.state() == ClientSession::State::Playing) {
            sim::TankInput input;
            input.forward = 1.0f;
            if (const sim::Tank* me = client.predictedTank()) {
                input.aimYaw = me->hullYaw;
                input.fire = now > 60;
            }
            up.send(now, client.tick(input), false);
        }
        room.tick();
        for (auto& packet : room.takeOutgoing())
            down.send(now, std::move(packet.bytes), packet.reliable);
        client.advanceTime(kDt);

        for (const float alpha : {0.0f, 0.5f, 1.0f}) {
            const ClientView view = client.view(alpha);
            const auto me = std::find_if(view.tanks.begin(), view.tanks.end(),
                                         [&](const sim::Tank& t) { return t.id == client.localTankId(); });
            if (me == view.tanks.end() || !me->alive)
                continue;
            for (const sim::Projectile& p : view.projectiles) {
                if (p.owner != client.localTankId())
                    continue;
                ++seen;
                worst = std::min(worst, glm::dot(p.position - me->muzzle(), me->aimDirection()));
            }
        }
    }
    MESSAGE(seen, " own projectiles drawn; furthest behind the muzzle: ", -worst, " m");
    CHECK(seen > 100);
    CHECK(worst > -0.5f);
}

TEST_CASE("Bots drive and shoot without a human")
{
    const GameData& d = gameData();
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash, 2});
    // Every role preset and starter build.
    for (const char* build : {"scout", "support", "sniper", "tank", "light", "medium", "heavy", "medium"})
        REQUIRE(room.addBot(build) != 0);
    CHECK(room.addBot("hovercraft") == 0);

    int shots = 0;
    for (int i = 0; i < 60 * 20; ++i) {
        room.tick();
        for (const sim::SimEvent& e : room.world().events())
            shots += e.type == sim::SimEvent::Type::ShotFired;
    }
    CHECK(room.world().tanks().size() == 8);
    CHECK(shots > 0);
    int teams[2] = {0, 0};
    for (const sim::Tank& t : room.world().tanks())
        ++teams[t.team];
    CHECK(teams[0] == 4);
    CHECK(teams[1] == 4);
}

namespace {

// A client by hand in a room: Hello, Ready, its tank id.
std::uint32_t enter(ServerRoom& room, std::uint32_t id, net::Hello hello)
{
    room.onConnect(id);
    room.onPacket(id, net::encode(hello));
    room.onPacket(id, net::encode(net::Ready{}));
    return room.tankOf(id);
}

void sendInput(ServerRoom& room, std::uint32_t id, std::uint32_t seq, const sim::TankInput& input,
               std::uint32_t viewTick)
{
    net::InputMessage msg;
    msg.firstSeq = seq;
    msg.viewTick = viewTick;
    msg.frames.push_back(quantize(input));
    room.onPacket(id, net::encode(msg));
}

} // namespace

TEST_CASE("Lag compensation reaches back as far as the connection explains, and no further")
{
    CHECK(allowedRewind({0, 0, 0}) < sim::kMaxRewindTicks);
    CHECK(allowedRewind({100, 0, 0}) > allowedRewind({0, 0, 0}));
    CHECK(allowedRewind({100000, 100000, 0}) == sim::kMaxRewindTicks);

    // What an honest client says it sees is always within it.
    const GameData& d = gameData();
    for (const int delay : {0, 1, 3}) { // ticks each way
        CAPTURE(delay);
        ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});
        ClientSession client(d.defs, makeHello());
        FakeLink up(delay, 5), down(delay, 5);
        room.onConnect(1);
        up.send(0, client.helloPacket(), true);
        std::uint32_t most = 0;
        for (int now = 0; now < 600; ++now) {
            up.deliver(now, [&](const auto& bytes) {
                const auto input = net::decodeInput(bytes);
                const auto tick = static_cast<std::uint32_t>(room.world().tickCount());
                if (input && now > 120)
                    most = std::max(most, tick - std::min(tick, input->viewTick));
                room.onPacket(1, bytes);
            });
            down.deliver(now, [&](const auto& bytes) { client.onPacket(bytes); });
            if (client.state() == ClientSession::State::Welcomed)
                up.send(now, client.start(d.map), true);
            if (client.state() == ClientSession::State::Playing)
                up.send(now, client.tick({}), false);
            room.tick();
            for (auto& packet : room.takeOutgoing())
                down.send(now, std::move(packet.bytes), packet.reliable);
            client.advanceTime(kDt);
        }
        REQUIRE(most > 0);
        CHECK(most <= allowedRewind({static_cast<std::uint32_t>(2 * delay * 1000 / 60), 0, 0}));
    }

    // One that claims to see far into the past gets only that much.
    ServerRoom room(d.defs, d.map, {"proving_ground", d.hash});
    const std::uint32_t tankId = enter(room, 1, makeHello());
    REQUIRE(tankId != 0);
    for (int i = 0; i < 120; ++i)
        room.tick();
    room.setLink(1, {20, 0, 0});
    sim::TankInput fire;
    fire.fire = true;
    fire.aimPitch = 0.3f; // over everything
    sendInput(room, 1, 1, fire, 5);
    room.tick();
    REQUIRE_FALSE(room.world().projectiles().empty());
    CHECK(room.world().projectiles()[0].rewindTicks == allowedRewind({20, 0, 0}));
}

TEST_CASE("Leaving a room mid-fight costs the life, and coming back doesn't skip the respawn")
{
    const GameData& d = gameData();
    RoomConfig config{"proving_ground", d.hash};
    config.teams = 1;
    config.mode = sim::GameMode::FreeForAll;
    ServerRoom room(d.defs, d.map, config);
    net::Hello sniper = makeHello();
    sniper.loadout.main = "laser";
    const std::uint32_t shooter = enter(room, 1, sniper);
    net::Hello heavy = makeHello("heavy");
    heavy.loadout.main = "cannon";
    const std::uint32_t victim = enter(room, 2, heavy);
    REQUIRE(shooter != 0);
    REQUIRE(victim != 0);
    for (int i = 0; i < 5; ++i)
        room.tick();

    // Side by side in the open, the shooter aiming at the victim.
    auto& world = const_cast<sim::World&>(room.world());
    const glm::vec3 at = world.findTank(shooter)->position;
    world.setTankState(victim, at + glm::vec3(0.0f, 0.0f, 8.0f), 0.0f);
    room.tick();
    const glm::vec3 to = world.findTank(victim)->hitbox().center() - world.findTank(shooter)->turretPivot();
    sim::TankInput fire;
    fire.aimYaw = std::atan2(to.x, to.z);
    fire.aimPitch = std::atan2(to.y, std::sqrt(to.x * to.x + to.z * to.z));
    fire.fire = true;
    sendInput(room, 1, 1, fire, static_cast<std::uint32_t>(world.tickCount()));
    room.tick();
    REQUIRE(world.findTank(victim)->hitPoints < world.findTank(victim)->stats.maxHitPoints);

    room.onDisconnect(2);
    CHECK(world.findTank(victim) == nullptr);
    CHECK(world.findTank(shooter)->kills == 1);

    // Back at once: destroyed still, until the respawn time is up.
    const std::uint32_t again = enter(room, 2, heavy);
    REQUIRE(world.findTank(again));
    CHECK_FALSE(world.findTank(again)->alive);
    for (int i = 0; i < 9 * 60; ++i)
        room.tick();
    CHECK_FALSE(world.findTank(again)->alive);
    for (int i = 0; i < 70; ++i)
        room.tick();
    CHECK(world.findTank(again)->alive);

    // Left in peace, nothing is held against anyone.
    room.onDisconnect(1);
    const std::uint32_t back = enter(room, 1, sniper);
    CHECK(world.findTank(back)->alive);
}
