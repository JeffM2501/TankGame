#pragma once

// The node registry: every node type a script can use, declared once with its
// pins, their types and defaults, and a description. It is the scripting API.
// The checker, the compiler and (in Phase 10) the editor all read it; scriptc
// --nodes exports it as JSON.
//
// Kinds:
//   Event   starts a chain when the game raises it; its outputs are the event's
//           values (only nodes that event runs may use them).
//   Hook    like an event, but the game waits for an answer: its chain ends in
//           hook.return. The last loaded script that handles a hook wins;
//           hook.call_previous runs the one it replaced.
//   Action  does something: an exec input, an exec output, data inputs.
//   Flow    steers the exec order (branch, sequence, for-each, delay, gate).
//   Pure    no exec pins: queries, maths and comparisons, worked out when a
//           node needs their value.
//
// The nodes a script's own functions use (function.call, function.entry and
// function.return) are not in the registry: their pins come from each
// function's inputs and outputs (see script/Graph.h).
//
// Pin names: exec inputs are "exec" (a gate has several), exec outputs "then"
// (or "true"/"false", "body"/"completed"...). A node may have one wildcard
// type T: every wildcard pin has type T (or list<T>), bound from what is
// linked to them, a variable's type or the hook being answered.

#include "script/Types.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tg::script
{

enum class NodeKind : std::uint8_t
{
    EVENT,
    HOOK,
    ACTION,
    FLOW,
    PURE_VALUE
};

enum class NodeSpecial : std::uint8_t
{
    NONE,
    VARIABLE_GET,  // var.get: setting "variable"; T = its type; a tank input when per-tank
    VARIABLE_SET,  // var.set: likewise
    HOOK_RETURN,   // hook.return: T = the hook's result type
    CALL_PREVIOUS, // hook.call_previous: likewise
    FUNCTION_ENTRY,  // function.entry: a function's inputs, where its chain starts
    FUNCTION_RETURN, // function.return: a function's outputs, where its chain ends
    FUNCTION_CALL,   // function.call: setting "function"
};

struct PinDecl
{
    std::string name;
    ValueType type;
    std::string description;
    bool wildcard = false;            // the node's T (type.list: list<T>)
    Json defaultValue;                // used when unconnected and not given; null: none
    bool optional = false;            // may be left unset: its zero value (or none)
    std::vector<std::string> options; // a string pin restricted to these values

    PinDecl Def(Json value) const
    {
        PinDecl p = *this;
        p.defaultValue = std::move(value);
        return p;
    }
    PinDecl Opt() const
    {
        PinDecl p = *this;
        p.optional = true;
        return p;
    }
    PinDecl OneOf(std::vector<std::string> values) const
    {
        PinDecl p = *this;
        p.options = std::move(values);
        return p;
    }
};

struct NodeDecl
{
    std::string type;     // "flow.branch"
    std::string category; // "Flow"
    std::string title;    // "Branch"
    std::string description;
    NodeKind kind = NodeKind::PURE_VALUE;
    NodeSpecial special = NodeSpecial::NONE;
    std::vector<PinDecl> inputs;
    std::vector<PinDecl> outputs;
    std::vector<ValueType> wildcardAllowed; // T must be one of these; empty: any non-list type
    std::optional<ValueType> hookResult;    // hooks: the answer's type
    bool latent = false;                    // continues on a later tick (flow.delay)

    // Index of a pin by name, or -1.
    [[nodiscard]] int InputIndex(std::string_view name) const;
    [[nodiscard]] int OutputIndex(std::string_view name) const;
    [[nodiscard]] bool HasWildcard() const;
};

[[nodiscard]] const char* KindName(NodeKind kind);

// All node types, in a stable order.
[[nodiscard]] const std::vector<NodeDecl>& NodeRegistry();
[[nodiscard]] const NodeDecl* FindNode(std::string_view type);

// The registry as JSON (for the editor and documentation).
[[nodiscard]] Json RegistryJson();

} // namespace tg::script
