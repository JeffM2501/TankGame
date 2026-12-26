#include "sim/MapSchema.h"

#include "sim/Map.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace tg::sim {

namespace {

constexpr double kMax = Map::kMaxCoordinate;
constexpr double kDay = 86400.0;
constexpr double kTeams = 3.0; // teams are 0-3

FieldSpec number(std::string key, std::string label, double min, double max, Json fallback, std::string help = {},
                 bool minExclusive = false)
{
    FieldSpec f;
    f.key = std::move(key);
    f.label = std::move(label);
    f.type = FieldType::Number;
    f.min = min;
    f.max = max;
    f.minExclusive = minExclusive;
    f.fallback = std::move(fallback);
    f.help = std::move(help);
    return f;
}

FieldSpec integer(std::string key, std::string label, double min, double max, Json fallback, std::string help = {})
{
    FieldSpec f = number(std::move(key), std::move(label), min, max, std::move(fallback), std::move(help));
    f.type = FieldType::Integer;
    return f;
}

FieldSpec vec(FieldType type, std::string key, std::string label, double min, double max, bool minExclusive,
              Json fallback, std::string help = {})
{
    FieldSpec f = number(std::move(key), std::move(label), min, max, std::move(fallback), std::move(help), minExclusive);
    f.type = type;
    return f;
}

FieldSpec text(std::string key, std::string label, Json fallback, std::string help = {})
{
    FieldSpec f;
    f.key = std::move(key);
    f.label = std::move(label);
    f.type = FieldType::Text;
    f.max = static_cast<double>(Map::kMaxNameLength);
    f.fallback = std::move(fallback);
    f.help = std::move(help);
    return f;
}

FieldSpec material(std::string key, std::string label, Json fallback, std::string help)
{
    FieldSpec f = text(std::move(key), std::move(label), std::move(fallback), std::move(help));
    f.type = FieldType::Material;
    return f;
}

FieldSpec choice(std::string key, std::string label, std::vector<std::string> choices, std::string fallback,
                 std::string help = {})
{
    FieldSpec f;
    f.key = std::move(key);
    f.label = std::move(label);
    f.type = FieldType::Choice;
    f.choices = std::move(choices);
    f.fallback = std::move(fallback);
    f.help = std::move(help);
    return f;
}

FieldSpec flag(std::string key, std::string label, bool fallback, std::string help)
{
    FieldSpec f;
    f.key = std::move(key);
    f.label = std::move(label);
    f.type = FieldType::Bool;
    f.fallback = fallback;
    f.help = std::move(help);
    return f;
}

// A shape's type-dependent fields (a missing type is a box).
FieldSpec whenShape(FieldSpec f, std::vector<std::string> types)
{
    f.whenKey = "type";
    f.whenValues = std::move(types);
    f.whenDefault = "box";
    return f;
}

FieldSpec required(FieldSpec f)
{
    f.required = true;
    return f;
}

std::vector<ComponentSpec> buildSchema()
{
    std::vector<ComponentSpec> s;

    s.push_back({"shape", "Shape", "A solid block tanks collide with. Its position is the bottom centre.",
                 {
                     choice("type", "Type", {"box", "ramp", "cylinder"}, "box",
                            "A ramp rises along the entity's facing, so tanks drive up it facing its yaw."),
                     required(whenShape(vec(FieldType::Vec3, "size", "Size (w, h, d)", 0, kMax, true,
                                            Json::array({4, 2, 4})),
                                        {"box", "ramp"})),
                     required(whenShape(number("radius", "Radius", 0, kMax / 2, 2, {}, true), {"cylinder"})),
                     required(whenShape(number("height", "Height", 0, kMax, 2, {}, true), {"cylinder"})),
                     material("material", "Material", "box",
                              "How it looks: a material from data/defs/materials.json (the editor's Materials panel)"),
                 },
                 {},
                 {}});
    s.push_back({"spawn", "Spawn", "Where tanks of a team appear; inside the radius they can change loadout.",
                 {integer("team", "Team", 0, kTeams, 0, "0 red, 1 blue, 2 green, 3 yellow"),
                  number("radius", "Zone radius", 0, kMax, 10)},
                 {},
                 {"mover"}});
    s.push_back({"pickup", "Pickup", "Gives armour or ammunition, then comes back after a while.",
                 {required(choice("type", "Type", {"armor", "ammo"}, "armor")),
                  number("respawn", "Respawn (s)", 0, kDay, 20)},
                 {},
                 {"mover"}});
    s.push_back({"flag", "Flag", "A capture-the-flag base: the team's flag and its capture zone.",
                 {integer("team", "Team", 0, kTeams, 0, "0 red, 1 blue, 2 green, 3 yellow")},
                 {},
                 {"mover"}});
    s.push_back({"target", "Target", "A practice target that breaks and comes back. Needs a box shape.",
                 {number("hp", "Hit points", 0, 1.0e6, 100, {}, true), number("respawn", "Respawn (s)", 0, kDay, 3)},
                 {"shape"},
                 {"model", "mover"}});
    {
        FieldSpec name;
        name.key = "name";
        name.label = "Model";
        name.type = FieldType::Model;
        name.required = true;
        name.fallback = "props/crate";
        s.push_back({"model", "Model", "A model from data/models/, drawn at the entity, with its own colliders.",
                     {name, vec(FieldType::Vec3, "tint", "Tint (r, g, b)", 0, 16, false, Json::array({1, 1, 1})),
                      flag("collision", "Collides", true, "Off: decoration that tanks drive through."),
                      text("material", "Collider material", "prop")},
                     {},
                     {"target"}});
    }
    {
        FieldSpec path;
        path.key = "path";
        path.label = "Path";
        path.type = FieldType::Keys;
        path.required = true;
        path.fallback = Json::parse(R"([{ "time": 0 }, { "time": 2, "position": [0, 4, 0], "yaw": 0 }])");
        path.help = "Offsets from where the entity rests; the first key is time 0 with no offset.";
        s.push_back({"mover", "Mover", "Moves the entity's shape and model along a path.",
                     {choice("mode", "Mode", {"loop", "pingpong", "triggered"}, "loop",
                             "Triggered: waits at the start until a trigger fires it."),
                      path, number("hold", "Hold (s)", 0, MoverComponent::kMaxDuration, 2,
                                   "Triggered: how long it stays at the end.")},
                     {"shape", "model"},
                     {"target", "spawn", "pickup", "flag", "trigger"}});
    }
    {
        FieldSpec movers;
        movers.key = "movers";
        movers.label = "Starts movers";
        movers.type = FieldType::Movers;
        movers.fallback = Json::array();
        movers.help = "Triggered movers started while a tank is inside.";
        s.push_back({"trigger", "Trigger", "A zone that starts movers, and that scripts hear tanks enter and leave.",
                     {required(vec(FieldType::Vec3, "size", "Size (w, h, d)", 0, kMax, true, Json::array({8, 4, 8}))),
                      integer("team", "Team", -1, kTeams, -1, "-1 any team"), movers},
                     {},
                     {"mover"}});
    }
    return s;
}

} // namespace

