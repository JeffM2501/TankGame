// Script debugging (Phase 10 milestone 6): an editor attached to a room sees
// which nodes ran with their values, and pauses the room's scripts at
// breakpoints, then steps, steps over and continues. Driven in-process
// through the protocol, without the network.

#include "core/Paths.h"
#include "game/RoomManager.h"
#include "game/ScriptDebug.h"
#include "script/Debugger.h"
#include "script/Runtime.h"
#include "sim/Defs.h"
#include "sim/SimConfig.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace tg;
using namespace tg::game;
using Json = nlohmann::json;

namespace
{

const sim::Defs& GetDefs()
{
    static const sim::Defs d = []
    {
        const auto dir = FindDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto loaded = sim::LoadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

// Every tick: count = count + 1, then last = count.
const char* COUNTER = R"({
  "format": 1,
  "name": "Counter",
  "variables": [
    { "name": "count", "type": "int", "scope": "room" },
    { "name": "last", "type": "int", "scope": "room" }
  ],
  "nodes": [
    { "id": "tick", "type": "event.tick" },
    { "id": "seq", "type": "flow.sequence" },
    { "id": "current", "type": "var.get", "settings": { "variable": "count" } },
    { "id": "plus", "type": "math.add", "inputs": { "b": 1 } },
    { "id": "store", "type": "var.set", "settings": { "variable": "count" } },
    { "id": "mark", "type": "var.set", "settings": { "variable": "last" } }
  ],
  "links": [
    { "from": "tick.then", "to": "seq.exec" },
    { "from": "seq.then1", "to": "store.exec" },
    { "from": "current.value", "to": "plus.a" },
    { "from": "plus.result", "to": "store.value" },
    { "from": "seq.then2", "to": "mark.exec" },
    { "from": "current.value", "to": "mark.value" }
  ]
})";

struct Fixture
{
    std::filesystem::path script;
    RoomManager rooms;
    ScriptDebugService debug;
    double now = 0.0;

    Fixture() : rooms(GetDefs(), *FindDataDir()), debug(rooms, *FindDataDir())
    {
        script = std::filesystem::temp_directory_path() / "tg_debug_counter.json";
        std::ofstream(script) << COUNTER;
        RoomSpec spec;
        spec.name = "Debug";
        spec.mode = sim::GameMode::FREE_FOR_ALL;
        spec.bots = 2;
        spec.scripts = {script.string()};
        std::string error;
        REQUIRE_MESSAGE(rooms.AddRoom(spec, &error), error);
    }

    ServerRoom& GetRoom()
    {
        return rooms.FindRoom("Debug")->GetRoom();
    }
    const script::Runtime& GetRuntime()
    {
        return *GetRoom().GetWorld().ScriptRuntime();
    }
    int Count()
    {
        return GetRuntime().GetVariable(1, "count").i;
    }
    int Last()
    {
        return GetRuntime().GetVariable(1, "last").i;
    }

    std::vector<Json> Exchange(const Json& message)
    {
        debug.Handle(1, message);
        return Messages();
    }
    std::vector<Json> Messages()
    {
        std::vector<Json> out;
        for (auto& [client, m] : debug.TakeOutgoing())
        {
            CHECK(client == 1);
            out.push_back(std::move(m));
        }
        return out;
    }
    // Ticks the room, then lets the service catch up (as the server loop does).
    std::vector<Json> Tick(int n = 1)
    {
        for (int i = 0; i < n; ++i)
        {
            rooms.Tick();
        }
        now += 1.0;
        debug.Update(now);
        return Messages();
    }
    static const Json* Find(const std::vector<Json>& list, const std::string& type)
    {
        for (const Json& m : list)
        {
            if (m["type"] == type)
            {
                return &m;
            }
        }
        return nullptr;
    }
    std::string Attach()
    {
        debug.Connect(1);
        const auto hello = Exchange({{"type", "hello"}, {"version", SCRIPT_DEBUG_VERSION}});
        REQUIRE(Find(hello, "hello"));
        const auto attached = Exchange({{"type", "attach"}, {"room", "Debug"}});
        const Json* a = Find(attached, "attached");
        REQUIRE(a);
        REQUIRE((*a)["scripts"].size() == 2); // the mode's, then ours
        CHECK((*a)["scripts"][0]["key"] == "modes/ffa");
        return (*a)["scripts"][1]["key"].get<std::string>();
    }
};

std::string PinValue(const Json& pins, const std::string& name)
{
    for (const Json& p : pins)
    {
        if (p[0] == name)
        {
            return p[1].get<std::string>();
        }
    }
    return "?";
}

} // namespace

