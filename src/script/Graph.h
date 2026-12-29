#pragma once

// Node-graph scripts: the file format, loading and checking.
//
// A script file (data/scripts/**.json):
//
// {
//   "format": 1,
//   "name": "Capture the flag",
//   "description": "optional",
//   "variables": [
//     { "name": "captureScore", "type": "int", "scope": "room", "default": 5,
//       "description": "optional" },                        // scope: "room" or "tank"
//     { "name": "streak", "type": "int", "scope": "tank" }
//   ],
//   "nodes": [
//     { "id": "touched", "type": "event.flag_touched", "position": [0, 0] },
//     { "id": "own", "type": "compare.equal" },
//     { "id": "add", "type": "score.add_tank", "inputs": { "amount": 2 } },   // literal pin values
//     { "id": "get", "type": "var.get", "settings": { "variable": "captureScore" } }
//   ],
//   "links": [
//     { "from": "touched.then", "to": "add.exec" },          // node.pin -> node.pin
//     { "from": "touched.tank", "to": "add.tank" }
//   ],
//   "functions": [                                           // optional
//     { "name": "award", "description": "optional", "pure": false,
//       "inputs": [ { "name": "tank", "type": "tank" },
//                   { "name": "points", "type": "int", "default": 1 } ],
//       "outputs": [ { "name": "total", "type": "int" } ],
//       "locals": [ { "name": "sum", "type": "int", "default": 0 } ],
//       "nodes": [ ... ], "links": [ ... ] }
//   ]
// }
//
// A function is a graph of its own, used from the script's graph or another
// function by a "function.call" node ("settings": { "function": "award" })
// whose pins are the function's inputs and outputs. Inside it,
// "function.entry" gives the inputs and "function.return" takes the outputs.
// An action function has exec pins and does things; a pure one only works out
// values. Locals are read and written with var.get and var.set, like the
// script's variables, and start over with each call. Functions can't call
// themselves, handle events, answer hooks, or hold gates or do-once nodes.
//
// Shared functions: a function file (data/scripts/functions/**.json) holds
// functions for any script, and nothing else:
//
// { "format": 1, "library": true, "name": "Team leader", "functions": [ ... ] }
//
// A script takes them in with "imports": ["team_leader"] (the file's path under
// functions/ without ".json") and calls them like its own, so their names may
// not clash. They see only their own inputs and locals and the other functions
// of their file, never the script's variables; a function file imports nothing.
//
// Node ids are letters, digits, '_' and '-'. Fields the loader doesn't know
// (an editor's comments, colours, groups) are kept with the graph. Checking
// finds every problem it can and reports each with the node and pin.

#include "script/Nodes.h"

