// Movers and triggers: poses as functions of time, riding, pushing, never
// crushing, trigger zones with team filters, the compiled format, snapshots,
// and client prediction on a moving platform.

#include "core/Json.h"
#include "core/Paths.h"
#include "game/ClientSession.h"
#include "game/ServerRoom.h"
#include "game/Snapshot.h"
#include "net/Net.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/MapBinary.h"
#include "sim/World.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>

using namespace tg;
using namespace tg::sim;

namespace
{

constexpr float DT = 1.0f / 60.0f;

const Defs& GetDefs()
{
    static const Defs d = []
    {
        const auto dir = FindDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto loaded = LoadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

Json Key(float time, glm::vec3 p = glm::vec3(0.0f), float yaw = 0.0f)
{
    return {{"time", time}, {"position", {p.x, p.y, p.z}}, {"yaw", yaw}};
}

Json Box(glm::vec3 p, glm::vec3 size, float yaw = 0.0f, Guid id = Guid::Generate())
{
    return {{"id", id},
            {"transform", {{"position", {p.x, p.y, p.z}}, {"yaw", yaw}}},
            {"shape", {{"type", "box"}, {"size", {size.x, size.y, size.z}}}}};
}

Json MakeMover(Json entity, const std::string& mode, Json path, float hold = 2.0f)
{
    entity["mover"] = {{"mode", mode}, {"path", std::move(path)}, {"hold", hold}};
    return entity;
}

Json Trigger(glm::vec3 p, glm::vec3 size, int team, std::vector<Guid> movers)
{
    Json ids = Json::array();
    for (const Guid& g : movers)
    {
        ids.push_back(g.ToString());
    }
    return {{"id", Guid::Generate()},
            {"name", "trigger"},
            {"transform", {{"position", {p.x, p.y, p.z}}, {"yaw", 0}}},
            {"trigger", {{"size", {size.x, size.y, size.z}}, {"team", team}, {"movers", ids}}}};
}

Json Spawn(glm::vec3 p, int team = 0)
{
    return {{"id", Guid::Generate()},
            {"transform", {{"position", {p.x, p.y, p.z}}, {"yaw", 0}}},
            {"spawn", {{"team", team}, {"radius", 0}}}};
}

Map MakeMap(Json entities)
{
    entities.push_back(Spawn({0, 0, -80}));
    std::string error;
    auto map = ParseMap({{"format", 2}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

std::uint32_t Place(World& world, glm::vec3 pos, int team = 0)
{
    const std::uint32_t id = world.AddTank(Loadout{"medium", "blaster", "", {}, ""}, team);
    REQUIRE(id != 0);
    world.SetTankState(id, pos, 0.0f);
    return id;
}

void Idle(World& world, int ticks)
{
    for (int i = 0; i < ticks; ++i)
    {
        world.Step(DT);
    }
}

struct Link
{
    Link(int delayTicks, int lossPercent) : delay(delayTicks), loss(lossPercent)
    {
    }
    int delay;
    int loss;
    std::uint32_t rng = 99;
    std::deque<std::pair<int, std::vector<std::uint8_t>>> queue;
    void Send(int now, std::vector<std::uint8_t> bytes, bool reliable)
    {
        rng = rng * 1664525u + 1013904223u;
        if (!reliable && static_cast<int>((rng >> 8) % 100) < loss)
        {
            return;
        }
        queue.push_back({now + delay, std::move(bytes)});
    }
    template <class Fn>
    void Deliver(int now, Fn&& fn)
    {
        while (!queue.empty() && queue.front().first <= now)
        {
            fn(queue.front().second);
            queue.pop_front();
        }
    }
};

} // namespace

TEST_CASE("Mover poses are functions of the tick")
{
    // 2 s path: up 4 m by 1 s, then 4 m along +x (in the entity's frame) by 2 s.
    const Map map = MakeMap(Json::array({
        MakeMover(Box({10, 0, 0}, {4, 1, 4}, 90.0f), "loop",
                  Json::array({Key(0), Key(1, {0, 4, 0}), Key(2, {4, 4, 0}, 90)})),
        MakeMover(Box({-10, 0, 0}, {4, 1, 4}), "pingpong", Json::array({Key(0), Key(2, {0, 6, 0})})),
        MakeMover(Box({0, 0, 20}, {4, 4, 1}), "triggered", Json::array({Key(0), Key(1, {0, 4, 0})}), 0.5f),
    }));
    World world(GetDefs(), map);
    REQUIRE(world.Movers().size() == 3);
    const Mover& loop = world.Movers()[0];
    const Mover& ping = world.Movers()[1];
    const Mover& door = world.Movers()[2];
    CHECK(loop.pathTicks == 120);
    CHECK(door.holdTicks == 30);
    CHECK(door.CycleTicks() == 150);

    // Loop: halfway up at 30 ticks; at 90 halfway along local +x, which the
    // entity's 90° yaw turns to world +x... RotateY(+x, 90°) is -z.
    CHECK(loop.PoseAt(30).offset.y == doctest::Approx(2.0f));
    const MoverPose along = loop.PoseAt(90);
    CHECK(along.offset.y == doctest::Approx(4.0f));
    const glm::vec3 local = RotateY({2, 0, 0}, glm::radians(90.0f));
    CHECK(along.offset.x == doctest::Approx(local.x).epsilon(1e-4));
    CHECK(along.offset.z == doctest::Approx(local.z).epsilon(1e-4));
    CHECK(along.yaw == doctest::Approx(glm::radians(45.0f)));
    CHECK(loop.PoseAt(120) == loop.PoseAt(0)); // wraps
    CHECK(loop.PoseAt(150).offset.y == doctest::Approx(2.0f));

    // Ping-pong: up over 2 s, down over the next 2.
    CHECK(ping.PoseAt(60).offset.y == doctest::Approx(3.0f));
    CHECK(ping.PoseAt(120).offset.y == doctest::Approx(6.0f));
    CHECK(ping.PoseAt(180).offset.y == doctest::Approx(3.0f));
    CHECK(ping.PoseAt(240).offset.y == doctest::Approx(0.0f).epsilon(1e-5));
    // Fractional ticks for drawing.
    CHECK(ping.PoseAt(30.5).offset.y == doctest::Approx(6.0f * 30.5f / 120.0f));

    // Triggered: at rest until started.
    CHECK_FALSE(door.state.running);
    CHECK(door.PoseAt(1000) == MoverPose{});

    // The solids follow the world's clock.
    Idle(world, 30);
    CHECK(world.Solids()[0].shape.base.y == doctest::Approx(2.0f));
    CHECK(world.SolidShapeAt(0, 15.0).base.y == doctest::Approx(1.0f));
    CHECK(world.Solids()[2].shape.base == glm::vec3(0, 0, 20));
}

TEST_CASE("Tanks ride lifts and turntables")
{
    const Map map = MakeMap(Json::array({
        MakeMover(Box({0, 0, 0}, {8, 1, 8}), "pingpong", Json::array({Key(0), Key(2, {0, 6, 0})})),
        MakeMover(Box({30, 0, 0}, {10, 1, 10}), "loop", Json::array({Key(0), Key(4, {0, 0, 0}, 360)})),
    }));
    World world(GetDefs(), map);
    const std::uint32_t rider = Place(world, {0, 1, 0});
    const std::uint32_t spinner = Place(world, {33, 1, 0});
    Idle(world, 2);
    REQUIRE(world.FindTank(rider)->grounded);

    // Up the lift: on top of it the whole way.
    for (int i = 0; i < 118; ++i)
    {
        world.Step(DT);
        const float top = world.Solids()[0].shape.Top();
        CHECK(world.FindTank(rider)->position.y == doctest::Approx(top).epsilon(0.01));
    }
    CHECK(world.FindTank(rider)->position.y == doctest::Approx(7.0f).epsilon(0.01));
    // And down again.
    Idle(world, 120);
    CHECK(world.FindTank(rider)->position.y == doctest::Approx(1.0f).epsilon(0.01));

    // The turntable carried the other tank round its centre and turned it too.
    const Tank* t = world.FindTank(spinner);
    const float r = glm::distance(glm::vec2(t->position.x, t->position.z), glm::vec2(30, 0));
    CHECK(r == doctest::Approx(3.0f).epsilon(0.02));
    const float turned = world.Movers()[1].PoseAt(static_cast<double>(world.TickCount())).yaw;
    const glm::vec3 expect = glm::vec3(30, 1, 0) + RotateY({3, 0, 0}, turned);
    CHECK(glm::distance(t->position, expect) < 0.1f);
}

TEST_CASE("Movers push tanks and stop rather than crush them")
{
    // A wall sliding 20 m along +x over 2 s, a fixed wall 14 m ahead of it.
    const Guid slider = Guid::Generate();
    const Map map = MakeMap(Json::array({
        MakeMover(Box({-10, 0, 0}, {2, 4, 10}, 0.0f, slider), "pingpong", Json::array({Key(0), Key(2, {20, 0, 0})})),
        Box({6, 0, 0}, {2, 4, 10}),
    }));
    World world(GetDefs(), map);
    const std::uint32_t id = Place(world, {-4, 0, 0});
    const float radius = world.FindTank(id)->chassis->collisionRadius;

    bool pushed = false;
    bool blocked = false;
    for (int i = 0; i < 240; ++i)
    {
        world.Step(DT);
        const Tank* t = world.FindTank(id);
        const CollisionShape& wall = world.Solids()[0].shape;
        // Never inside the mover, never inside the fixed wall.
        CHECK_FALSE(CircleOverlapsShape({t->position.x, t->position.z}, radius, wall, 0.05f));
        CHECK(t->position.x <= 5.0f - radius + 0.05f);
        pushed = pushed || t->position.x > -3.5f;
        blocked = blocked || world.Movers()[0].blocked;
    }
    CHECK(pushed);
    CHECK(blocked);
    CHECK(world.FindTank(id)->alive); // squeezed, not crushed
    // Held up, the mover is behind its clock by the ticks it waited.
    CHECK(world.Movers()[0].state.startTick > 0);

    // With the tank out of the way it carries on.
    world.SetTankState(id, {0, 0, 60}, 0.0f);
    const std::uint32_t start = world.Movers()[0].state.startTick;
    Idle(world, 240);
    CHECK(world.Movers()[0].state.startTick == start);
}

TEST_CASE("Triggers open doors for their team and raise enter and leave events")
{
    const Guid door = Guid::Generate();
    const Map map = MakeMap(Json::array({
        MakeMover(Box({0, 0, 0}, {6, 4, 1}, 0.0f, door), "triggered", Json::array({Key(0), Key(1, {0, 5, 0})}), 1.0f),
        Trigger({0, 0, -6}, {6, 3, 6}, 1, {door}),
    }));
    World world(GetDefs(), map);
    REQUIRE(world.Triggers().size() == 1);
    REQUIRE(world.Triggers()[0].movers == std::vector<std::uint32_t>{0});

    // The wrong team: nothing.
    const std::uint32_t red = Place(world, {0, 0, -6}, 0);
    Idle(world, 30);
    CHECK_FALSE(world.Movers()[0].state.running);
    CHECK(world.Solids()[0].shape.base.y == 0.0f);
    world.SetTankState(red, {50, 0, 50}, 0.0f);

    // The right team: the door opens while it's inside.
    const std::uint32_t blue = Place(world, {0, 0, -6}, 1);
    world.Step(DT);
    bool entered = false;
    for (const SimEvent& e : world.Events())
    {
        entered = entered || (e.type == SimEvent::Type::TRIGGER_ENTERED && e.a == blue && e.index == 0);
    }
    CHECK(entered);
    CHECK(world.Movers()[0].state.running);
    Idle(world, 60);
    CHECK(world.Solids()[0].shape.base.y == doctest::Approx(5.0f));
    // Staying in the zone holds it open past its hold time.
    Idle(world, 180);
    CHECK(world.Solids()[0].shape.base.y == doctest::Approx(5.0f));

    // Leaving: an event, then it closes after the hold and the trip down.
    world.SetTankState(blue, {-50, 0, 50}, 0.0f);
    world.Step(DT);
    bool left = false;
    for (const SimEvent& e : world.Events())
    {
        left = left || (e.type == SimEvent::Type::TRIGGER_LEFT && e.a == blue);
    }
    CHECK(left);
    Idle(world, 50);
    CHECK(world.Solids()[0].shape.base.y == doctest::Approx(5.0f));
    Idle(world, 80);
    CHECK(world.Solids()[0].shape.base.y == doctest::Approx(0.0f));
    CHECK_FALSE(world.Movers()[0].state.running);

    // Coming back while it closes opens it again from where it is.
    world.SetTankState(blue, {0, 0, -6}, 0.0f);
    Idle(world, 1);
    const std::uint32_t tank = blue;
    world.SetTankState(tank, {-50, 0, 50}, 0.0f);
    Idle(world, 60 + 60 + 30); // up, held, halfway down
    const float halfway = world.Solids()[0].shape.base.y;
    CHECK(halfway == doctest::Approx(2.5f).epsilon(0.05));
    world.SetTankState(tank, {0, 0, -6}, 0.0f);
    Idle(world, 1);
    CHECK(world.Solids()[0].shape.base.y > halfway);
}

TEST_CASE("Movers and triggers in the map format")
{
    const Guid door = Guid::Generate();
    Json entities = Json::array({
        MakeMover(Box({0, 0, 0}, {6, 4, 1}, 0.0f, door), "triggered", Json::array({Key(0), Key(1.5f, {0, 5, 0}, 10)}),
                  3),
        MakeMover(Box({20, 0, 0}, {6, 1, 6}), "loop", Json::array({Key(0), Key(2, {0, 3, 0})})),
        Trigger({0, 0, -6}, {6, 3, 6}, -1, {door}),
        Spawn({0, 0, -80}),
    });
    std::string error;
    const auto map = ParseMap({{"format", 2}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);
    REQUIRE(map->entities[0].mover);
    CHECK(map->entities[0].mover->mode == MoverMode::TRIGGERED);
    CHECK(map->entities[0].mover->hold == 3.0f);
    REQUIRE(map->entities[2].trigger);
    CHECK(map->entities[2].trigger->movers == std::vector<Guid>{door});

    // Compiled and back, the same.
    const auto bytes = EncodeMap(*map);
    const auto decoded = DecodeMap(bytes, &error);
    REQUIRE_MESSAGE(decoded, error);
    REQUIRE(decoded->entities[0].mover);
    CHECK(decoded->entities[0].mover->path == map->entities[0].mover->path);
    CHECK(decoded->entities[0].mover->mode == MoverMode::TRIGGERED);
    CHECK(decoded->entities[1].mover->mode == MoverMode::LOOP);
    REQUIRE(decoded->entities[2].trigger);
    CHECK(decoded->entities[2].trigger->team == -1);
    CHECK(decoded->entities[2].trigger->movers == std::vector<Guid>{door});
    CHECK(EncodeMap(*decoded) == bytes);

    // Bad ones are refused.
    const auto refused = [&](const Json& bad, const char* why)
    {
        Json list = Json::array({bad, Spawn({0, 0, -80})});
        std::string e;
        INFO(why);
        CHECK_FALSE(ParseMap({{"format", 2}, {"size", {200, 200}}, {"entities", list}}, &e));
        return e;
    };
    refused(MakeMover(Box({0, 0, 0}, {1, 1, 1}), "spin", Json::array({Key(0), Key(1)})), "unknown mode");
    refused(MakeMover(Box({0, 0, 0}, {1, 1, 1}), "loop", Json::array({Key(0)})), "one key");
    refused(MakeMover(Box({0, 0, 0}, {1, 1, 1}), "loop", Json::array({Key(0, {1, 0, 0}), Key(1)})), "not at rest");
    refused(MakeMover(Box({0, 0, 0}, {1, 1, 1}), "loop", Json::array({Key(0), Key(2), Key(1)})), "times go back");
    refused(MakeMover(Box({0, 0, 0}, {1, 1, 1}), "loop", Json::array({Key(0), Key(900)})), "too long");
    Json bare = {{"id", Guid::Generate()}, {"transform", {{"position", {0, 0, 0}}}}};
    refused(MakeMover(bare, "loop", Json::array({Key(0), Key(1)})), "nothing to move");
    refused(Trigger({0, 0, 0}, {1, 1, 1}, -1, {Guid::Generate()}), "no such mover");
    refused(Trigger({0, 0, 0}, {1, 1, 1}, 7, {door}), "bad team");
    {
        // A trigger naming a mover that isn't triggered.
        const Guid loop = Guid::Generate();
        Json list = Json::array({MakeMover(Box({0, 0, 0}, {1, 1, 1}, 0, loop), "loop", Json::array({Key(0), Key(1)})),
                                 Trigger({0, 0, 5}, {1, 1, 1}, -1, {loop}), Spawn({0, 0, -80})});
        std::string e;
        CHECK_FALSE(ParseMap({{"format", 2}, {"size", {200, 200}}, {"entities", list}}, &e));
        CHECK(e.find("not a triggered mover") != std::string::npos);
    }
    // Compiled maps are validated too: a corrupt mode byte is refused.
    Map hostile = *map;
    hostile.entities[0].mover->mode = static_cast<MoverMode>(9);
    CHECK_FALSE(DecodeMap(EncodeMap(hostile), &error));
}

TEST_CASE("Snapshots carry mover state; prediction rides a lift with the server")
{
    // A lift that never stops (thin enough to drive onto at the bottom), a
    // spawn beside it facing it, and a door that opens while someone is on it.
    const Guid door = Guid::Generate();
    Json entities = Json::array({
        MakeMover(Box({0, 0, 0}, {10, 0.3f, 10}), "pingpong", Json::array({Key(0), Key(3, {0, 5, 0}, 45)})),
        MakeMover(Box({0, 0, 40}, {6, 4, 1}, 0.0f, door), "triggered", Json::array({Key(0), Key(1, {0, 5, 0})}), 1.0f),
        Trigger({0, 0, 0}, {10, 12, 10}, -1, {door}),
    });
    for (int team = 0; team < 2; ++team)
    {
        Json s = Spawn({0, 0, 12}, team);
        s["transform"]["yaw"] = 180;
        entities.push_back(s);
    }
    std::string error;
    const auto map = ParseMap({{"format", 2}, {"size", {200, 200}}, {"entities", entities}}, &error);
    REQUIRE_MESSAGE(map, error);

    // Snapshot encoding: full and delta, mover state included.
    {
        World world(GetDefs(), *map);
        Place(world, {0, 0.3f, 0});
        Idle(world, 5);
        const game::WorldSnapshot a = game::CaptureSnapshot(world, {});
        REQUIRE(a.movers.size() == 2);
        CHECK(a.movers[1].running); // the tank stands in the trigger
        game::SnapshotHeader header;
        header.tick = static_cast<std::uint32_t>(a.tick);
        const auto full = game::EncodeSnapshot(header, a, nullptr);
        const auto back = game::DecodeSnapshot(full, nullptr, GetDefs());
        REQUIRE(back);
        CHECK(back->movers == a.movers);
        Idle(world, 300);
        const game::WorldSnapshot b = game::CaptureSnapshot(world, {});
        header.tick = static_cast<std::uint32_t>(b.tick);
        header.baselineTick = static_cast<std::uint32_t>(a.tick);
        const auto delta = game::EncodeSnapshot(header, b, &a);
        const auto back2 = game::DecodeSnapshot(delta, &a, GetDefs());
        REQUIRE(back2);
        CHECK(back2->movers == b.movers);
    }

    // A client on a lossy link drives about on the moving lift.
    game::RoomConfig config;
    config.mapName = "lifts";
    game::ServerRoom room(GetDefs(), *map, config);
    net::Hello hello;
    hello.protocolVersion = net::PROTOCOL_VERSION;
    hello.playerName = "tester";
    hello.loadout.chassis = "medium";
    hello.loadout.main = "blaster";
    game::ClientSession client(GetDefs(), hello);

    Link up(5, 5);
    Link down(5, 5);
    room.OnConnect(3);
    up.Send(0, client.HelloPacket(), true);

    float maxCorrection = 0.0f;
    float highest = 0.0f;
    bool aboard = false;
    std::map<std::uint64_t, glm::vec3> serverAt, predictedAt; // after the inputs stop
    for (int now = 0; now < 900; ++now)
    {
        up.Deliver(now,
                   [&](const auto& bytes)
                   {
                       room.OnPacket(3, bytes);
                   });
        down.Deliver(now,
                     [&](const auto& bytes)
                     {
                         client.OnPacket(bytes);
                     });
        if (client.GetState() == game::ClientSession::State::WELCOMED)
        {
            up.Send(now, client.Start(*map), true);
        }
        if (client.GetState() == game::ClientSession::State::PLAYING)
        {
            // Drive onto the lift (waiting for it at the bottom), then turn about on it.
            sim::TankInput input;
            const Tank* me = client.PredictedTank();
            aboard = aboard || (me && me->position.z < 1.0f);
            if (me && now < 700)
            {
                if (!aboard)
                {
                    input.forward = 1.0f;
                }
                else
                {
                    input.turn = (now / 50) % 2 == 0 ? 0.6f : -0.6f;
                }
                input.aimYaw = me->hullYaw;
            }
            up.Send(now, client.Tick(input), false);
            if (now > 760 && client.PredictedTank())
            {
                predictedAt[client.PredictedTick()] = client.PredictedTank()->position;
            }
        }
        room.Tick();
        for (auto& packet : room.TakeOutgoing())
        {
            down.Send(now, std::move(packet.bytes), packet.reliable);
        }
        client.AdvanceTime(DT);
        if (now > 120)
        {
            maxCorrection = std::max(maxCorrection, client.Stats().lastCorrection);
        }
        if (const Tank* t = room.GetWorld().FindTank(client.LocalTankId()))
        {
            highest = std::max(highest, t->position.y);
            serverAt[room.GetWorld().TickCount()] = t->position;
        }
    }
    REQUIRE(client.GetState() == game::ClientSession::State::PLAYING);
    const Tank* server = room.GetWorld().FindTank(client.LocalTankId());
    const Tank* predicted = client.PredictedTank();
    REQUIRE(server);
    REQUIRE(predicted);
    MESSAGE("highest: " << highest << " m, largest correction: " << maxCorrection << " m");
    CHECK(highest > 4.0f); // it rode the lift up
    CHECK(maxCorrection < 0.5f);
    // Still riding with the inputs stopped, the prediction is where the server
    // has the tank at the same tick, as the lift carries and turns it.
    float worst = 0.0f;
    int compared = 0;
    for (const auto& [tick, p] : predictedAt)
    {
        if (const auto it = serverAt.find(tick); it != serverAt.end())
        {
            worst = std::max(worst, glm::distance(p, it->second));
            ++compared;
        }
    }
    MESSAGE(compared << " ticks compared, worst " << worst << " m");
    CHECK(compared > 60);
    CHECK(worst < 0.01f);
    // The client knows the door is open (someone's on the lift) as the server does.
    REQUIRE(client.GetWorld()->Movers().size() == 2);
    CHECK(client.GetWorld()->Movers()[1].state.running);
    CHECK(room.GetWorld().Solids()[1].shape.base.y == doctest::Approx(5.0f));
}

namespace
{

const Map& Gatehouse()
{
    static const Map map = []
    {
        const auto dir = FindDataDir();
        REQUIRE(dir);
        std::string error;
        auto compiled = CompileMapFile(*dir / "maps" / "gatehouse.json", &error);
        REQUIRE_MESSAGE(compiled, error);
        return compiled->map;
    }();
    return map;
}

void Drive(World& world, std::uint32_t id, float seconds)
{
    for (int i = 0; i < static_cast<int>(seconds * 60.0f); ++i)
    {
        TankInput input;
        input.forward = 1.0f;
        input.aimYaw = world.FindTank(id)->hullYaw;
        world.SetInput(id, input);
        world.Step(DT);
    }
}

} // namespace

TEST_CASE("Gatehouse: base doors open for their own team only")
{
    const Map& map = Gatehouse();
    // The red door is at x = -45; drive west at it from outside.
    for (int team : {0, 1})
    {
        World world(GetDefs(), map);
        const std::uint32_t id = Place(world, {-38, 0, 0}, team);
        world.SetTankState(id, {-38, 0, 0}, -glm::half_pi<float>());
        Drive(world, id, 4.0f);
        const float x = world.FindTank(id)->position.x;
        MESSAGE("team ", team, " reached x = ", x);
        if (team == 0)
        {
            CHECK(x < -48.0f); // through the door, in the yard
        }
        else
        {
            CHECK(x > -45.0f); // stopped at the closed door
        }
    }
}

TEST_CASE("Gatehouse: lifts take any team up to the rampart and the plateau")
{
    const Map& map = Gatehouse();
    World world(GetDefs(), map);

    // A blue tank on the red rampart lift: up 3.7 m, then off onto the rampart.
    const std::uint32_t raider = Place(world, {-51, 0.3f, 22}, 1);
    world.SetTankState(raider, {-51, 0.3f, 22}, glm::pi<float>());
    // A red tank on the centre plateau's north lift: up 6 m, then onto the plateau.
    const std::uint32_t climber = Place(world, {0, 0.3f, 9}, 0);
    world.SetTankState(climber, {0, 0.3f, 9}, glm::pi<float>());
    Idle(world, 200);
    CHECK(world.FindTank(raider)->position.y == doctest::Approx(4.0f).epsilon(0.01));
    CHECK(world.FindTank(climber)->position.y == doctest::Approx(6.3f).epsilon(0.01));
    // A third of a second at full speed: a few metres, onto the rampart (7 m deep) or plateau.
    Drive(world, raider, 0.35f);
    Drive(world, climber, 0.35f);
    const Tank* r = world.FindTank(raider);
    const Tank* c = world.FindTank(climber);
    MESSAGE("raider at ", r->position.x, ", ", r->position.y, ", ", r->position.z);
    MESSAGE("climber at ", c->position.x, ", ", c->position.y, ", ", c->position.z);
    CHECK(r->position.z < 18.5f);
    CHECK(r->position.y == doctest::Approx(4.0f).epsilon(0.01));
    CHECK(c->position.z < 5.5f);
    CHECK(c->position.y == doctest::Approx(6.3f).epsilon(0.01));

    // With nobody on them, both lifts come back down.
    Idle(world, 60 * 6);
    for (const Mover& m : world.Movers())
    {
        if (!m.state.running)
        {
            CHECK(world.Solids()[m.parts[0].solid].shape.base.y < 0.01f);
        }
    }
}

TEST_CASE("Bots play capture the flag on Gatehouse")
{
    const Map& map = Gatehouse();
    REQUIRE(game::CheckMapForMode(map, GameMode::CAPTURE_THE_FLAG, 2).empty());
    game::RoomConfig config;
    config.mapName = "gatehouse";
    config.mode = GameMode::CAPTURE_THE_FLAG;
    config.teams = 2;
    config.scoreLimit = 0;
    game::ServerRoom room(GetDefs(), map, config);
    for (int i = 0; i < 8; ++i)
    {
        REQUIRE(room.AddBot(i % 2 ? "light" : "medium") != 0);
    }
    int taken = 0, kills = 0, doors = 0, blockedTicks = 0;
    for (int tick = 0; tick < 60 * 180; ++tick)
    {
        room.Tick();
        for (const SimEvent& e : room.GetWorld().Events())
        {
            taken += e.type == SimEvent::Type::FLAG_TAKEN;
            kills += e.type == SimEvent::Type::TANK_DESTROYED;
            doors += e.type == SimEvent::Type::TRIGGER_ENTERED;
        }
        for (const Mover& m : room.GetWorld().Movers())
        {
            blockedTicks += m.blocked;
        }
    }
    MESSAGE("3 minutes of bot CTF on Gatehouse: ", taken, " flags taken, ", kills, " kills, ", doors,
            " trigger entries, ", blockedTicks, " blocked mover ticks");
    CHECK(kills > 0);
    CHECK(doors > 0);
}
