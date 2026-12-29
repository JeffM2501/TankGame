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
//
// Function calls are copied in before that: each function.call gets its own
// copy of the function's nodes (ids "call/node") and so its own registers. A
// call copies its inputs to the copy's entry, sets its locals and outputs to
// their starting values, and pushes the address after the call, so a chain
// that ends inside comes back to the caller. function.return copies the
// outputs out and drops whatever loops and sequences the function was in. A
// pure function's nodes are worked out where the call's value is needed.

#include "script/Graph.h"
#include "script/Value.h"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace tg::script
{

enum class Op : std::uint8_t
{
    EVAL,           // a: call index (a pure or action node)
    CONVERT,        // a: destination register, b: source (int -> float)
    JUMP,           // a: target
    JUMP_IF_FALSE,  // a: condition register, b: target
    PUSH_RETURN,    // a: where the chain's end returns to
    RETURN,         // back to the last pushed address, or the run ends
    FOR_EACH_START, // a: loop index
    FOR_EACH_NEXT,  // a: loop index, b: target when the list is done
    DELAY,          // a: seconds register, b: where to resume
    GATE_ENTER,     // a: state slot; returns if the gate is closed
    GATE_SET,       // a: state slot, b: 0 close, 1 open, 2 toggle; then returns
    ONCE_ENTER,     // a: state slot; returns if done, else marks it done
    ONCE_RESET,     // a: state slot; then returns
    HOOK_RETURN,    // a: answer register; the run ends
    CALL_PREVIOUS,  // a: result register
    COPY,           // a: destination register, b: source
    CALL_FUNCTION,  // a: register that keeps how deep the call is, b: where the function returns to
    FUNCTION_RETURN, // a: the call's depth register; back to where it was called
};

struct Instr
{
    Op op = Op::RETURN;
    std::int32_t a = 0;
    std::int32_t b = 0;
    std::int32_t node = -1; // the graph node it belongs to (for error messages)
};

// What an Eval does.
enum class Core : std::uint8_t
{
    HOST, // a game query or action: the host does it
    MATH_ADD,
    MATH_SUBTRACT,
    MATH_MULTIPLY,
    MATH_DIVIDE,
    MATH_MODULO,
    MATH_NEGATE,
    MATH_ABS,
    MATH_MIN,
    MATH_MAX,
    MATH_CLAMP,
    MATH_SCALE,
    MATH_DISTANCE,
    RANDOM_FLOAT,
    RANDOM_INT,
    TO_FLOAT,
    ROUND,
    VEC_MAKE,
    VEC_SPLIT,
    EQUAL,
    NOT_EQUAL,
    LESS,
    LESS_EQUAL,
    GREATER,
    GREATER_EQUAL,
    AND,
    OR,
    NOT,
    SELECT,
    TEXT_JOIN,
    TEXT_FROM,
    LIST_LENGTH,
    LIST_GET,
    LIST_CONTAINS,
    LIST_RANDOM,
    VAR_GET,
    VAR_SET,
    TIMER_START,
    TIMER_STOP,
    DEBUG_LOG,
    TANKS_NONE,
};

struct Call
{
    Core core = Core::HOST;
    const NodeDecl* decl = nullptr;
    ValueType t;                   // the node's wildcard type, if any
    int variable = -1;             // var.get / var.set
    bool perTank = false;          // ... of a per-tank variable
    std::vector<std::int32_t> in;  // registers, one per data input in declared order
    std::vector<std::int32_t> out; // registers, one per data output in declared order
    std::uint32_t given = 0;       // bit k: data input k is linked or has a value in the file
    std::int32_t node = -1;
};

struct Loop
{
    std::int32_t list = 0;    // register holding the list being walked (a private copy)
    std::int32_t counter = 0; // register holding the position
    std::int32_t item = 0;    // the node's "item" output
    std::int32_t index = 0;   // the node's "index" output
    ValueType itemType;
};

struct Entry
{
    std::int32_t pc = 0;
    std::vector<std::int32_t> args; // registers for the event's values, in declared order
    std::int32_t node = -1;
};

// A graph node's data pins and the registers that hold them, for debugging:
// a trace reads a node's values from a run's registers.
struct PinSlot
{
    std::string pin;
    ValueType type;
    std::int32_t reg = -1;
};

struct NodeSlots
{
    std::string type;
    bool pure = false;
    std::vector<PinSlot> inputs;  // data inputs, in declared order
    std::vector<PinSlot> outputs; // data outputs, in declared order
    // Function calls: where the code after the call starts (an action's), and
    // the function's entry node in the call's copy; -1 if none.
    std::int32_t resume = -1;
    std::int32_t entry = -1;
};

// Where a node was written: a function's nodes are copied in for each call.
struct NodeOrigin
{
    std::string function;   // whose graph it is in; empty: the script's own
    std::string id;         // its id there
    std::int32_t call = -1; // the graph node that calls the function
    std::string import{};   // the function file the function comes from, if it is imported
};

struct Program
{
    std::string name;
    std::filesystem::path source; // the file it was compiled from, if any
    std::vector<Variable> variables;
    std::vector<Value> initialVariables; // room variables' starting values (and per-tank ones' defaults)
    std::vector<Instr> code;
    std::vector<Call> calls;
    std::vector<Loop> loops;
    std::vector<Value> registers;   // a run's registers as they start (constants filled in)
    std::vector<bool> stateInitial; // gates (open?) and do-once nodes (done?) at the start of a match
    std::map<std::string, std::vector<Entry>, std::less<>> events; // event type -> entries, in node order
    std::map<std::string, Entry, std::less<>> hooks;               // hook type -> entry
    std::vector<std::string> nodeIds;
    std::vector<NodeSlots> nodes;    // [graph node]
    std::vector<NodeOrigin> origins; // [graph node]

    [[nodiscard]] bool HandlesEvent(std::string_view type) const
    {
        return events.find(type) != events.end();
    }
    [[nodiscard]] bool HandlesHook(std::string_view type) const
    {
        return hooks.find(type) != hooks.end();
    }
    [[nodiscard]] int FindVariable(std::string_view name) const;
};

struct CompileOptions
{
    // Map entity ids to the indices the game uses; required if the script has entity literals.
    std::function<std::optional<int>(const Guid&)> entityIndex;
    // A script's size with its function calls copied in. Registers are copied for every run.
    std::size_t maxNodes = 4096;
    std::size_t maxLinks = 16384;
    std::size_t maxRegisters = 32768;
};

struct CompileResult
{
    std::optional<Program> program;
    std::vector<Diagnostic> diagnostics;
};

// Compiles a graph that checked without errors.
[[nodiscard]] CompileResult Compile(const CheckResult& checked, const CompileOptions& options = {});

// Checks and compiles a script file.
[[nodiscard]] CompileResult CompileFile(const std::filesystem::path& file, const CompileOptions& options = {},
                                        const CheckOptions& check = {});

} // namespace tg::script