TEST_CASE("Script debugging: the trace says which nodes ran, how often, and their latest values")
{
    Fixture f;
    const std::string key = f.Attach();
    CHECK(key.find("tg_debug_counter") != std::string::npos);

    const auto rooms = f.Exchange({{"type", "rooms"}});
    REQUIRE(Fixture::Find(rooms, "rooms"));
    CHECK((*Fixture::Find(rooms, "rooms"))["rooms"][0]["name"] == "Debug");

    f.Tick(5); // the match starts, then ticks
    const auto out = f.Tick(3);
    const Json* trace = Fixture::Find(out, "trace");
    REQUIRE(trace);
    bool sawStore = false;
    for (const Json& n : (*trace)["nodes"])
    {
        if (n["script"] != key || n["node"] != "store")
        {
            continue;
        }
        sawStore = true;
        CHECK(n["count"].get<int>() >= 3);
        CHECK(PinValue(n["in"], "value") == std::to_string(f.Count())); // its latest run
    }
    CHECK(sawStore);

    // Tracing off: nothing more is sent.
    f.Exchange({{"type", "trace"}, {"on", false}});
    CHECK_FALSE(Fixture::Find(f.Tick(3), "trace"));
}

TEST_CASE("Script debugging: breakpoints pause the room, which waits; step, step over and continue")
{
    Fixture f;
    const std::string key = f.Attach();
    f.Tick(5);
    REQUIRE(f.Count() > 0);

    f.Exchange({{"type", "breakpoints"}, {"script", key}, {"nodes", {"store"}}});
    auto out = f.Tick();
    const Json* paused = Fixture::Find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["node"] == "store");
    CHECK((*paused)["script"] == key);
    CHECK((*paused)["event"] == "event.tick");
    CHECK((*paused)["breakpoint"] == true);
    const int before = f.Count();
    CHECK(PinValue((*paused)["in"], "value") == std::to_string(before + 1)); // about to be stored

    // Paused: the room's world and scripts wait.
    const std::uint64_t worldTick = f.GetRoom().GetWorld().TickCount();
    CHECK(f.Tick(10).empty());
    CHECK(f.GetRoom().GetWorld().TickCount() == worldTick);
    CHECK(f.Count() == before);

    // Step: the next node to run: back to the sequence, which runs its next
    // output, then the pure node mark's value comes from.
    f.Exchange({{"type", "command"}, {"command", "step"}});
    out = f.Tick();
    paused = Fixture::Find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["node"] == "seq");
    CHECK(f.Count() == before + 1); // store ran
    f.Exchange({{"type", "command"}, {"command", "step"}});
    out = f.Tick();
    paused = Fixture::Find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["node"] == "current");

    // Step over: past pure nodes, to the next exec node of the run.
    f.Exchange({{"type", "command"}, {"command", "step_over"}});
    out = f.Tick();
    paused = Fixture::Find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["node"] == "mark");

    // Continue: to the breakpoint again, a tick later.
    f.Exchange({{"type", "command"}, {"command", "continue"}});
    out = f.Tick();
    paused = Fixture::Find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["node"] == "store");
    CHECK(f.Last() == before + 1);
    CHECK(f.GetRoom().GetWorld().TickCount() == worldTick + 1);

    // No breakpoints, continue: the room runs on.
    f.Exchange({{"type", "breakpoints"}, {"script", key}, {"nodes", Json::array()}});
    f.Exchange({{"type", "command"}, {"command", "continue"}});
    out = f.Tick(3);
    CHECK(Fixture::Find(out, "resumed"));
    CHECK_FALSE(Fixture::Find(out, "paused"));
    CHECK(f.GetRoom().GetWorld().TickCount() == worldTick + 4);

    // Pause: at the next node that runs.
    f.Exchange({{"type", "command"}, {"command", "pause"}});
    out = f.Tick();
    paused = Fixture::Find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["breakpoint"] == false);

    // Leaving lets a paused room go on.
    const int held = f.Count();
    f.Exchange({{"type", "detach"}});
    f.Tick(3);
    CHECK(f.Count() > held);
}

