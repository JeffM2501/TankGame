#pragma once

// A script debugging session: the Debugger a server sets on a room's runtime
// while the editor is attached (see game/ScriptDebug.h for the connection).
//
// Breakpoints are node ids per script, the script named by a key the caller
// gives each layer (the server uses the script's name under data/scripts/,
// as the editor does). Commands: continue (to the next breakpoint), step (to
// the next node), step over (to the next exec node of the same run, past what
// a sequence or loop it starts runs) and pause (at the next node that runs).
//
// The trace is sampled and capped: for each node that ran since the last
// takeTrace(), how many times and the pin values of its latest run (values
// are copied as they are and made text when taken, at most kMaxText long).
//
// Threads: a room calls the Debugger side as its scripts run; everything else
// is called between the room's ticks. Nothing here is locked.

#include "script/Runtime.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace tg::script {

// The debug protocol's version (game/ScriptDebug.h); editor and server must agree.
inline constexpr int kScriptDebugVersion = 1;

class DebugSession final : public Debugger {
public:
    static constexpr std::size_t kMaxText = 80;
    static constexpr std::size_t kMaxNotes = 32;

    enum class Command : std::uint8_t { Continue, Step, StepOver, Pause };

    struct Pin {
        std::string pin;
        std::string value;
    };
    struct NodeTrace {
        std::size_t layer = 0;
        std::string node;
        std::uint32_t count = 0;
        std::vector<Pin> inputs;
        std::vector<Pin> outputs;
    };
    struct Trace {
        std::vector<NodeTrace> nodes;
        std::size_t dropped = 0; // nodes over the cap
    };
    struct Stop {
        std::size_t layer = 0;
        std::string node;
        std::string what; // the event it runs for
        bool breakpoint = false;
        std::vector<Pin> inputs; // the node's inputs as they stand (it hasn't run yet)
    };

    // How values become text (the runtime's format, which names tanks).
    explicit DebugSession(std::function<std::string(ValueType, const Value&)> format);

    // The key of each layer of the runtime (by layer index). Call it whenever
    // the runtime changes (it forgets what it saw of the old one).
    void setLayers(std::vector<std::string> keys);
    [[nodiscard]] const std::vector<std::string>& layers() const { return m_layerKeys; }

    void setBreakpoints(const std::string& script, std::set<std::string> nodes);
    void setTracing(bool on) { m_tracing = on; }
    [[nodiscard]] bool tracing() const { return m_tracing; }
    // Continue, step and step over resume a paused room; pause stops at the next node.
    void command(Command command);

    [[nodiscard]] Trace takeTrace(std::size_t cap = 200);
    // Where the room is paused, if it is.
    [[nodiscard]] const std::optional<Stop>& stop() const { return m_stop; }
    // How many times it has paused (a new stop each time).
    [[nodiscard]] std::uint64_t stopCount() const { return m_stopCount; }
    // Things worth saying (a breakpoint passed where a run can't pause).
    [[nodiscard]] std::vector<std::string> takeNotes() { return std::exchange(m_notes, {}); }

    // Debugger
    bool beforeNode(const NodeVisit& visit) override;
    void afterNode(const NodeVisit& visit) override;
    void paused(const NodeVisit& at) override;
    bool shouldResume() override;

private:
    struct Seen {
        std::uint32_t count = 0;
        const Program* program = nullptr;
        std::vector<Value> inputs;
        std::vector<Value> outputs;
    };
    enum class Mode : std::uint8_t { Run, Step, StepOver };

    std::function<std::string(ValueType, const Value&)> m_format;
    std::vector<std::string> m_layerKeys;
    std::map<std::string, std::set<std::string>, std::less<>> m_breakpoints; // script key -> node ids
    std::map<std::pair<std::size_t, const Program*>, std::set<std::int32_t>> m_resolved; // cache per layer
    bool m_tracing = true;
    Mode m_mode = Mode::Run;
    bool m_resume = false;
    std::uint64_t m_stepRun = 0;     // step over: the run it was paused in
    std::size_t m_stepDepth = 0;     // ... and how deep in sequences and loops
    std::optional<Stop> m_stop;
    bool m_stopBreakpoint = false;
    std::uint64_t m_stopRun = 0;
    std::uint64_t m_stopCount = 0;
    std::size_t m_stopDepth = 0;
    std::map<std::pair<std::size_t, std::int32_t>, Seen> m_seen; // (layer, node)
    std::vector<std::string> m_notes;

    [[nodiscard]] bool isBreakpoint(const NodeVisit& visit);
    [[nodiscard]] std::string text(const PinSlot& slot, const Value& value) const;
};

} // namespace tg::script
