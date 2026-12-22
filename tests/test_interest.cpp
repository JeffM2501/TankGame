// Interest management: each client's snapshot holds only what it may know.

#include "core/Json.h"
#include "core/Paths.h"
#include "game/ClientSession.h"
#include "game/Interest.h"
#include "game/ServerRoom.h"
#include "game/Snapshot.h"
#include "net/Net.h"
#include "sim/Visibility.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <map>

using namespace tg;
using namespace tg::game;
using namespace tg::sim;

namespace {

constexpr float kDt = 1.0f / 60.0f;

const Defs& defs()
{
    static const Defs d = [] {
        const auto dir = findDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto loaded = loadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

// 200x200 arena, a tall wall across the middle (x -20..20, z -1..1).
Map arena()
{
    Json entities = Json::array({
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, -60}}, {"yaw", 0}}}, {"spawn", {{"team", 0}}}},
        {{"id", Guid::generate()}, {"transform", {{"position", {0, 0, 60}}, {"yaw", 180}}}, {"spawn", {{"team", 1}}}},
        {{"id", Guid::generate()},
         {"transform", {{"position", {0, 0, 0}}, {"yaw", 0}}},
         {"box", {{"size", {40, 8, 2}}}}},
    });
    std::string error;
    auto map = parseMap({{"format", 1}, {"name", "arena"}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

std::uint32_t place(World& world, int team, glm::vec3 pos, float yawDeg = 0.0f)
{
    const std::uint32_t id = world.addTank(Loadout{"medium", "blaster", "", {}, ""}, team);
    REQUIRE(id != 0);
    world.setTankState(id, pos, glm::radians(yawDeg));
    TankInput idle;
    idle.aimYaw = glm::radians(yawDeg);
    world.setInput(id, idle);
    return id;
}

const Tank& find(const WorldSnapshot& s, std::uint32_t id)
{
    const Tank* t = s.findTank(id);
    REQUIRE(t);
    return *t;
}

} // namespace

TEST_CASE("A client's snapshot hides enemies it can't see")
{
    WorldRules rules;
    rules.teams = 2;
    World world(defs(), arena(), rules);
    const std::uint32_t me = place(world, 0, {0, 0, -20});
    const std::uint32_t mate = place(world, 0, {0, 0, -60});
    const std::uint32_t seen = place(world, 1, {60, 0, 20}, 180);
    const std::uint32_t hidden = place(world, 1, {0, 0, 45}, 180);
    for (int i = 0; i < 5; ++i)
        world.step(kDt);

    // The hidden enemy and my teammate fire; my teammate is shot down out of my sight.
    TankInput fire;
    fire.aimYaw = glm::pi<float>() * 0.5f; // along +x, behind the wall
    fire.fire = true;
    world.setInput(hidden, fire);
    world.setInput(mate, fire);
    world.step(kDt);
    std::vector<SimEvent> events(world.events().begin(), world.events().end());
    events.push_back({SimEvent::Type::TankDestroyed, hidden, seen, 0, 0.0f, world.findTank(hidden)->position});
    REQUIRE(world.projectiles().size() == 2);

    Visibility vis;
    vis.update(world, events, 1.0f / 30.0f);
    const WorldSnapshot full = captureSnapshot(world, events);
    const WorldSnapshot mine = filterSnapshot(full, world, vis, me);

    REQUIRE(mine.tanks.size() == 4); // the whole roster
    const Tank& self = find(mine, me);
    CHECK_FALSE(self.hidden);
    CHECK(self.charge == world.findTank(me)->charge); // my own private stats
    CHECK(self.charge > 0.0f);

    const Tank& m = find(mine, mate);
    CHECK_FALSE(m.hidden);
    CHECK(m.position == world.findTank(mate)->position);
    CHECK(m.charge == 0.0f); // nobody else's capacitor

    const Tank& s = find(mine, seen);
    CHECK_FALSE(s.hidden);
    CHECK(s.position == world.findTank(seen)->position);
    CHECK(s.hitPoints == world.findTank(seen)->hitPoints);
    CHECK(s.charge == 0.0f);
    CHECK(s.cooldown == std::array<float, 2>{0.0f, 0.0f});

    const Tank& h = find(mine, hidden);
    CHECK(h.hidden);
    CHECK(h.alive);
    CHECK(h.name == world.findTank(hidden)->name);
    CHECK(h.team == 1);
    CHECK(h.loadout == world.findTank(hidden)->loadout);
    CHECK(h.position == glm::vec3(0.0f));
    CHECK(h.hitPoints == 0.0f);
    CHECK(h.aimYaw == 0.0f);

    // Projectiles: my team's, not the hidden enemy's behind the wall.
    REQUIRE(mine.projectiles.size() == 1);
    CHECK(mine.projectiles[0].owner == mate);

    // Events: the hidden enemy's shot is out of sight and out of earshot (65 m);
    // its death reaches the kill list without its position.
    bool hiddenShot = false, mateShot = false;
    const SimEvent* kill = nullptr;
    for (const SimEvent& e : mine.events) {
        hiddenShot |= e.type == SimEvent::Type::ShotFired && e.a == hidden;
        mateShot |= e.type == SimEvent::Type::ShotFired && e.a == mate;
        if (e.type == SimEvent::Type::TankDestroyed)
            kill = &e;
    }
    CHECK_FALSE(hiddenShot);
    CHECK(mateShot);
    REQUIRE(kill);
    CHECK(kill->index == SimEvent::kUnseen);
    CHECK(kill->position == glm::vec3(0.0f));

    // The same snapshot, filtered for the hidden enemy, sees me.
    const WorldSnapshot theirs = filterSnapshot(full, world, vis, hidden);
    CHECK(find(theirs, me).hidden);
    CHECK_FALSE(find(theirs, seen).hidden);

    // Hidden roster entries survive the wire, deltas included.
    const auto bytes = encodeSnapshot({mine.tick, 0, 0}, mine, nullptr);
    const auto back = decodeSnapshot(bytes, nullptr, defs());
    REQUIRE(back);
    CHECK(find(*back, hidden).hidden);
    CHECK_FALSE(find(*back, seen).hidden);
}

TEST_CASE("No packet a client receives leaks a hidden enemy (wall-hack test)")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    std::string error;
    const auto map = loadMapFile(*dir / "maps" / "twin_bases.json", &error);
    REQUIRE_MESSAGE(map, error);
    RoomConfig config;
    config.mapName = "twin_bases";
    config.mode = GameMode::CaptureTheFlag;
    ServerRoom room(defs(), *map, config);
    for (int i = 0; i < 7; ++i)
        REQUIRE(room.addBot("medium") != 0);

    net::Hello hello;
    hello.protocolVersion = net::kProtocolVersion;
    hello.playerName = "watcher";
    hello.loadout = {"medium", "blaster", "", {}, ""};
    ClientSession client(defs(), hello);
    constexpr std::uint32_t kClientId = 3;
    room.onConnect(kClientId);
    room.onPacket(kClientId, client.helloPacket());

    std::map<std::uint32_t, WorldSnapshot> decoded; // what a modified client could read
    int hiddenEntries = 0, visibleEnemies = 0, enemyShots = 0, snapshots = 0;
    for (int now = 0; now < 60 * 40; ++now) {
        if (client.state() == ClientSession::State::Welcomed)
            client.start(*map);
        if (client.state() == ClientSession::State::Playing) {
            TankInput input;
            input.forward = now % 600 < 300 ? 1.0f : -1.0f;
            input.turn = 0.3f;
            input.aimYaw = 0.01f * static_cast<float>(now);
            room.onPacket(kClientId, client.tick(input));
        }
        room.tick();
        const std::uint32_t me = room.tankOf(kClientId);
        const World& world = room.world();
        const Visibility& vis = room.visibility();
        for (auto& packet : room.takeOutgoing()) {
            if (const auto header = peekSnapshotHeader(packet.bytes)) {
                const WorldSnapshot* baseline = nullptr;
                if (header->baselineTick) {
                    const auto it = decoded.find(header->baselineTick);
                    REQUIRE(it != decoded.end());
                    baseline = &it->second;
                }
                auto snapshot = decodeSnapshot(packet.bytes, baseline, defs());
                REQUIRE(snapshot);
                ++snapshots;
                const Tank* self = world.findTank(me);
                REQUIRE(self);
                CHECK(snapshot->tanks.size() == world.tanks().size());
                for (const Tank& t : snapshot->tanks) {
                    if (t.id == me)
                        continue;
                    CHECK(t.charge == 0.0f);
                    CHECK(t.ammo == std::array<int, 2>{0, 0});
                    const bool enemy = world.isEnemy(self->team, me, t.team, t.id);
                    if (t.hidden) {
                        CHECK(enemy);
                        CHECK(t.position == glm::vec3(0.0f));
                        CHECK(t.velocity == glm::vec3(0.0f));
                        CHECK(t.hitPoints == 0.0f);
                        ++hiddenEntries;
                    } else if (enemy && t.alive) {
                        const std::uint8_t c = vis.contact(me, t.id);
                        CHECK((vis.visible(me, t.id) || (c & (kContactMarked | kContactSensed))));
                        ++visibleEnemies;
                    }
                }
                for (const Projectile& p : snapshot->projectiles) {
                    const Tank* owner = world.findTank(p.owner);
                    const bool ours = owner && !world.isEnemy(self->team, me, owner->team, owner->id);
                    CHECK((ours || vis.seesPoint(world, me, p.position)));
                }
                for (const SimEvent& e : snapshot->events) {
                    if (e.type != SimEvent::Type::ShotFired || e.a == 0)
                        continue;
                    const Tank* shooter = world.findTank(e.a);
                    if (!shooter || !world.isEnemy(self->team, me, shooter->team, shooter->id))
                        continue;
                    ++enemyShots;
                    CHECK((vis.visible(me, e.a) || vis.seesPoint(world, me, e.position) ||
                           hearsShot(self->position, e.position)));
                }
                decoded[snapshot->tick] = std::move(*snapshot);
                while (decoded.size() > 80)
                    decoded.erase(decoded.begin());
            }
            client.onPacket(packet.bytes);
        }
        client.advanceTime(kDt);
    }
    MESSAGE(snapshots, " snapshots: ", hiddenEntries, " hidden roster entries, ", visibleEnemies,
            " visible enemies, ", enemyShots, " enemy shots delivered");
    CHECK(snapshots > 1000);
    CHECK(hiddenEntries > 0);  // enemies were out of sight at times...
    CHECK(visibleEnemies > 0); // ...and in sight at others
    const ClientView view = client.view(1.0f);
    CHECK(view.tanks.size() == 8); // the client still lists everyone
}
