#pragma once

// A script debugging session: the Debugger a server sets on a room's runtime
// while the editor is attached (see game/ScriptDebug.h for the connection).
//
// Breakpoints are node ids per script, the script named by a key the caller
// gives each layer (the server uses the script's name under data/scripts/,
// as the editor does). Commands: continue (to the next breakpoint), step (to
// the next node), step over (to the next exec node of the same run, past what
// a sequence, loop or function it starts runs) and pause (at the next node
// that runs).
//
// Functions: a call's copy of a function's node is "call/node" when it runs. A
// breakpoint on that id is on that call's copy; "function:node" (BreakpointId)
// is on the node in every call. Traces and stops say both. An imported
// function's nodes also answer to breakpoints on its file ("functions/name"),
// whichever script calls it.
//
// The trace is sampled and capped: for each node that ran since the last
// TakeTrace(), how many times and the pin values of its latest run (values
// are copied as they are and made text when taken, at most MAX_TEXT long).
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

namespace tg::script
{

// The debug protocol's version (game/ScriptDebug.h); editor and server must agree.
inline constexpr int SCRIPT_DEBUG_VERSION = 3;

// The breakpoint id of a node: in the script's own graph its id, in a function "function:node".
[[nodiscard]] inline std::string BreakpointId(const std::string& function, const std::string& node)
{
    return function.empty() ? node : function + ":" + node;
}

class DebugSession final : public Debugger
{
public:
    static constexpr std::size_t MAX_TEXT = 80;
    static constexpr std::size_t MAX_NOTES = 32;

    enum class Command : std::uint8_t
    {
        CONTINUE,
        STEP,
        STEP_OVER,
        PAUSE
    };

    struct Pin
    {
        std::string pin;
        std::string value;
    };
    // Where a node was written, and the calls it is running in.
    struct Place
    {
        std::string function;                                    // empty: the script's own graph
        std::string id;                                          // its id there
        std::vector<std::pair<std::string, std::string>> calls; // (function, call node), outermost first
        std::string import{};                                    // the function file it is in, if imported
        std::size_t ownCalls = 0; // how many of the calls are in the script's file: the rest are in the import
    };
    struct NodeTrace
    {
        std::size_t layer = 0;
        std::string node; // "call/node" in a function
        Place place;
        std::uint32_t count = 0;
        std::vector<Pin> inputs;
        std::vector<Pin> outputs;
    };
    struct Trace
    {
        std::vector<NodeTrace> nodes;
        std::size_t dropped = 0; // nodes over the cap
    };
    struct Stop
    {
        std::size_t layer = 0;
        std::string node; // "call/node" in a function
        Place place;
        std::string what; // the event it runs for
        bool breakpoint = false;
        std::vector<Pin> inputs; // the node's inputs as they stand (it hasn't run yet)
    };

    // How values become text (the runtime's format, which names tanks).
    explicit DebugSession(std::function<std::string(ValueType, const Value&)> format);

    // The key of each layer of the runtime (by layer index). Call it whenever
    // the runtime changes (it forgets what it saw of the old one).
    void SetLayers(std::vector<std::string> keys);
    [[nodiscard]] const std::vector<std::string>& Layers() const
    {
        return m_layerKeys;
    }

    void SetBreakpoints(const std::string& script, std::set<std::string> nodes);
    void SetTracing(bool on)
    {
        m_tracing = on;
    }
    [[nodiscard]] bool Tracing() const
    {
        return m_tracing;
    }
    // Continue, step and step over resume a paused room; pause stops at the next node.
    void RunCommand(Command command);

    [[nodiscard]] Trace TakeTrace(std::size_t cap = 200);
    // Where the room is paused, if it is.
    [[nodiscard]] const std::optional<Stop>& GetStop() const
    {
        return m_stop;
    }
    // How many times it has paused (a new stop each time).
    [[nodiscard]] std::uint64_t StopCount() const
    {
        return m_stopCount;
    }
    // Things worth saying (a breakpoint passed where a run can't pause).
    [[nodiscard]] std::vector<std::string> TakeNotes()
    {
        return std::exchange(m_notes, {});
    }

    // Debugger
    bool OnBeforeNode(const NodeVisit& visit) override;
    void OnAfterNode(const NodeVisit& visit) override;
    void OnPaused(const NodeVisit& at) override;
    bool ShouldResume() override;

private:
    struct Seen
    {
        std::uint32_t count = 0;
        const Program* program = nullptr;
        std::vector<Value> inputs;
        std::vector<Value> outputs;
    };
    enum class Mode : std::uint8_t
    {
        RUN,
        STEP,
        STEP_OVER
    };

    std::function<std::string(ValueType, const Value&)> m_format;
    std::vector<std::string> m_layerKeys;
    std::map<std::string, std::set<std::string>, std::less<>> m_breakpoints;             // script key -> node ids
    std::map<std::pair<std::size_t, const Program*>, std::set<std::int32_t>> m_resolved; // cache per layer
    bool m_tracing = true;
    Mode m_mode = Mode::RUN;
    bool m_resume = false;
    std::uint64_t m_stepRun = 0; // step over: the run it was paused in
    std::size_t m_stepDepth = 0; // ... and how deep in sequences and loops
    std::optional<Stop> m_stop;
    bool m_stopBreakpoint = false;
    std::uint64_t m_stopRun = 0;
    std::uint64_t m_stopCount = 0;
    std::size_t m_stopDepth = 0;
    std::map<std::pair<std::size_t, std::int32_t>, Seen> m_seen; // (layer, node)
    std::vector<std::string> m_notes;

    [[nodiscard]] bool IsBreakpoint(const NodeVisit& visit);
    [[nodiscard]] std::string Text(const PinSlot& slot, const Value& value) const;
    // Notes a node's values as they stand, and that it ran if `count`.
    void See(const NodeVisit& visit, std::int32_t node, bool count);
    [[nodiscard]] static Place PlaceOf(const Program& program, std::int32_t node);
};

} // namespace tg::script
