#pragma once

// The parts of a file entity the outliner and inspector show, and the edits
// that change them. Values are typed as text and checked here.

#include "edit/MapDocument.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace tg::edit
{

// The inspector's fields.
enum class Field
{
    NAME,
    X,
    Y,
    Z,
    YAW
};

struct EntityInfo
{
    std::string id;
    std::string name;    // may be empty
    std::string summary; // what it is: "box (wall)", "prefab twin_bases/base", "spawn team 0", ...
    double x = 0, y = 0, z = 0, yaw = 0;
    std::vector<std::string> components; // keys other than id, name and transform, in file order
};

EntityInfo DescribeEntity(const DocJson& entity);

// A number as the inspector shows it (shortest exact form: 34, 1.5, -0.25).
std::string FormatNumber(double value);
// A number as typed; nullopt if it isn't one (or isn't finite).
std::optional<double> ParseNumber(const std::string& text);
// A number as written into the file: whole numbers stay integers, like the
// hand-written maps.
DocJson NumberJson(double value);

// The text a field shows for an entity.
std::string FieldText(const EntityInfo& info, Field field);

// The edits that set a field of entity `index` to `text`. nullopt (with a
// reason) if the text is not valid for the field; an empty list if it is
// what the entity already has.
std::optional<std::vector<DocEdit>> FieldEdits(const MapDocument& doc, std::size_t index, Field field,
                                               const std::string& text, std::string* error);

std::string FieldLabel(Field field);

} // namespace tg::edit
