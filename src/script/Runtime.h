#pragma once

// The script VM and the runtime a room uses to run its scripts.
//
// Scripts are layered: the mode's script first, then the map's, then
// overrides. An event runs in every layer that handles it, in order. A hook
// asks the top layer that handles it; hook.call_previous in that handler asks
// the next layer down, and below the last one the host's default answers.
//
// Each run has an instruction budget, and the runtime has one per tick (call
// beginTick() each simulation tick). A run that goes over is stopped and
// reported; the game carries on. Runs may nest (an action raises an event or a
// hook) up to a depth limit. Delays keep the run's values and resume it later;
// timers raise event.timer. Everything is deterministic: random numbers come
// from the host, and nothing depends on wall-clock time or memory addresses.
//
// Debugging: with a Debugger set, the runtime tells it about each node a run
// reaches and has run, and pauses where it asks. A paused run is kept like a
// delay; while paused, events raised are held (in order), time stands still
// and hooks still answer (without pausing). resume() carries on: the paused
// run, then the held events, until one pauses again. Only an event's run can
// pause: a hook's caller needs its answer now, and so does a nested run.

#include "script/Program.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tg::script {

// What the runtime needs from the game.
class Host {
public:
    virtual ~Host() = default;
    // A game query or action (any node the VM doesn't do itself): read the
    // inputs (one per data input pin, in declared order), write the outputs.
    // Bit k of `given` is set if input k is linked or has a value in the file
    // (unset optional inputs read as zero or none).
    virtual void call(const NodeDecl& node, const Value* in, Value* out, std::uint32_t given) = 0;
    // The next number from the game's deterministic generator.
    virtual std::uint32_t random() = 0;
    // The answer to a hook no script handles (or below the last call_previous).
    virtual Value hookDefault(std::string_view hook, const std::vector<Value>& args) = 0;
    // text.from on a tank, team, flag or entity.
    virtual std::string describe(ValueType type, const Value& value);
    // debug.log.
    virtual void log(const std::string& script, const std::string& text);
};

// A node a run has reached (Debugger::beforeNode) or has run (afterNode).
struct NodeVisit {
    std::size_t layer = 0;
    const Program* program = nullptr;
    std::int32_t node = -1;
    const std::vector<Value>* regs = nullptr; // the run's registers (see Program::nodes)
    std::string_view what;                    // the event or hook
    std::uint64_t run = 0;                    // which run (kept across delays and pauses)
    std::size_t depth = 0;                    // sequences and loops it is inside
    bool canPause = false;
};

class Debugger {
public:
    virtual ~Debugger() = default;
    // True: pause before this node (honoured only if visit.canPause).
    virtual bool beforeNode(const NodeVisit& visit) = 0;
    virtual void afterNode(const NodeVisit& visit) = 0;
    // The runtime has paused before `at`.
    virtual void paused(const NodeVisit& at) = 0;
    // Asked while paused, once per simulation tick: true resumes.
    virtual bool shouldResume() = 0;
};

struct RuntimeLimits {
    std::size_t runInstructions = 20000;
    std::size_t tickInstructions = 200000;
    std::size_t depth = 8;            // nested runs
    std::size_t pendingDelays = 256;  // per script
    std::size_t timers = 64;          // per script
    std::size_t stringLength = 4096;  // text.join stops growing here
};

struct ScriptError {
    std::string script;
    std::string node;  // node id, if known
    std::string event; // what was running
    std::string message;

    [[nodiscard]] std::string text() const;
};

class Runtime {
public:
    explicit Runtime(Host& host, RuntimeLimits limits = {});
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // Adds a layer on top of the others.
    void add(std::shared_ptr<const Program> program);
    [[nodiscard]] std::size_t layers() const;
    [[nodiscard]] const Program& program(std::size_t layer) const;

    // Runs an event in every layer that handles it. `args` are the event's
    // values in declared order.
    void raise(std::string_view event, const std::vector<Value>& args = {});
    // Asks the top layer that handles the hook (or the host's default).
    [[nodiscard]] Value hook(std::string_view hook, const std::vector<Value>& args);
    [[nodiscard]] bool handlesEvent(std::string_view event) const;
    [[nodiscard]] bool handlesHook(std::string_view hook) const;

    // Starts a tick's budget.
    void beginTick();
    // Moves time on: fires due timers and resumes due delays.
    void update(float dt);
    // A new match: variables, gates, do-once nodes, delays and timers start over.
    void resetMatch();
    // A tank left: its per-tank variables go.
    void forgetTank(std::uint32_t id);

    [[nodiscard]] double time() const { return m_time; }
    [[nodiscard]] std::size_t instructionsThisTick() const { return m_tickUsed; }
    [[nodiscard]] std::size_t errorCount() const { return m_errorCount; }
    [[nodiscard]] std::size_t pendingDelays(std::size_t layer) const;
    // Variable values, for tests and debugging (zero/none if unknown).
    [[nodiscard]] Value variable(std::size_t layer, std::string_view name, std::uint32_t tank = 0) const;

    // Called for each error (budget overruns, nesting too deep, too many delays...).
    std::function<void(const ScriptError&)> onError;

    // Debugging (see the top of this file). The debugger must outlive its use.
    void setDebugger(Debugger* debugger) { m_debugger = debugger; }
    [[nodiscard]] Debugger* debugger() const { return m_debugger; }
    [[nodiscard]] bool paused() const { return m_paused != nullptr; }
    void resume();
    // A value as text, as text.from writes it.
    [[nodiscard]] std::string format(ValueType type, const Value& value) const;

private:
    struct Frame;
    struct Instance;
    struct Pending;
    struct Paused;
    struct Start { // a run waiting to start (held while paused)
        std::size_t layer = 0;
        const Entry* entry = nullptr;
        std::vector<Value> args;
        std::string what;
    };

    Host& m_host;
    RuntimeLimits m_limits;
    std::vector<std::unique_ptr<Instance>> m_layers;
    double m_time = 0.0;
    std::uint64_t m_sequence = 0;
    std::size_t m_tickUsed = 0;
    bool m_tickExhausted = false;
    std::size_t m_depth = 0;
    std::size_t m_errorCount = 0;
    Debugger* m_debugger = nullptr;
    std::unique_ptr<Paused> m_paused;
    std::deque<Start> m_held;
    std::uint64_t m_runs = 0;
    bool m_pausedNow = false; // set when the run being executed has just paused

    void start(std::size_t layer, const Entry& entry, const std::vector<Value>& args, std::string_view what,
               Value* answer, bool* answered);
    void runStarts(std::deque<Start> starts); // in order; what is left when one pauses is held
    bool enterNode(std::size_t layer, Frame& frame, std::int32_t node); // true: paused before it
    void leaveNode(std::size_t layer, const Frame& frame);
    void executeRun(std::size_t layer, Frame& frame); // execute(), then the last node's visit
    Value hookBelow(std::size_t layerEnd, std::string_view hook, const std::vector<Value>& args);
    void execute(std::size_t layer, Frame& frame);
    void evalCall(Instance& inst, Frame& frame, const Call& call);
    void report(std::size_t layer, std::int32_t node, std::string_view what, std::string message);
};

} // namespace tg::script
