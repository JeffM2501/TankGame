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

namespace {

const sim::Defs& defs()
{
    static const sim::Defs d = [] {
        const auto dir = findDataDir();
        REQUIRE_MESSAGE(dir, "data/ directory not found");
        std::string error;
        auto loaded = sim::loadDefs(*dir, &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

// Every tick: count = count + 1, then last = count.
const char* kCounter = R"({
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

struct Fixture {
    std::filesystem::path script;
    RoomManager rooms;
    ScriptDebugService debug;
    double now = 0.0;

    Fixture() : rooms(defs(), *findDataDir()), debug(rooms, *findDataDir())
    {
        script = std::filesystem::temp_directory_path() / "tg_debug_counter.json";
        std::ofstream(script) << kCounter;
        RoomSpec spec;
        spec.name = "Debug";
        spec.mode = sim::GameMode::FreeForAll;
        spec.bots = 2;
        spec.scripts = {script.string()};
        std::string error;
        REQUIRE_MESSAGE(rooms.addRoom(spec, &error), error);
    }

    ServerRoom& room() { return rooms.findRoom("Debug")->room(); }
    const script::Runtime& runtime() { return *room().world().scriptRuntime(); }
    int count() { return runtime().variable(1, "count").i; }
    int last() { return runtime().variable(1, "last").i; }

    std::vector<Json> exchange(const Json& message)
    {
        debug.handle(1, message);
        return messages();
    }
    std::vector<Json> messages()
    {
        std::vector<Json> out;
        for (auto& [client, m] : debug.takeOutgoing()) {
            CHECK(client == 1);
            out.push_back(std::move(m));
        }
        return out;
    }
    // Ticks the room, then lets the service catch up (as the server loop does).
    std::vector<Json> tick(int n = 1)
    {
        for (int i = 0; i < n; ++i)
            rooms.tick();
        now += 1.0;
        debug.update(now);
        return messages();
    }
    static const Json* find(const std::vector<Json>& list, const std::string& type)
    {
        for (const Json& m : list)
            if (m["type"] == type)
                return &m;
        return nullptr;
    }
    std::string attach()
    {
        debug.connect(1);
        const auto hello = exchange({{"type", "hello"}, {"version", kScriptDebugVersion}});
        REQUIRE(find(hello, "hello"));
        const auto attached = exchange({{"type", "attach"}, {"room", "Debug"}});
        const Json* a = find(attached, "attached");
        REQUIRE(a);
        REQUIRE((*a)["scripts"].size() == 2); // the mode's, then ours
        CHECK((*a)["scripts"][0]["key"] == "modes/ffa");
        return (*a)["scripts"][1]["key"].get<std::string>();
    }
};

std::string pinValue(const Json& pins, const std::string& name)
{
    for (const Json& p : pins)
        if (p[0] == name)
            return p[1].get<std::string>();
    return "?";
}

} // namespace

TEST_CASE("Script debugging: the trace says which nodes ran, how often, and their latest values")
{
    Fixture f;
    const std::string key = f.attach();
    CHECK(key.find("tg_debug_counter") != std::string::npos);

    const auto rooms = f.exchange({{"type", "rooms"}});
    REQUIRE(Fixture::find(rooms, "rooms"));
    CHECK((*Fixture::find(rooms, "rooms"))["rooms"][0]["name"] == "Debug");

    f.tick(5); // the match starts, then ticks
    const auto out = f.tick(3);
    const Json* trace = Fixture::find(out, "trace");
    REQUIRE(trace);
    bool sawStore = false;
    for (const Json& n : (*trace)["nodes"]) {
        if (n["script"] != key || n["node"] != "store")
            continue;
        sawStore = true;
        CHECK(n["count"].get<int>() >= 3);
        CHECK(pinValue(n["in"], "value") == std::to_string(f.count())); // its latest run
    }
    CHECK(sawStore);

    // Tracing off: nothing more is sent.
    f.exchange({{"type", "trace"}, {"on", false}});
    CHECK_FALSE(Fixture::find(f.tick(3), "trace"));
}

TEST_CASE("Script debugging: breakpoints pause the room, which waits; step, step over and continue")
{
    Fixture f;
    const std::string key = f.attach();
    f.tick(5);
    REQUIRE(f.count() > 0);

    f.exchange({{"type", "breakpoints"}, {"script", key}, {"nodes", {"store"}}});
    auto out = f.tick();
    const Json* paused = Fixture::find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["node"] == "store");
    CHECK((*paused)["script"] == key);
    CHECK((*paused)["event"] == "event.tick");
    CHECK((*paused)["breakpoint"] == true);
    const int before = f.count();
    CHECK(pinValue((*paused)["in"], "value") == std::to_string(before + 1)); // about to be stored

    // Paused: the room's world and scripts wait.
    const std::uint64_t worldTick = f.room().world().tickCount();
    CHECK(f.tick(10).empty());
    CHECK(f.room().world().tickCount() == worldTick);
    CHECK(f.count() == before);

    // Step: the next node to run: back to the sequence, which runs its next
    // output, then the pure node mark's value comes from.
    f.exchange({{"type", "command"}, {"command", "step"}});
    out = f.tick();
    paused = Fixture::find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["node"] == "seq");
    CHECK(f.count() == before + 1); // store ran
    f.exchange({{"type", "command"}, {"command", "step"}});
    out = f.tick();
    paused = Fixture::find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["node"] == "current");