const std::vector<ComponentSpec>& componentSchema()
{
    static const std::vector<ComponentSpec> schema = buildSchema();
    return schema;
}

const ComponentSpec* findComponent(const std::string& key)
{
    for (const ComponentSpec& c : componentSchema())
        if (c.key == key)
            return &c;
    return nullptr;
}

const FieldSpec* findField(const ComponentSpec& component, const std::string& key)
{
    for (const FieldSpec& f : component.fields)
        if (f.key == key)
            return &f;
    return nullptr;
}

bool fieldApplies(const FieldSpec& field, const Json& component)
{
    if (field.whenKey.empty())
        return true;
    std::string value = field.whenDefault;
    if (component.is_object())
        if (const auto it = component.find(field.whenKey); it != component.end() && it->is_string())
            value = it->get<std::string>();
    return std::find(field.whenValues.begin(), field.whenValues.end(), value) != field.whenValues.end();
}

Json defaultComponent(const ComponentSpec& component)
{
    Json j = Json::object();
    for (const FieldSpec& f : component.fields)
        if (fieldApplies(f, j))
            j[f.key] = f.fallback;
    return j;
}

const std::vector<FieldSpec>& transformSchema()
{
    static const std::vector<FieldSpec> fields = {
        vec(FieldType::Vec3, "position", "Position (x, y, z)", -kMax, kMax, false, Json::array({0, 0, 0})),
        number("yaw", "Yaw (degrees)", -3600, 3600, 0),
    };
    return fields;
}

const std::vector<FieldSpec>& headerSchema()
{
    static const std::vector<FieldSpec> fields = [] {
        std::vector<FieldSpec> f = {text("name", "Name", "untitled"), text("author", "Author", ""),
                                    text("license", "License", "", "For example CC0-1.0 or CC-BY-4.0"),
                                    text("url", "Web page", "")};
        for (std::size_t i = 1; i < f.size(); ++i)
            f[i].max = static_cast<double>(Map::kMaxTextLength);
        f.push_back(vec(FieldType::Vec2, "size", "Playable size (width, depth)", 0, 2 * kMax, true,
                        Json::array({200, 200})));
        return f;
    }();
    return fields;
}

std::string checkValue(const FieldSpec& field, const Json& value)
{
    const auto inRange = [&](const Json& v) -> std::string {
        if (!v.is_number())
            return "must be a number";
        const double d = v.get<double>();
        if (!std::isfinite(d))
            return "must be a number";
        if (field.type == FieldType::Integer && d != std::floor(d))
            return "must be a whole number";
        if (field.minExclusive ? !(d > field.min) : d < field.min)
            return std::format("must be {} {}", field.minExclusive ? "above" : "at least", field.min);
        if (d > field.max)
            return std::format("must be at most {}", field.max);
        return {};
    };
    switch (field.type) {
    case FieldType::Number:
    case FieldType::Integer:
        return inRange(value);
    case FieldType::Vec2:
    case FieldType::Vec3: {
        const std::size_t n = field.type == FieldType::Vec2 ? 2 : 3;
        if (!value.is_array() || value.size() != n)
            return std::format("must be {} numbers", n);
        for (const Json& v : value)
            if (auto why = inRange(v); !why.empty())
                return why;
        return {};
    }
    case FieldType::Text:
    case FieldType::Material:
        if (!value.is_string())
            return "must be text";
        if (static_cast<double>(value.get_ref<const std::string&>().size()) > field.max)
            return std::format("must be at most {} characters", field.max);
        return {};
    case FieldType::Bool:
        return value.is_boolean() ? std::string() : "must be true or false";
    case FieldType::Choice:
        if (!value.is_string() ||
            std::find(field.choices.begin(), field.choices.end(), value.get<std::string>()) == field.choices.end())
            return "is not one of the choices";
        return {};
    case FieldType::Prefab:
    case FieldType::Model:
        return value.is_string() && isValidPrefabName(value.get<std::string>()) ? std::string()
                                                                                 : "is not a valid name";
    case FieldType::Keys:
        return value.is_array() ? std::string() : "must be a list of keys";
    case FieldType::Movers:
        return value.is_array() ? std::string() : "must be a list of ids";
    }
    return {};
}

} // namespace tg::sim
