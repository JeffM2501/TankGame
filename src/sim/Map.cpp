#include "sim/Map.h"

#include "core/Hash.h"
#include "sim/Collision.h"
#include "sim/ModelCollision.h"

#include <glm/trigonometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace tg::sim
{

namespace
{

bool Fail(std::string* error, const std::string& message)
{
    if (error)
    {
        *error = message;
    }
    return false;
}

// A prefab instance being expanded: where it sits in the world and what
// derives its children's ids and names.
struct Placement
{
    TransformComponent transform; // world space
    Guid instance;                // null at the map's top level
    std::string namePrefix;       // "outer/inner/" or empty
};

// Rotation about Y as RotateY does, exact for quarter turns so mirrored
// prefab instances line up to the bit.
glm::vec3 RotateYDegrees(const glm::vec3& v, float degrees)
{
    float r = std::fmod(degrees, 360.0f);
    if (r < 0.0f)
    {
        r += 360.0f;
    }
    float c = 0.0f, s = 0.0f;
    if (r == 0.0f)
    {
        c = 1.0f;
    }
    else if (r == 90.0f)
    {
        s = 1.0f;
    }
    else if (r == 180.0f)
    {
        c = -1.0f;
    }
    else if (r == 270.0f)
    {
        s = -1.0f;
    }
    else
    {
        // C libraries disagree on sin and cos in the last bit; rounding to
        // 0.1 mm makes a compiled map the same bytes on every platform.
        const glm::vec3 turned = RotateY(v, glm::radians(degrees));
        const auto round = [](float x)
        {
            return static_cast<float>(std::round(static_cast<double>(x) * 10000.0) / 10000.0);
        };
        return {round(turned.x), turned.y, round(turned.z)};
    }
    return {v.x * c + v.z * s, v.y, -v.x * s + v.z * c};
}

TransformComponent Compose(const TransformComponent& parent, const TransformComponent& local)
{
    TransformComponent world;
    world.position = parent.position + RotateYDegrees(local.position, parent.yawDegrees);
    world.yawDegrees = parent.yawDegrees + local.yawDegrees;
    if (parent.yawDegrees != 0.0f)
    { // keep authored yaws as written; wrap composed ones to (-180, 180]
        world.yawDegrees = std::fmod(world.yawDegrees, 360.0f);
        if (world.yawDegrees > 180.0f)
        {
            world.yawDegrees -= 360.0f;
        }
        else if (world.yawDegrees <= -180.0f)
        {
            world.yawDegrees += 360.0f;
        }
    }
    return world;
}

std::optional<Guid> ReadId(const Json& j, const std::string& where, std::string* error)
{
    const auto id = j.find("id");
    if (id == j.end() || !id->is_string())
    {
        Fail(error, where + ": missing \"id\"");
        return std::nullopt;
    }
    const auto guid = Guid::Parse(id->get<std::string>());
    if (!guid || guid->IsNull())
    {
        Fail(error, where + ": invalid id");
        return std::nullopt;
    }
    return guid;
}

std::optional<TransformComponent> ReadTransform(const Json& j)
{
    TransformComponent t;
    if (const auto it = j.find("transform"); it != j.end())
    {
        // at().get() rather than JsonGetOr so malformed values are reported, not ignored.
        if (it->contains("position"))
        {
            t.position = it->at("position").get<glm::vec3>();
        }
        if (it->contains("yaw"))
        {
            t.yawDegrees = it->at("yaw").get<float>();
        }
    }
    return t;
}

// Components of a plain entity (id, name and transform are read by the caller).
bool ParseComponents(const Json& j, const std::string& label, MapEntity& e, std::string* error)
{
    if (const auto s = j.find("shape"); s != j.end())
    {
        ShapeComponent shape;
        const std::string type = JsonGetOr<std::string>(*s, "type", "box");
        if (type == "box" || type == "ramp")
        {
            shape.type = type == "box" ? ShapeType::BOX : ShapeType::RAMP;
            shape.size = s->at("size").get<glm::vec3>();
        }
        else if (type == "cylinder")
        {
            shape.type = ShapeType::CYLINDER;
            const float radius = s->at("radius").get<float>();
            shape.size = {2.0f * radius, s->at("height").get<float>(), 2.0f * radius};
        }
        else
        {
            return Fail(error, label + ": unknown shape type '" + type + "'");
        }
        shape.material = JsonGetOr<std::string>(*s, "material", shape.material);
        if (shape.size.x <= 0.0f || shape.size.y <= 0.0f || shape.size.z <= 0.0f)
        {
            return Fail(error, label + ": shape size must be positive");
        }
        e.shape = shape;
    }
    if (const auto s = j.find("spawn"); s != j.end())
    {
        e.spawn = SpawnComponent{JsonGetOr(*s, "team", 0), JsonGetOr(*s, "radius", 10.0f)};
    }
    if (const auto p = j.find("pickup"); p != j.end())
    {
        PickupComponent pickup;
        const std::string type = p->at("type").get<std::string>();
        if (type == "armor")
        {
            pickup.type = PickupType::ARMOR;
        }
        else if (type == "ammo")
        {
            pickup.type = PickupType::AMMO;
        }
        else
        {
            return Fail(error, label + ": unknown pickup type '" + type + "'");
        }
        pickup.respawnTime = JsonGetOr(*p, "respawn", pickup.respawnTime);
        e.pickup = pickup;
    }
    if (const auto f = j.find("flag"); f != j.end())
    {
        FlagComponent flag{JsonGetOr(*f, "team", 0)};
        if (flag.team < 0 || flag.team >= 4)
        {
            return Fail(error, label + ": flag team must be 0-3");
        }
        e.flag = flag;
    }
    if (const auto t = j.find("target"); t != j.end())
    {
        if (!e.shape || e.shape->type != ShapeType::BOX)
        {
            return Fail(error, label + ": target needs a box shape");
        }
        TargetComponent target;
        target.hitPoints = JsonGetOr(*t, "hp", target.hitPoints);
        target.respawnTime = JsonGetOr(*t, "respawn", target.respawnTime);
        e.target = target;
    }
    if (const auto m = j.find("mover"); m != j.end())
    {
        MoverComponent mover;
        const std::string mode = JsonGetOr<std::string>(*m, "mode", "loop");
        if (mode == "loop")
        {
            mover.mode = MoverMode::LOOP;
        }
        else if (mode == "pingpong")
        {
            mover.mode = MoverMode::PING_PONG;
        }
        else if (mode == "triggered")
        {
            mover.mode = MoverMode::TRIGGERED;
        }
        else
        {
            return Fail(error, label + ": unknown mover mode '" + mode + "'");
        }
        mover.hold = JsonGetOr(*m, "hold", mover.hold);
        const Json& path = m->at("path");
        if (!path.is_array())
        {
            return Fail(error, label + ": mover \"path\" must be an array");
        }
        for (const Json& k : path)
        {
            MoverKey key;
            key.time = k.at("time").get<float>();
            key.position = JsonGetOr(k, "position", key.position);
            key.yawDegrees = JsonGetOr(k, "yaw", key.yawDegrees);
            mover.path.push_back(key);
        }
        e.mover = std::move(mover);
    }
    if (const auto t = j.find("trigger"); t != j.end())
    {
        TriggerComponent trigger;
        trigger.size = t->at("size").get<glm::vec3>();
        trigger.team = JsonGetOr(*t, "team", trigger.team);
        for (const Json& id : t->value("movers", Json::array()))
        {
            const auto guid = Guid::Parse(id.get<std::string>());
            if (!guid || guid->IsNull())
            {
                return Fail(error, label + ": trigger names an invalid mover id");
            }
            trigger.movers.push_back(*guid);
        }
        e.trigger = std::move(trigger);
    }
    return true;
}

class Expander
{
public:
    Expander(const PrefabSource* source, const ModelSource* models, Map& map, std::string* error)
        : m_source(source), m_models(models), m_map(map), m_error(error)
    {
    }

    bool Expand(const Json& entities, const Placement& at, const std::string& where)
    {
        for (std::size_t i = 0; i < entities.size(); ++i)
        {
            if (!ExpandEntity(entities[i], at, where + "entity #" + std::to_string(i)))
            {
                return false;
            }
        }
        return true;
    }

    // The top level: records which entry of the list each loaded entity came from.
    bool ExpandTop(const Json& entities, std::vector<std::size_t>* sources)
    {
        for (std::size_t i = 0; i < entities.size(); ++i)
        {
            const std::size_t before = m_map.entities.size();
            if (!ExpandEntity(entities[i], Placement{}, "entity #" + std::to_string(i)))
            {
                return false;
            }
            if (sources)
            {
                sources->insert(sources->end(), m_map.entities.size() - before, i);
            }
        }
        return true;
    }

private:
    bool ExpandEntity(const Json& j, const Placement& at, const std::string& where)
    {
        if (!j.is_object())
        {
            return Fail(m_error, where + ": not an object");
        }
        const auto localId = ReadId(j, where, m_error);
        if (!localId)
        {
            return false;
        }
        const std::string localName = JsonGetOr<std::string>(j, "name", "");
        const std::string label = localName.empty() ? where : where + " (" + localName + ")";
        const Guid id = at.instance.IsNull() ? *localId : DerivedGuid(at.instance, *localId);
        const std::string name = localName.empty() ? std::string() : at.namePrefix + localName;

        try
        {
            const auto local = ReadTransform(j);
            const TransformComponent world = Compose(at.transform, *local);
            if (const auto p = j.find("prefab"); p != j.end())
            {
                return ExpandInstance(j, *p, Placement{world, id, name.empty() ? at.namePrefix : name + "/"}, label);
            }

            MapEntity e;
            e.id = id;
            e.name = name;
            e.transform = world;
            if (!ParseComponents(j, label, e, m_error))
            {
                return false;
            }
            // A trigger in a prefab names movers by their ids in the prefab: they get derived ids too.
            if (e.trigger && !at.instance.IsNull())
            {
                for (Guid& m : e.trigger->movers)
                {
                    m = DerivedGuid(at.instance, m);
                }
            }
            if (const auto m = j.find("model"); m != j.end())
            {
                if (!ParseModel(*m, label, e))
                {
                    return false;
                }
            }
            return Add(std::move(e));
        }
        catch (const Json::exception& ex)
        {
            return Fail(m_error, label + ": " + ex.what());
        }
    }

    bool ExpandInstance(const Json& j, const Json& p, const Placement& at, const std::string& label)
    {
        for (const auto& [key, value] : j.items())
        {
            if (key != "id" && key != "name" && key != "transform" && key != "prefab")
            {
                return Fail(m_error, label + ": a prefab instance can't have \"" + key + "\"");
            }
        }
        if (!m_source)
        {
            return Fail(m_error, label + ": prefabs are not available here");
        }
        if (!p.is_object() || !p.contains("name") || !p.at("name").is_string())
        {
            return Fail(m_error, label + ": prefab needs a \"name\"");
        }
        const std::string prefabName = p.at("name").get<std::string>();
        if (!IsValidPrefabName(prefabName))
        {
            return Fail(m_error, label + ": invalid prefab name '" + prefabName + "'");
        }
        if (std::find(m_chain.begin(), m_chain.end(), prefabName) != m_chain.end())
        {
            return Fail(m_error, label + ": prefab '" + prefabName + "' contains itself");
        }
        if (static_cast<int>(m_chain.size()) >= Map::MAX_PREFAB_DEPTH)
        {
            return Fail(m_error, label + ": prefabs nested too deeply");
        }

        const Json* prefab = Load(prefabName, label);
        if (!prefab)
        {
            return false;
        }
        const Json& children = prefab->at("entities");

        // Overrides: a merge patch per child, keyed by the child's own id.
        std::map<Guid, const Json*> overrides;
        if (const auto o = p.find("overrides"); o != p.end())
        {
            if (!o->is_object())
            {
                return Fail(m_error, label + ": \"overrides\" must be an object");
            }
            std::set<Guid> childIds;
            for (const Json& c : children)
            {
                if (c.is_object() && c.contains("id") && c.at("id").is_string())
                {
                    if (const auto g = Guid::Parse(c.at("id").get<std::string>()))
                    {
                        childIds.insert(*g);
                    }
                }
            }
            for (const auto& [key, patch] : o->items())
            {
                const auto g = Guid::Parse(key);
                if (!g || !childIds.contains(*g))
                {
                    return Fail(m_error, label + ": override for '" + key + "', which is not in '" + prefabName + "'");
                }
                if (!patch.is_object() || patch.contains("id"))
                {
                    return Fail(m_error, label + ": override for '" + key + "' must be an object without \"id\"");
                }
                overrides[*g] = &patch;
            }
        }

        m_chain.push_back(prefabName);
        const std::string where = "prefab '" + prefabName + "' ";
        for (std::size_t i = 0; i < children.size(); ++i)
        {
            const Json& child = children[i];
            bool ok = false;
            const auto childId = child.is_object() && child.contains("id") && child.at("id").is_string()
                                     ? Guid::Parse(child.at("id").get<std::string>())
                                     : std::nullopt;
            const auto it = childId ? overrides.find(*childId) : overrides.end();
            if (it != overrides.end())
            {
                Json patched = child;
                patched.merge_patch(*it->second);
                ok = ExpandEntity(patched, at, where + "entity #" + std::to_string(i));
            }
            else
            {
                ok = ExpandEntity(child, at, where + "entity #" + std::to_string(i));
            }
            if (!ok)
            {
                if (m_error)
                {
                    *m_error = label + ": " + *m_error;
                }
                return false;
            }
        }
        m_chain.pop_back();
        return true;
    }

    bool ParseModel(const Json& j, const std::string& label, MapEntity& e)
    {
        if (!j.is_object() || !j.contains("name") || !j.at("name").is_string())
        {
            return Fail(m_error, label + ": model needs a \"name\"");
        }
        if (e.target)
        {
            return Fail(m_error, label + ": a target can't have a model");
        }
        ModelComponent model;
        model.name = j.at("name").get<std::string>();
        if (!IsValidPrefabName(model.name))
        {
            return Fail(m_error, label + ": invalid model name '" + model.name + "'");
        }
        model.tint = JsonGetOr(j, "tint", model.tint);
        model.collision = JsonGetOr(j, "collision", model.collision);
        const std::string material = JsonGetOr<std::string>(j, "material", "prop");
        if (!m_models || !*m_models)
        {
            return Fail(m_error, label + ": models are not available here");
        }

        const std::vector<PlacedShape>* colliders = nullptr;
        if (const auto it = m_modelCache.find(model.name); it != m_modelCache.end())
        {
            colliders = &it->second;
        }
        else
        {
            std::string why;
            auto loaded = (*m_models)(model.name, &why);
            if (!loaded)
            {
                return Fail(m_error, label + ": model '" + model.name + "': " + why);
            }
            m_map.models.push_back(model.name);
            colliders = &m_modelCache.emplace(model.name, std::move(*loaded)).first->second;
        }
        if (model.collision)
        {
            for (const PlacedShape& local : *colliders)
            {
                PlacedShape placed{local.shape, Compose(e.transform, local.transform)};
                placed.shape.material = material;
                model.colliders.push_back(std::move(placed));
            }
        }
        e.model = std::move(model);
        return true;
    }

    const Json* Load(const std::string& name, const std::string& label)
    {
        if (const auto it = m_cache.find(name); it != m_cache.end())
        {
            return &it->second;
        }
        std::string why;
        auto json = (*m_source)(name, &why);
        if (!json)
        {
            Fail(m_error, label + ": prefab '" + name + "': " + why);
            return nullptr;
        }
        if (!json->is_object() || JsonGetOr(*json, "format", 0) != Map::FORMAT_VERSION)
        {
            Fail(m_error, label + ": prefab '" + name + "': unsupported format");
            return nullptr;
        }
        if (!json->contains("entities") || !json->at("entities").is_array())
        {
            Fail(m_error, label + ": prefab '" + name + "': missing \"entities\" array");
            return nullptr;
        }
        m_map.prefabs.push_back(name);
        return &m_cache.emplace(name, std::move(*json)).first->second;
    }

    bool Add(MapEntity e)
    {
        if (m_map.entities.size() >= Map::MAX_ENTITIES)
        {
            return Fail(m_error, "map: more than " + std::to_string(Map::MAX_ENTITIES) + " entities");
        }
        if (!m_ids.insert(e.id).second)
        {
            return Fail(m_error, "map: duplicate id " + e.id.ToString());
        }
        m_map.entities.push_back(std::move(e));
        return true;
    }

    const PrefabSource* m_source;
    const ModelSource* m_models;
    Map& m_map;
    std::string* m_error;
    std::vector<std::string> m_chain;
    std::map<std::string, Json> m_cache;
    std::map<std::string, std::vector<PlacedShape>> m_modelCache;
    std::unordered_set<Guid> m_ids;
};

// v1 -> v2: header fields move into "header", "box" becomes a box "shape".
std::optional<Json> UpgradeV1(const Json& v1, std::string* error)
{
    Json v2 = v1;
    v2["format"] = 2;
    Json header = Json::object();
    for (const char* key : {"name", "author", "license", "url"})
    {
        if (v2.contains(key))
        {
            header[key] = v2.at(key);
            v2.erase(key);
        }
    }
    v2["header"] = header;
    if (v2.contains("entities") && v2.at("entities").is_array())
    {
        for (Json& e : v2.at("entities"))
        {
            if (!e.is_object())
            {
                continue;
            }
            if (e.contains("prefab") || e.contains("shape"))
            {
                Fail(error, "map: format 1 has no prefabs or shapes");
                return std::nullopt;
            }
            if (e.contains("box"))
            {
                Json shape = e.at("box");
                if (shape.is_object())
                {
                    shape["type"] = "box";
                }
                e["shape"] = shape;
                e.erase("box");
            }
        }
    }
    return v2;
}

std::optional<Map> Parse(const Json& input, const PrefabSource* prefabs, const ModelSource* models,
                         std::vector<std::size_t>* sources, std::string* error)
{
    if (!input.is_object())
    {
        Fail(error, "map: root must be an object");
        return std::nullopt;
    }
    const int format = JsonGetOr(input, "format", 0);
    std::optional<Json> upgraded;
    if (format == 1)
    {
        upgraded = UpgradeV1(input, error);
        if (!upgraded)
        {
            return std::nullopt;
        }
    }
    else if (format != Map::FORMAT_VERSION)
    {
        Fail(error, "map: unsupported format " + std::to_string(format));
        return std::nullopt;
    }
    const Json& json = upgraded ? *upgraded : input;

    Map map;
    try
    {
        if (const auto h = json.find("header"); h != json.end())
        {
            if (!h->is_object())
            {
                Fail(error, "map: \"header\" must be an object");
                return std::nullopt;
            }
            map.name = JsonGetOr<std::string>(*h, "name", "untitled");
            map.author = JsonGetOr<std::string>(*h, "author", "");
            map.license = JsonGetOr<std::string>(*h, "license", "");
            map.url = JsonGetOr<std::string>(*h, "url", "");
        }
        else
        {
            map.name = "untitled";
        }
        map.size = JsonGetOr(json, "size", map.size);
    }
    catch (const Json::exception& ex)
    {
        Fail(error, std::string("map: ") + ex.what());
        return std::nullopt;
    }

    const auto entities = json.find("entities");
    if (entities == json.end() || !entities->is_array())
    {
        Fail(error, "map: missing \"entities\" array");
        return std::nullopt;
    }
    Expander expander(prefabs, models, map, error);
    if (sources)
    {
        sources->clear();
    }
    if (!expander.ExpandTop(*entities, sources))
    {
        return std::nullopt;
    }
    std::sort(map.prefabs.begin(), map.prefabs.end());
    std::sort(map.models.begin(), map.models.end());
    if (!ValidateMap(map, error))
    {
        return std::nullopt;
    }
    return map;
}

bool Finite(float v)
{
    return std::isfinite(v);
}

bool Finite(const glm::vec3& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool ValidPosition(const glm::vec3& p)
{
    return Finite(p) && std::abs(p.x) <= Map::MAX_COORDINATE && std::abs(p.y) <= Map::MAX_COORDINATE &&
           std::abs(p.z) <= Map::MAX_COORDINATE;
}

bool ValidTransform(const TransformComponent& t)
{
    return ValidPosition(t.position) && Finite(t.yawDegrees) && std::abs(t.yawDegrees) <= 3600.0f;
}

bool ValidShape(const ShapeComponent& s, const std::string& label, std::string* error)
{
    if (static_cast<int>(s.type) > static_cast<int>(ShapeType::CYLINDER))
    {
        return Fail(error, label + ": unknown shape type");
    }
    if (!Finite(s.size) || s.size.x <= 0.0f || s.size.y <= 0.0f || s.size.z <= 0.0f || s.size.x > Map::MAX_COORDINATE ||
        s.size.y > Map::MAX_COORDINATE || s.size.z > Map::MAX_COORDINATE)
    {
        return Fail(error, label + ": shape size must be positive");
    }
    if (s.type == ShapeType::CYLINDER && s.size.x != s.size.z)
    {
        return Fail(error, label + ": a cylinder must be round");
    }
    if (s.material.size() > Map::MAX_NAME_LENGTH)
    {
        return Fail(error, label + ": material name too long");
    }
    return true;
}

bool ValidTime(float t)
{
    return Finite(t) && t >= 0.0f && t <= 86400.0f;
}

} // namespace

bool ValidateMap(const Map& map, std::string* error)
{
    if (map.name.size() > Map::MAX_NAME_LENGTH || map.author.size() > Map::MAX_TEXT_LENGTH ||
        map.license.size() > Map::MAX_TEXT_LENGTH || map.url.size() > Map::MAX_TEXT_LENGTH)
    {
        return Fail(error, "map: header text too long");
    }
    if (!std::isfinite(map.size.x) || !std::isfinite(map.size.y) || map.size.x <= 0.0f || map.size.y <= 0.0f ||
        map.size.x > 2.0f * Map::MAX_COORDINATE || map.size.y > 2.0f * Map::MAX_COORDINATE)
    {
        return Fail(error, "map: size must be positive");
    }
    if (map.entities.size() > Map::MAX_ENTITIES)
    {
        return Fail(error, "map: more than " + std::to_string(Map::MAX_ENTITIES) + " entities");
    }
    const auto sortedUnique = [](const std::vector<std::string>& names)
    {
        for (std::size_t i = 0; i < names.size(); ++i)
        {
            if (!IsValidPrefabName(names[i]) || (i > 0 && !(names[i - 1] < names[i])))
            {
                return false;
            }
        }
        return true;
    };
    if (!sortedUnique(map.prefabs) || !sortedUnique(map.models))
    {
        return Fail(error, "map: bad prefab or model list");
    }

    std::unordered_map<Guid, const MapEntity*> byId;
    for (std::size_t i = 0; i < map.entities.size(); ++i)
    {
        const MapEntity& e = map.entities[i];
        const std::string label = "map: entity " + (e.name.empty() ? "#" + std::to_string(i) : "'" + e.name + "'");
        if (e.id.IsNull() || !byId.emplace(e.id, &e).second)
        {
            return Fail(error, label + ": null or duplicate id");
        }
        if (e.name.size() > Map::MAX_NAME_LENGTH)
        {
            return Fail(error, label + ": name too long");
        }
        if (!ValidTransform(e.transform))
        {
            return Fail(error, label + ": bad transform");
        }
        if (e.shape && !ValidShape(*e.shape, label, error))
        {
            return false;
        }
        if (e.spawn && (e.spawn->team < 0 || e.spawn->team >= 4 || !Finite(e.spawn->radius) || e.spawn->radius < 0.0f ||
                        e.spawn->radius > Map::MAX_COORDINATE))
        {
            return Fail(error, label + ": spawn team must be 0-3 and radius non-negative");
        }
        if (e.target)
        {
            if (!e.shape || e.shape->type != ShapeType::BOX)
            {
                return Fail(error, label + ": target needs a box shape");
            }
            if (e.model)
            {
                return Fail(error, label + ": a target can't have a model");
            }
            if (!Finite(e.target->hitPoints) || e.target->hitPoints <= 0.0f || e.target->hitPoints > 1.0e6f ||
                !ValidTime(e.target->respawnTime))
            {
                return Fail(error, label + ": bad target values");
            }
        }
        if (e.pickup && (static_cast<int>(e.pickup->type) > static_cast<int>(PickupType::AMMO) ||
                         !ValidTime(e.pickup->respawnTime)))
        {
            return Fail(error, label + ": bad pickup");
        }
        if (e.flag && (e.flag->team < 0 || e.flag->team >= 4))
        {
            return Fail(error, label + ": flag team must be 0-3");
        }
        if (e.model)
        {
            const ModelComponent& m = *e.model;
            if (!std::binary_search(map.models.begin(), map.models.end(), m.name))
            {
                return Fail(error, label + ": model '" + m.name + "' is not in the map's model list");
            }
            if (!Finite(m.tint) || m.tint.x < 0.0f || m.tint.y < 0.0f || m.tint.z < 0.0f || m.tint.x > 16.0f ||
                m.tint.y > 16.0f || m.tint.z > 16.0f)
            {
                return Fail(error, label + ": bad model tint");
            }
            if (m.colliders.size() > MAX_MODEL_COLLIDERS || (!m.collision && !m.colliders.empty()))
            {
                return Fail(error, label + ": bad model colliders");
            }
            for (const PlacedShape& c : m.colliders)
            {
                if (!ValidTransform(c.transform))
                {
                    return Fail(error, label + ": bad collider transform");
                }
                if (!ValidShape(c.shape, label + " collider", error))
                {
                    return false;
                }
            }
        }
        if (e.mover)
        {
            const MoverComponent& m = *e.mover;
            if (static_cast<int>(m.mode) > static_cast<int>(MoverMode::TRIGGERED))
            {
                return Fail(error, label + ": unknown mover mode");
            }
            if (!e.shape && !e.model)
            {
                return Fail(error, label + ": a mover needs a shape or a model to move");
            }
            if (e.target || e.spawn || e.pickup || e.flag || e.trigger)
            {
                return Fail(error, label + ": targets, spawns, pickups, flags and triggers can't move");
            }
            if (m.path.size() < 2 || m.path.size() > MoverComponent::MAX_KEYS)
            {
                return Fail(error,
                            label + ": a mover path needs 2 to " + std::to_string(MoverComponent::MAX_KEYS) + " keys");
            }
            if (m.path[0].time != 0.0f || m.path[0].position != glm::vec3(0.0f) || m.path[0].yawDegrees != 0.0f)
            {
                return Fail(error, label + ": a mover path starts at time 0 with no offset (the rest pose)");
            }
            for (std::size_t k = 0; k < m.path.size(); ++k)
            {
                const MoverKey& key = m.path[k];
                if (!Finite(key.time) || !ValidPosition(key.position) || !Finite(key.yawDegrees) ||
                    std::abs(key.yawDegrees) > 3600.0f)
                {
                    return Fail(error, label + ": bad mover key");
                }
                if (k > 0 && !(key.time > m.path[k - 1].time))
                {
                    return Fail(error, label + ": mover key times must increase");
                }
            }
            if (m.path.back().time > MoverComponent::MAX_DURATION || !ValidTime(m.hold) ||
                m.hold > MoverComponent::MAX_DURATION)
            {
                return Fail(error, label + ": mover path or hold too long");
            }
        }
        if (e.trigger)
        {
            const TriggerComponent& t = *e.trigger;
            if (!Finite(t.size) || t.size.x <= 0.0f || t.size.y <= 0.0f || t.size.z <= 0.0f ||
                t.size.x > Map::MAX_COORDINATE || t.size.y > Map::MAX_COORDINATE || t.size.z > Map::MAX_COORDINATE)
            {
                return Fail(error, label + ": trigger size must be positive");
            }
            if (t.team < -1 || t.team >= 4)
            {
                return Fail(error, label + ": trigger team must be -1 (any) or 0-3");
            }
            if (t.movers.size() > TriggerComponent::MAX_MOVERS)
            {
                return Fail(error, label + ": a trigger names at most " + std::to_string(TriggerComponent::MAX_MOVERS) +
                                       " movers");
            }
        }
    }
    // Triggers name triggered movers that exist.
    for (const MapEntity& e : map.entities)
    {
        if (!e.trigger)
        {
            continue;
        }
        for (const Guid& id : e.trigger->movers)
        {
            const auto it = byId.find(id);
            if (it == byId.end() || !it->second->mover || it->second->mover->mode != MoverMode::TRIGGERED)
            {
                return Fail(error, "map: trigger '" + e.name + "' names " + id.ToString() +
                                       ", which is not a triggered mover");
            }
        }
    }
    return true;
}

bool IsValidPrefabName(std::string_view name)
{
    if (name.empty() || name.size() > 128 || name.front() == '/' || name.back() == '/')
    {
        return false;
    }
    char previous = 0;
    for (const char c : name)
    {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '-' || c == '/';
        if (!ok || (c == '/' && previous == '/'))
        {
            return false;
        }
        previous = c;
    }
    return true; // no '.' at all, so no ".." either
}

std::filesystem::path PrefabFile(const std::filesystem::path& dir, const std::string& name)
{
    return dir / std::filesystem::path(name + ".json");
}

PrefabSource PrefabFolder(const std::filesystem::path& dir)
{
    return [dir](const std::string& name, std::string* error) -> std::optional<Json>
    {
        if (!IsValidPrefabName(name))
        {
            Fail(error, "invalid prefab name");
            return std::nullopt;
        }
        return LoadJsonFile(PrefabFile(dir, name), error);
    };
}

std::filesystem::path ModelFile(const std::filesystem::path& dir, const std::string& name)
{
    return dir / std::filesystem::path(name + ".glb");
}

ModelSource ModelFolder(const std::filesystem::path& dir)
{
    return [dir](const std::string& name, std::string* error) -> std::optional<std::vector<PlacedShape>>
    {
        if (!IsValidPrefabName(name))
        {
            Fail(error, "invalid model name");
            return std::nullopt;
        }
        return LoadModelColliders(ModelFile(dir, name), error);
    };
}

std::optional<Map> ParseMap(const Json& json, std::string* error)
{
    return Parse(json, nullptr, nullptr, nullptr, error);
}

std::optional<Map> ParseMap(const Json& json, const PrefabSource& prefabs, std::string* error)
{
    return Parse(json, &prefabs, nullptr, nullptr, error);
}

std::optional<Map> ParseMap(const Json& json, const PrefabSource& prefabs, const ModelSource& models,
                            std::string* error)
{
    return Parse(json, &prefabs, &models, nullptr, error);
}

std::optional<Map> ParseMap(const Json& json, const PrefabSource& prefabs, const ModelSource& models,
                            std::vector<std::size_t>* sources, std::string* error)
{
    return Parse(json, &prefabs, &models, sources, error);
}

std::filesystem::path PrefabDirForMap(const std::filesystem::path& mapFile)
{
    return mapFile.parent_path().parent_path() / "prefabs";
}

std::filesystem::path ModelDirForMap(const std::filesystem::path& mapFile)
{
    return mapFile.parent_path().parent_path() / "models";
}

std::optional<Map> LoadMapFile(const std::filesystem::path& file, std::string* error)
{
    const auto json = LoadJsonFile(file, error);
    if (!json)
    {
        return std::nullopt;
    }
    auto map = ParseMap(*json, PrefabFolder(PrefabDirForMap(file)), ModelFolder(ModelDirForMap(file)), error);
    if (!map && error)
    {
        *error = file.filename().string() + ": " + *error;
    }
    return map;
}

Guid DerivedGuid(const Guid& instance, const Guid& child)
{
    std::array<std::uint8_t, 32> bytes{};
    const std::uint64_t parts[4] = {instance.hi, instance.lo, child.hi, child.lo};
    for (int p = 0; p < 4; ++p)
    {
        for (int b = 0; b < 8; ++b)
        {
            bytes[static_cast<std::size_t>(p * 8 + b)] = static_cast<std::uint8_t>(parts[p] >> (56 - 8 * b));
        }
    }
    const ContentHash h = HashBytes(bytes);
    Guid g;
    for (int b = 0; b < 8; ++b)
    {
        g.hi = (g.hi << 8) | h.bytes[static_cast<std::size_t>(b)];
        g.lo = (g.lo << 8) | h.bytes[static_cast<std::size_t>(8 + b)];
    }
    // Mark it as an RFC 4122 version 4 (random) GUID, like generated ones.
    g.hi = (g.hi & ~0xF000ull) | 0x4000ull;
    g.lo = (g.lo & ~(0xC0ull << 56)) | (0x80ull << 56);
    return g;
}

} // namespace tg::sim
