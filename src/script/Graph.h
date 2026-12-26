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
//   ]
// }
//
// Node ids are letters, digits, '_' and '-'. Fields the loader doesn't know
// (an editor's comments, colours, groups) are kept with the graph. Checking
// finds every problem it can and reports each with the node and pin.

#include "script/Nodes.h"

#include <glm/vec2.hpp>

#include <filesystem>
#include <functional>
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

    // "error: node 'add' pin 'amount': expected a whole number"
    [[nodiscard]] std::string Text() const;
};

enum class VariableScope : std::uint8_t
{
    ROOM,
    TANK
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
    std::optional<glm::vec2> position;
    Json extra = Json::object(); // fields the loader doesn't know

    // Filled by checking:
    std::optional<ValueType> wildcard; // the node's T
    int variableIndex = -1;
    std::vector<std::size_t> owners; // event and hook nodes whose chains run (or use) this node

    [[nodiscard]] ValueType InputType(std::size_t pin) const;
    [[nodiscard]] ValueType OutputType(std::size_t pin) const;
};

struct Graph
{
    std::string name;
    std::string description;
    std::vector<Variable> variables;
    std::vector<Node> nodes;
    std::vector<Link> links;
    Json extra = Json::object();

    [[nodiscard]] int FindNode(std::string_view id) const;
    [[nodiscard]] int FindVariable(std::string_view name) const;
    // The link into an input pin, or -1.
    [[nodiscard]] int LinkInto(std::size_t node, std::size_t pin) const;
    // The links out of an output pin.
    [[nodiscard]] std::vector<std::size_t> LinksFrom(std::size_t node, std::size_t pin) const;
};

struct Limits
{
    std::size_t nodes = 4096;
    std::size_t links = 16384;
    std::size_t variables = 256;
    std::size_t nameLength = 128;
    std::size_t descriptionLength = 4096;
    std::size_t idLength = 64;
};

struct CheckOptions
{
    Limits limits;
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

} // namespace tg::script