TEST_CASE("Script debugging: one editor per room, the same protocol version, and a closed room detaches")
{
    Fixture f;
    f.Attach();

    f.debug.Connect(2);
    f.debug.Handle(2, {{"type", "attach"}, {"room", "Debug"}});
    auto out = f.debug.TakeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(out[0].second["type"] == "error");

    f.debug.Handle(2, {{"type", "hello"}, {"version", SCRIPT_DEBUG_VERSION + 1}});
    out = f.debug.TakeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(out[0].second["type"] == "error");

    f.debug.Handle(2, {{"type", "attach"}, {"room", "Nowhere"}});
    out = f.debug.TakeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(out[0].second["type"] == "error");

    // The first editor leaves: the second may attach.
    f.debug.Disconnect(1);
    f.debug.Handle(2, {{"type", "attach"}, {"room", "Debug"}});
    out = f.debug.TakeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(out[0].second["type"] == "attached");
}

TEST_CASE("Script debugging: while paused, events are held in order and run when resumed")
{
    // A runtime alone: a host that answers nothing, a script counting event.tick.
    struct NullHost final : script::Host
    {
        void CallNode(const script::NodeDecl&, const script::Value*, script::Value*, std::uint32_t) override
        {
        }
        std::uint32_t Random() override
        {
            return 4;
        }
        script::Value HookDefault(std::string_view, const std::vector<script::Value>&) override
        {
            return {};
        }
    } host;
    const auto file = std::filesystem::temp_directory_path() / "tg_debug_counter_vm.json";
    std::ofstream(file) << COUNTER;
    script::CompileResult compiled = script::CompileFile(file);
    REQUIRE(compiled.program);
    script::Runtime rt(host);
    rt.Add(std::make_shared<const script::Program>(std::move(*compiled.program)));

    script::DebugSession session(
        [&rt](script::ValueType type, const script::Value& value)
        {
            return rt.Format(type, value);
        });
    session.SetLayers({"counter"});
    rt.SetDebugger(&session);
    session.SetBreakpoints("counter", {"store"});

    rt.BeginTick();
    rt.Raise("event.tick", {script::Value::Number(0.1f)});
    REQUIRE(rt.IsPaused());
    REQUIRE(session.GetStop());
    CHECK(session.GetStop()->node == "store");
    rt.Raise("event.tick", {script::Value::Number(0.1f)}); // held
    rt.Raise("event.tick", {script::Value::Number(0.1f)});
    CHECK(rt.GetVariable(0, "count").i == 0);

    session.SetBreakpoints("counter", {});
    session.RunCommand(script::DebugSession::Command::CONTINUE);
    REQUIRE(session.ShouldResume());
    rt.Resume();
    CHECK_FALSE(rt.IsPaused());
    CHECK(rt.GetVariable(0, "count").i == 3); // the paused run, then both held ones
    CHECK(rt.GetVariable(0, "last").i == 3);

    // Without a debugger nothing pauses, and nothing is traced.
    rt.SetDebugger(nullptr);
    rt.Raise("event.tick", {script::Value::Number(0.1f)});
    CHECK(rt.GetVariable(0, "count").i == 4);
}

TEST_CASE("A play-test room reloads when one of its scripts is saved, and the debugger follows it")
{
    Fixture f;
    const std::string key = f.Attach();
    f.rooms.SetWatchMaps(true);
    const std::uint32_t before = f.rooms.FindRoom("Debug")->Id();
    f.Tick(int(sim::TICK_RATE));
    CHECK(f.rooms.FindRoom("Debug")->Id() == before); // nothing changed

    // Saved: a newer time on the script file.
    std::filesystem::last_write_time(f.script, std::filesystem::last_write_time(f.script) + std::chrono::seconds(2));
    std::vector<Json> out;
    for (int i = 0; i < 3; ++i) // seen, then held still, then reloaded
    {
        for (const Json& m : f.Tick(int(sim::TICK_RATE / 2)))
        {
            out.push_back(m);
        }
    }
    CHECK(f.rooms.FindRoom("Debug")->Id() != before);
    const Json* attached = Fixture::Find(out, "attached"); // the new room's scripts
    REQUIRE(attached);
    CHECK((*attached)["scripts"][1]["key"] == key);
}
