#include "sim/MapSchema.h"

#include "sim/Map.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace tg::sim
{

namespace
{

constexpr double MAX = Map::MAX_COORDINATE;
constexpr double DAY = 86400.0;
constexpr double TEAMS = 3.0; // teams are 0-3

FieldSpec Number(std::string key, std::string label, double min, double max, Json fallback, std::string help = {},
                 bool minExclusive = false)
{
    FieldSpec f;
    f.key = std::move(key);
    f.label = std::move(label);
    f.type = FieldType::NUMBER;
    f.min = min;
    f.max = max;
    f.minExclusive = minExclusive;
    f.fallback = std::move(fallback);
    f.help = std::move(help);
    return f;
}

FieldSpec Integer(std::string key, std::string label, double min, double max, Json fallback, std::string help = {})
{
    FieldSpec f = Number(std::move(key), std::move(label), min, max, std::move(fallback), std::move(help));
    f.type = FieldType::INTEGER;
    return f;
}

FieldSpec Vec(FieldType type, std::string key, std::string label, double min, double max, bool minExclusive,
              Json fallback, std::string help = {})
{
    FieldSpec f =
        Number(std::move(key), std::move(label), min, max, std::move(fallback), std::move(help), minExclusive);
    f.type = type;
    return f;
}

FieldSpec Text(std::string key, std::string label, Json fallback, std::string help = {})
{
    FieldSpec f;
    f.key = std::move(key);
    f.label = std::move(label);
    f.type = FieldType::TEXT;
    f.max = static_cast<double>(Map::MAX_NAME_LENGTH);
    f.fallback = std::move(fallback);
    f.help = std::move(help);
    return f;
}

FieldSpec Material(std::string key, std::string label, Json fallback, std::string help)
{
    FieldSpec f = Text(std::move(key), std::move(label), std::move(fallback), std::move(help));
    f.type = FieldType::MATERIAL;
    return f;
}

FieldSpec Choice(std::string key, std::string label, std::vector<std::string> choices, std::string fallback,
                 std::string help = {})
{
    FieldSpec f;
    f.key = std::move(key);
    f.label = std::move(label);
    f.type = FieldType::CHOICE;
    f.choices = std::move(choices);
    f.fallback = std::move(fallback);
    f.help = std::move(help);
    return f;
}

FieldSpec Flag(std::string key, std::string label, bool fallback, std::string help)
{
    FieldSpec f;
    f.key = std::move(key);
    f.label = std::move(label);
    f.type = FieldType::BOOL;
    f.fallback = fallback;
    f.help = std::move(help);
    return f;
}

// A shape's type-dependent fields (a missing type is a box).
FieldSpec WhenShape(FieldSpec f, std::vector<std::string> types)
{
    f.whenKey = "type";
    f.whenValues = std::move(types);
    f.whenDefault = "box";
    return f;
}

FieldSpec Required(FieldSpec f)
{
    f.required = true;
    return f;
}

std::vector<ComponentSpec> BuildSchema()
{
    std::vector<ComponentSpec> s;

    s.push_back(
        {"shape",
         "Shape",
         "A solid block tanks collide with. Its position is the bottom centre.",
         {
             Choice("type", "Type", {"box", "ramp", "cylinder"}, "box",
                    "A ramp rises along the entity's facing, so tanks drive up it facing its yaw."),
             Required(WhenShape(Vec(FieldType::VEC3, "size", "Size (w, h, d)", 0, MAX, true, Json::array({4, 2, 4})),
                                {"box", "ramp"})),
             Required(WhenShape(Number("radius", "Radius", 0, MAX / 2, 2, {}, true), {"cylinder"})),
             Required(WhenShape(Number("height", "Height", 0, MAX, 2, {}, true), {"cylinder"})),
             Material("material", "Material", "box",
                      "How it looks: a material from data/defs/materials.json (the editor's Materials panel)"),
         },
         {},
         {}});
    s.push_back({"spawn",
                 "Spawn",
                 "Where tanks of a team appear; inside the radius they can change loadout.",
                 {Integer("team", "Team", 0, TEAMS, 0, "0 red, 1 blue, 2 green, 3 yellow"),
                  Number("radius", "Zone radius", 0, MAX, 10)},
                 {},
                 {"mover"}});
    s.push_back(
        {"pickup",
         "Pickup",
         "Gives armour or ammunition, then comes back after a while.",
         {Required(Choice("type", "Type", {"armor", "ammo"}, "armor")), Number("respawn", "Respawn (s)", 0, DAY, 20)},
         {},
         {"mover"}});
    s.push_back({"flag",
                 "Flag",
                 "A capture-the-flag base: the team's flag and its capture zone.",
                 {Integer("team", "Team", 0, TEAMS, 0, "0 red, 1 blue, 2 green, 3 yellow")},
                 {},
                 {"mover"}});
    s.push_back({"target",
                 "Target",
                 "A practice target that breaks and comes back. Needs a box shape.",
                 {Number("hp", "Hit points", 0, 1.0e6, 100, {}, true), Number("respawn", "Respawn (s)", 0, DAY, 3)},
                 {"shape"},
                 {"model", "mover"}});
    {
        FieldSpec name;
        name.key = "name";
        name.label = "Model";
        name.type = FieldType::MODEL;
        name.required = true;
        name.fallback = "props/crate";
        s.push_back({"model",
                     "Model",
                     "A model from data/models/, drawn at the entity, with its own colliders.",
                     {name, Vec(FieldType::VEC3, "tint", "Tint (r, g, b)", 0, 16, false, Json::array({1, 1, 1})),
                      Flag("collision", "Collides", true, "Off: decoration that tanks drive through."),
                      Text("material", "Collider material", "prop")},
                     {},
                     {"target"}});
    }
    {
        FieldSpec path;
        path.key = "path";
        path.label = "Path";
        path.type = FieldType::KEYS;
        path.required = true;
        path.fallback = Json::parse(R"([{ "time": 0 }, { "time": 2, "position": [0, 4, 0], "yaw": 0 }])");
        path.help = "Offsets from where the entity rests; the first key is time 0 with no offset.";
        s.push_back({"mover",
                     "Mover",
                     "Moves the entity's shape and model along a path.",
                     {Choice("mode", "Mode", {"loop", "pingpong", "triggered"}, "loop",
                             "Triggered: waits at the start until a trigger fires it."),
                      path,
                      Number("hold", "Hold (s)", 0, MoverComponent::MAX_DURATION, 2,
                             "Triggered: how long it stays at the end.")},
                     {"shape", "model"},
                     {"target", "spawn", "pickup", "flag", "trigger"}});
    }
    {
        FieldSpec movers;
        movers.key = "movers";
        movers.label = "Starts movers";
        movers.type = FieldType::MOVERS;
        movers.fallback = Json::array();
        movers.help = "Triggered movers started while a tank is inside.";
        s.push_back({"trigger",
                     "Trigger",
                     "A zone that starts movers, and that scripts hear tanks enter and leave.",
                     {Required(Vec(FieldType::VEC3, "size", "Size (w, h, d)", 0, MAX, true, Json::array({8, 4, 8}))),
                      Integer("team", "Team", -1, TEAMS, -1, "-1 any team"), movers},
                     {},
                     {"mover"}});
    }
    return s;
}

} // namespace

const std::vector<ComponentSpec>& ComponentSchema()
{
    static const std::vector<ComponentSpec> schema = BuildSchema();
    return schema;
}

const ComponentSpec* FindComponent(const std::string& key)
{
    for (const ComponentSpec& c : ComponentSchema())
    {
        if (c.key == key)
        {
            return &c;
        }
    }
    return nullptr;
}

const FieldSpec* FindField(const ComponentSpec& component, const std::string& key)
{
    for (const FieldSpec& f : component.fields)
    {
        if (f.key == key)
        {
            return &f;
        }
    }
    return nullptr;
}

bool FieldApplies(const FieldSpec& field, const Json& component)
{
    if (field.whenKey.empty())
    {
        return true;
    }
    std::string value = field.whenDefault;
    if (component.is_object())
    {
        if (const auto it = component.find(field.whenKey); it != component.end() && it->is_string())
        {
            value = it->get<std::string>();
        }
    }
    return std::find(field.whenValues.begin(), field.whenValues.end(), value) != field.whenValues.end();
}

Json DefaultComponent(const ComponentSpec& component)
{
    Json j = Json::object();
    for (const FieldSpec& f : component.fields)
    {
        if (FieldApplies(f, j))
        {
            j[f.key] = f.fallback;
        }
    }
    return j;
}

const std::vector<FieldSpec>& TransformSchema()
{
    static const std::vector<FieldSpec> fields = {
        Vec(FieldType::VEC3, "position", "Position (x, y, z)", -MAX, MAX, false, Json::array({0, 0, 0})),
        Number("yaw", "Yaw (degrees)", -3600, 3600, 0),
    };
    return fields;
}

const std::vector<FieldSpec>& HeaderSchema()
{
    static const std::vector<FieldSpec> fields = []
    {
        std::vector<FieldSpec> f = {Text("name", "Name", "untitled"), Text("author", "Author", ""),
                                    Text("license", "License", "", "For example CC0-1.0 or CC-BY-4.0"),
                                    Text("url", "Web page", "")};
        for (std::size_t i = 1; i < f.size(); ++i)
        {
            f[i].max = static_cast<double>(Map::MAX_TEXT_LENGTH);
        }
        f.push_back(
            Vec(FieldType::VEC2, "size", "Playable size (width, depth)", 0, 2 * MAX, true, Json::array({200, 200})));
        return f;
    }();
    return fields;
}

std::string CheckValue(const FieldSpec& field, const Json& value)
{
    const auto inRange = [&](const Json& v) -> std::string
    {
        if (!v.is_number())
        {
            return "must be a number";
        }
        const double d = v.get<double>();
        if (!std::isfinite(d))
        {
            return "must be a number";
        }
        if (field.type == FieldType::INTEGER && d != std::floor(d))
        {
            return "must be a whole number";
        }
        if (field.minExclusive ? !(d > field.min) : d < field.min)
        {
            return std::format("must be {} {}", field.minExclusive ? "above" : "at least", field.min);
        }
        if (d > field.max)
        {
            return std::format("must be at most {}", field.max);
        }
        return {};
    };
    switch (field.type)
    {
    case FieldType::NUMBER:
    case FieldType::INTEGER:
        return inRange(value);
    case FieldType::VEC2:
    case FieldType::VEC3:
    {
        const std::size_t n = field.type == FieldType::VEC2 ? 2 : 3;
        if (!value.is_array() || value.size() != n)
        {
            return std::format("must be {} numbers", n);
        }
        for (const Json& v : value)
        {
            if (auto why = inRange(v); !why.empty())
            {
                return why;
            }
        }
        return {};
    }
    case FieldType::TEXT:
    case FieldType::MATERIAL:
        if (!value.is_string())
        {
            return "must be text";
        }
        if (static_cast<double>(value.get_ref<const std::string&>().size()) > field.max)
        {
            return std::format("must be at most {} characters", field.max);
        }
        return {};
    case FieldType::BOOL:
        return value.is_boolean() ? std::string() : "must be true or false";
    case FieldType::CHOICE:
        if (!value.is_string() ||
            std::find(field.choices.begin(), field.choices.end(), value.get<std::string>()) == field.choices.end())
        {
            return "is not one of the choices";
        }
        return {};
    case FieldType::PREFAB:
    case FieldType::MODEL:
        return value.is_string() && IsValidPrefabName(value.get<std::string>()) ? std::string() : "is not a valid name";
    case FieldType::KEYS:
        return value.is_array() ? std::string() : "must be a list of keys";
    case FieldType::MOVERS:
        return value.is_array() ? std::string() : "must be a list of ids";
    }
    return {};
}

} // namespace tg::sim