#include <glm/vec2.hpp>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tg::script
{

struct Diagnostic
{
    enum class Severity : std::uint8_t
    {
        FAILURE,
        WARNING
    };
    Severity severity = Severity::FAILURE;
    std::string node; // node id, or empty for the whole graph
    std::string pin;  // pin name, or empty
    std::string message;
    std::string function{}; // the function whose graph `node` is in; empty: the script's own graph
    std::string import{};   // the function file the problem is in; empty: the script's own file

    // "error: node 'add' pin 'amount': expected a whole number"
    [[nodiscard]] std::string Text() const;
};

enum class VariableScope : std::uint8_t
{
    ROOM,
    TANK,
    LOCAL // a function's: one value per call
};

struct Variable
{
    std::string name;
    std::string description;
    ValueType type;
    VariableScope scope = VariableScope::ROOM;
    Json initial; // the starting value (a literal, or ZeroLiteral)
};

struct PinRef
{
    std::size_t node = 0;
    std::size_t pin = 0; // index into the node's declared inputs or outputs
};

struct Link
{
    PinRef from; // an output
    PinRef to;   // an input
};

struct Node
{
    std::string id;
    std::string type;
    const NodeDecl* decl = nullptr;
    Json literals = Json::object(); // input pin name -> value
    std::string variable;           // var.get / var.set
    std::string function;           // function.call
    std::optional<glm::vec2> position;
    Json extra = Json::object(); // fields the loader doesn't know

    // Filled by checking:
    std::optional<ValueType> wildcard; // the node's T
    int variableIndex = -1;
    std::vector<std::size_t> owners; // event and hook nodes whose chains run (or use) this node

    [[nodiscard]] ValueType InputType(std::size_t pin) const;
    [[nodiscard]] ValueType OutputType(std::size_t pin) const;
};

struct Function;

struct Graph
{
    std::string name;
    std::string description;
    std::vector<Variable> variables;
    std::vector<Node> nodes;
    std::vector<Link> links;
    // Shared so that nodes' declarations stay put when a graph is copied or moved.
    // The script's own, then those it imports.
    std::vector<std::shared_ptr<const Function>> functions;
    std::vector<std::string> imports; // the function files it takes in
    bool library = false;             // a function file: it has functions only, and can't run
    Json extra = Json::object();

    [[nodiscard]] int FindNode(std::string_view id) const;
    [[nodiscard]] int FindVariable(std::string_view name) const;
    [[nodiscard]] int FindFunction(std::string_view name) const;
    // The link into an input pin, or -1.
    [[nodiscard]] int LinkInto(std::size_t node, std::size_t pin) const;
    // The links out of an output pin.
    [[nodiscard]] std::vector<std::size_t> LinksFrom(std::size_t node, std::size_t pin) const;
};

struct Function
{
    std::string name;
    std::string description;
    std::string import; // the function file it comes from; empty: the script's own
    bool pure = false;
    std::vector<PinDecl> inputs;
    std::vector<PinDecl> outputs;
    // Its graph. `variables` is the script's variables (at the same indices as
    // in the script's graph; an imported function can't use them), then the
    // function's locals. `functions` is empty:
    // calls name the script's. Use it only while the script's graph lives:
    // its calls point at other functions' declarations.
    Graph body;
    Json extra = Json::object(); // fields the loader doesn't know

    // The node types its signature makes.
    NodeDecl entry;
    NodeDecl result; // function.return
    NodeDecl call;
};

// Why a function can't hold a node of this type, if it can't. `callee` is the
// function a function.call calls.
[[nodiscard]] std::optional<std::string> WhyNotInFunction(const NodeDecl& decl, const std::string& callee, bool pure);

struct Limits
{
    std::size_t nodes = 4096;  // in the whole script, its functions and imports included
    std::size_t links = 16384; // likewise
    std::size_t functions = 256; // imported ones included
    std::size_t imports = 64;
    std::size_t functionPins = 32; // inputs, and outputs
    std::size_t variables = 256;
    std::size_t nameLength = 128;
    std::size_t descriptionLength = 4096;
    std::size_t idLength = 64;
};

// Reads a function file by the name scripts import it by; null (and an error) if it can't be read.
using ImportLoader = std::function<std::shared_ptr<const Json>(const std::string& name, std::string& error)>;

struct CheckOptions
{
    Limits limits;
    // Where "imports" come from (see ImportsFrom). Without it a script that imports is refused.
    ImportLoader imports{};
    // When set, entity literals (GUIDs) must name an entity of this map.
    std::function<bool(const Guid&)> entityExists;
};

struct CheckResult
{
    Graph graph; // as far as it could be read
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] std::size_t Errors() const;
    [[nodiscard]] std::size_t Warnings() const;
    [[nodiscard]] bool Ok() const
    {
        return Errors() == 0;
    }
};

inline constexpr int SCRIPT_FORMAT = 1;

[[nodiscard]] CheckResult CheckGraph(const Json& source, const CheckOptions& options = {});
[[nodiscard]] CheckResult LoadGraphFile(const std::filesystem::path& file, const CheckOptions& options = {});

// Script names are paths under data/scripts/ without ".json" ("modes/ctf"):
// letters, digits, '_', '-' and '/' between parts; nothing that leaves the folder.
[[nodiscard]] bool IsValidScriptName(std::string_view name);
[[nodiscard]] std::filesystem::path ScriptPath(const std::filesystem::path& dataDir, std::string_view name);

// The script name of a function file ("functions/team_leader"), and the loader of a data folder's.
inline constexpr std::string_view FUNCTION_FOLDER = "functions/";
[[nodiscard]] std::string FunctionFileName(std::string_view import);
[[nodiscard]] ImportLoader ImportsFrom(std::filesystem::path dataDir);

} // namespace tg::script
