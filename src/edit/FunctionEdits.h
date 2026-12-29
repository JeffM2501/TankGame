#pragma once

// Edits to a script's functions (script/Graph.h): making, renaming and
// removing them, changing their inputs, outputs and variables, and turning
// part of a graph into one. An edit to a signature carries through: a renamed
// input keeps its links and values at every call. Like GraphEdits, each
// returns one undoable step, or none with a reason.

#include "edit/GraphEdits.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace tg::edit
{

enum class FunctionSide : std::uint8_t
{
    INPUTS,
    OUTPUTS
};

// Imports: a script takes in a function file by name ("team_leader").
GraphEdits AddImport(const MapDocument& doc, const std::string& import);
// Refused while something calls one of its functions.
GraphEdits RemoveImport(const MapDocument& doc, const std::string& import);

// Moves a function out of the script into a function file of its own, with the
// functions it calls, and imports that. The caller writes the file first.
// Refused if one of them uses the script's variables or an imported function.
struct SharedFunction
{
    GraphEdits edits; // to the script
    DocJson file;     // the new function file
    std::vector<std::string> moved;
};
SharedFunction ShareFunction(const MapDocument& doc, const std::string& name, const std::string& import);

// A name no function of the script has yet ("award", "award_2").
std::string NewFunctionName(const MapDocument& doc, const std::string& base);
// Who calls a function: (the function whose graph the call is in, the call's node id).
std::vector<std::pair<std::string, std::string>> FunctionCalls(const MapDocument& doc, const std::string& name);

// A new function: an entry linked to a return, or (pure) an int output to work out.
GraphEdits AddFunction(const MapDocument& doc, const std::string& name, bool pure);
// Refused while something calls it.
GraphEdits RemoveFunction(const MapDocument& doc, const std::string& name);
GraphEdits RenameFunction(const MapDocument& doc, const std::string& name, const std::string& newName);
// Refused if the function holds something a pure one can't, or a pure function calls it.
GraphEdits SetFunctionPure(const MapDocument& doc, const std::string& name, bool pure);

GraphEdits AddFunctionPin(const MapDocument& doc, const std::string& function, FunctionSide side);
// Takes its links and values at every call, and inside the function, with it.
GraphEdits RemoveFunctionPin(const MapDocument& doc, const std::string& function, FunctionSide side,
                             std::size_t index);
GraphEdits RenameFunctionPin(const MapDocument& doc, const std::string& function, FunctionSide side, std::size_t index,
                             const std::string& newName);
// Values that don't fit the new type go; links that don't are left for the checker to report.
GraphEdits SetFunctionPinType(const MapDocument& doc, const std::string& function, FunctionSide side,
                              std::size_t index, const std::string& type);
// Moves a pin up (-1) or down (+1) the list.
GraphEdits MoveFunctionPin(const MapDocument& doc, const std::string& function, FunctionSide side, std::size_t index,
                           int by);

// Renames a variable of the script (`function` empty) or a function's local, and the nodes that use it.
GraphEdits RenameGraphVariable(const MapDocument& doc, const std::string& function, std::size_t index,
                               const std::string& newName);

// Turns nodes of a graph into a function, with a call in their place. What
// comes in from the other nodes becomes its inputs, what the others use its
// outputs. The script does the same as before, so it is refused when it
// couldn't: the nodes must be one chain, run from one place and going on to
// at most one, not out of the middle of a loop or sequence. A pure node that
// others use too is copied, and stays.
struct ExtractedFunction
{
    GraphEdits edits;
    std::string call;               // the call node's id
    std::vector<std::string> moved; // the nodes that are only in the function now
    std::string note;               // what the user should know: a value now read once, say
};
ExtractedFunction ExtractFunction(const GraphRef& graph, const std::vector<std::string>& ids, const std::string& name,
                                  const script::CheckOptions& options = {});

} // namespace tg::edit