    // Step over: past pure nodes, to the next exec node of the run.
    f.exchange({{"type", "command"}, {"command", "step_over"}});
    out = f.tick();
    paused = Fixture::find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["node"] == "mark");

    // Continue: to the breakpoint again, a tick later.
    f.exchange({{"type", "command"}, {"command", "continue"}});
    out = f.tick();
    paused = Fixture::find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["node"] == "store");
    CHECK(f.last() == before + 1);
    CHECK(f.room().world().tickCount() == worldTick + 1);

    // No breakpoints, continue: the room runs on.
    f.exchange({{"type", "breakpoints"}, {"script", key}, {"nodes", Json::array()}});
    f.exchange({{"type", "command"}, {"command", "continue"}});
    out = f.tick(3);
    CHECK(Fixture::find(out, "resumed"));
    CHECK_FALSE(Fixture::find(out, "paused"));
    CHECK(f.room().world().tickCount() == worldTick + 4);

    // Pause: at the next node that runs.
    f.exchange({{"type", "command"}, {"command", "pause"}});
    out = f.tick();
    paused = Fixture::find(out, "paused");
    REQUIRE(paused);
    CHECK((*paused)["breakpoint"] == false);

    // Leaving lets a paused room go on.
    const int held = f.count();
    f.exchange({{"type", "detach"}});
    f.tick(3);
    CHECK(f.count() > held);
}

TEST_CASE("Script debugging: one editor per room, the same protocol version, and a closed room detaches")
{
    Fixture f;
    f.attach();

    f.debug.connect(2);
    f.debug.handle(2, {{"type", "attach"}, {"room", "Debug"}});
    auto out = f.debug.takeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(out[0].second["type"] == "error");

    f.debug.handle(2, {{"type", "hello"}, {"version", kScriptDebugVersion + 1}});
    out = f.debug.takeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(out[0].second["type"] == "error");

    f.debug.handle(2, {{"type", "attach"}, {"room", "Nowhere"}});
    out = f.debug.takeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(out[0].second["type"] == "error");

    // The first editor leaves: the second may attach.
    f.debug.disconnect(1);
    f.debug.handle(2, {{"type", "attach"}, {"room", "Debug"}});
    out = f.debug.takeOutgoing();
    REQUIRE(out.size() == 1);
    CHECK(out[0].second["type"] == "attached");
}

TEST_CASE("Script debugging: while paused, events are held in order and run when resumed")
{
    // A runtime alone: a host that answers nothing, a script counting event.tick.
    struct NullHost final : script::Host {
        void call(const script::NodeDecl&, const script::Value*, script::Value*, std::uint32_t) override {}
        std::uint32_t random() override { return 4; }
        script::Value hookDefault(std::string_view, const std::vector<script::Value>&) override { return {}; }
    } host;
    const auto file = std::filesystem::temp_directory_path() / "tg_debug_counter_vm.json";
    std::ofstream(file) << kCounter;
    script::CompileResult compiled = script::compileFile(file);
    REQUIRE(compiled.program);
    script::Runtime rt(host);
    rt.add(std::make_shared<const script::Program>(std::move(*compiled.program)));

    script::DebugSession session(
        [&rt](script::ValueType type, const script::Value& value) { return rt.format(type, value); });
    session.setLayers({"counter"});
    rt.setDebugger(&session);
    session.setBreakpoints("counter", {"store"});

    rt.beginTick();
    rt.raise("event.tick", {script::Value::number(0.1f)});
    REQUIRE(rt.paused());
    REQUIRE(session.stop());
    CHECK(session.stop()->node == "store");
    rt.raise("event.tick", {script::Value::number(0.1f)}); // held
    rt.raise("event.tick", {script::Value::number(0.1f)});
    CHECK(rt.variable(0, "count").i == 0);

    session.setBreakpoints("counter", {});
    session.command(script::DebugSession::Command::Continue);
    REQUIRE(session.shouldResume());
    rt.resume();
    CHECK_FALSE(rt.paused());
    CHECK(rt.variable(0, "count").i == 3); // the paused run, then both held ones
    CHECK(rt.variable(0, "last").i == 3);

    // Without a debugger nothing pauses, and nothing is traced.
    rt.setDebugger(nullptr);
    rt.raise("event.tick", {script::Value::number(0.1f)});
    CHECK(rt.variable(0, "count").i == 4);
}

TEST_CASE("A play-test room reloads when one of its scripts is saved, and the debugger follows it")
{
    Fixture f;
    const std::string key = f.attach();
    f.rooms.setWatchMaps(true);
    const std::uint32_t before = f.rooms.findRoom("Debug")->id();
    f.tick(int(sim::kTickRate));
    CHECK(f.rooms.findRoom("Debug")->id() == before); // nothing changed

    // Saved: a newer time on the script file.
    std::filesystem::last_write_time(f.script, std::filesystem::last_write_time(f.script) + std::chrono::seconds(2));
    std::vector<Json> out;
    for (int i = 0; i < 3; ++i) // seen, then held still, then reloaded
        for (const Json& m : f.tick(int(sim::kTickRate / 2)))
            out.push_back(m);
    CHECK(f.rooms.findRoom("Debug")->id() != before);
    const Json* attached = Fixture::find(out, "attached"); // the new room's scripts
    REQUIRE(attached);
    CHECK((*attached)["scripts"][1]["key"] == key);
}
