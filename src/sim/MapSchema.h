#pragma once

// A description of every map entity component: its fields, their types,
// limits and defaults, and which components go together. The editor builds
// its inspector from it; a test checks it against the map loader (sim/Map.cpp),
// so the two can't drift apart.

#include "core/Json.h"

#include <limits>
#include <string>
#include <vector>

namespace tg::sim
{

enum class FieldType
{
    NUMBER,  // a JSON number
    INTEGER, // a whole number
    VEC2,    // [x, y]
    VEC3,    // [x, y, z]
    TEXT,
    BOOL,
    CHOICE,   // one of `choices`
    PREFAB,   // a prefab name (data/prefabs/)
    MODEL,    // a model name (data/models/)
    MATERIAL, // a map material's name (defs/materials.json); an unknown one looks like the fallback
    KEYS,     // mover keyframes: [{ "time", "position", "yaw" }, ...]
    MOVERS,   // ids of triggered movers
};

struct FieldSpec
{
    std::string key;
    std::string label;
    FieldType type = FieldType::NUMBER;
    double min = -std::numeric_limits<double>::infinity();
    double max = std::numeric_limits<double>::infinity();
    bool minExclusive = false; // must be above min (sizes)
    bool required = false;     // the loader fails without it
    Json fallback;             // the loader's value when it is missing; new components start with it
    std::vector<std::string> choices;
    // Shown and written only when the component's `whenKey` field is one of `whenValues`
    // (a cylinder's radius and height; a box's size).
    std::string whenKey;
    std::vector<std::string> whenValues;
    std::string whenDefault; // the condition field's value when it is missing
    std::string help;
};

struct ComponentSpec
{
    std::string key;
    std::string label;
    std::string help;
    std::vector<FieldSpec> fields;
    std::vector<std::string> needs;    // one of these must be on the entity too
    std::vector<std::string> excludes; // none of these may be
};

// The components of a plain entity, in the order the inspector shows them.
const std::vector<ComponentSpec>& ComponentSchema();
const ComponentSpec* FindComponent(const std::string& key);
const FieldSpec* FindField(const ComponentSpec& component, const std::string& key);
// The fields shown for a component as it is now (those whose condition holds).
bool FieldApplies(const FieldSpec& field, const Json& component);
// A new component with its defaults.
Json DefaultComponent(const ComponentSpec& component);

// The transform and the map header, described the same way.
const std::vector<FieldSpec>& TransformSchema();
const std::vector<FieldSpec>& HeaderSchema(); // name, author, license, url and size

// Checks one value against a field: the right type and inside the limits.
// Returns an empty string, or what is wrong ("must be above 0").
std::string CheckValue(const FieldSpec& field, const Json& value);

} // namespace tg::sim
