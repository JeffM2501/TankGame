#pragma once

// A compiled script: bytecode for the script VM (script/Runtime.h).
//
// Every data output pin of every node has a register; inputs read the
// register of the output they are linked to, or a constant register holding
// their literal, default or zero. Each exec node is one block of code: first
// the pure nodes its inputs need are worked out (again each time it runs, so
// they see current values), then the node itself, then a jump to whatever its
// exec output is linked to, or a return. Sequences and for-each loops push a
// return address so a chain's end comes back to them. An event's entry fills
// the event node's output registers with the event's values and starts at
// its block.

#include "script/Graph.h"
#include "script/Value.h"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace tg::script {

enum class Op : std::uint8_t {
    Eval,         // a: call index (a pure or action node)
    Convert,      // a: destination register, b: source (int -> float)
    Jump,         // a: target
    JumpIfFalse,  // a: condition register, b: target
    PushReturn,   // a: where the chain's end returns to
    Return,       // back to the last pushed address, or the run ends
    ForEachStart, // a: loop index
    ForEachNext,  // a: loop index, b: target when the list is done
    Delay,        // a: seconds register, b: where to resume
    GateEnter,    // a: state slot; returns if the gate is closed
    GateSet,      // a: state slot, b: 0 close, 1 open, 2 toggle; then returns
    OnceEnter,    // a: state slot; returns if done, else marks it done
    OnceReset,    // a: state slot; then returns
    HookReturn,   // a: answer register; the run ends
    CallPrevious, // a: result register
};

struct Instr {
    Op op = Op::Return;
    std::int32_t a = 0;
    std::int32_t b = 0;
    std::int32_t node = -1; // the graph node it belongs to (for error messages)
};

// What an Eval does.
enum class Core : std::uint8_t {
    Host, // a game query or action: the host does it
    MathAdd, MathSubtract, MathMultiply, MathDivide, MathModulo, MathNegate, MathAbs, MathMin, MathMax, MathClamp,
    MathScale, MathDistance, RandomFloat, RandomInt, ToFloat, Round,
    VecMake, VecSplit,
    Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual,
    And, Or, Not, Select,
    TextJoin, TextFrom,
    ListLength, ListGet, ListContains, ListRandom,
    VarGet, VarSet,
    TimerStart, TimerStop, DebugLog, TanksNone,
};

struct Call {
    Core core = Core::Host;
    const NodeDecl* decl = nullptr;
    ValueType t;                 // the node's wildcard type, if any
    int variable = -1;           // var.get / var.set
    bool perTank = false;        // ... of a per-tank variable
    std::vector<std::int32_t> in;  // registers, one per data input in declared order
    std::vector<std::int32_t> out; // registers, one per data output in declared order
    std::uint32_t given = 0;       // bit k: data input k is linked or has a value in the file
    std::int32_t node = -1;
};

struct Loop {
    std::int32_t list = 0;    // register holding the list being walked (a private copy)
    std::int32_t counter = 0; // register holding the position
    std::int32_t item = 0;    // the node's "item" output
    std::int32_t index = 0;   // the node's "index" output
    ValueType itemType;
};

struct Entry {
    std::int32_t pc = 0;
    std::vector<std::int32_t> args; // registers for the event's values, in declared order
    std::int32_t node = -1;
};

// A graph node's data pins and the registers that hold them, for debugging:
// a trace reads a node's values from a run's registers.
struct PinSlot {
    std::string pin;
    ValueType type;
    std::int32_t reg = -1;
};

struct NodeSlots {
    std::string type;
    bool pure = false;
    std::vector<PinSlot> inputs;  // data inputs, in declared order
    std::vector<PinSlot> outputs; // data outputs, in declared order
};

struct Program {
    std::string name;
    std::filesystem::path source; // the file it was compiled from, if any
    std::vector<Variable> variables;
    std::vector<Value> initialVariables; // room variables' starting values (and per-tank ones' defaults)
    std::vector<Instr> code;
    std::vector<Call> calls;
    std::vector<Loop> loops;
    std::vector<Value> registers;      // a run's registers as they start (constants filled in)
    std::vector<bool> stateInitial;    // gates (open?) and do-once nodes (done?) at the start of a match
    std::map<std::string, std::vector<Entry>, std::less<>> events; // event type -> entries, in node order
    std::map<std::string, Entry, std::less<>> hooks;               // hook type -> entry
    std::vector<std::string> nodeIds;
    std::vector<NodeSlots> nodes; // [graph node]

    [[nodiscard]] bool handlesEvent(std::string_view type) const { return events.find(type) != events.end(); }
    [[nodiscard]] bool handlesHook(std::string_view type) const { return hooks.find(type) != hooks.end(); }
    [[nodiscard]] int findVariable(std::string_view name) const;
};

struct CompileOptions {
    // Map entity ids to the indices the game uses; required if the script has entity literals.
    std::function<std::optional<int>(const Guid&)> entityIndex;
};

struct CompileResult {
    std::optional<Program> program;
    std::vector<Diagnostic> diagnostics;
};

// Compiles a graph that checked without errors.
[[nodiscard]] CompileResult compile(const CheckResult& checked, const CompileOptions& options = {});

// Checks and compiles a script file.
[[nodiscard]] CompileResult compileFile(const std::filesystem::path& file, const CompileOptions& options = {},
                                        const CheckOptions& check = {});

} // namespace tg::script
