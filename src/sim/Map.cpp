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

namespace tg::sim {

namespace {

bool fail(std::string* error, const std::string& message)
{
    if (error)
        *error = message;
    return false;
}

// A prefab instance being expanded: where it sits in the world and what
// derives its children's ids and names.
struct Placement {
    TransformComponent transform; // world space
    Guid instance;                // null at the map's top level
    std::string namePrefix;       // "outer/inner/" or empty
};

// Rotation about Y as rotateY does, exact for quarter turns so mirrored
// prefab instances line up to the bit.
glm::vec3 rotateYDegrees(const glm::vec3& v, float degrees)
{
    float r = std::fmod(degrees, 360.0f);
    if (r < 0.0f)
        r += 360.0f;
    float c = 0.0f, s = 0.0f;
    if (r == 0.0f)
        c = 1.0f;
    else if (r == 90.0f)
        s = 1.0f;
    else if (r == 180.0f)
        c = -1.0f;
    else if (r == 270.0f)
        s = -1.0f;
    else {
        // C libraries disagree on sin and cos in the last bit; rounding to
        // 0.1 mm makes a compiled map the same bytes on every platform.
        const glm::vec3 turned = rotateY(v, glm::radians(degrees));
        const auto round = [](float x) { return static_cast<float>(std::round(static_cast<double>(x) * 10000.0) / 10000.0); };
        return {round(turned.x), turned.y, round(turned.z)};
    }
    return {v.x * c + v.z * s, v.y, -v.x * s + v.z * c};
}

TransformComponent compose(const TransformComponent& parent, const TransformComponent& local)
{
    TransformComponent world;
    world.position = parent.position + rotateYDegrees(local.position, parent.yawDegrees);
    world.yawDegrees = parent.yawDegrees + local.yawDegrees;
    if (parent.yawDegrees != 0.0f) { // keep authored yaws as written; wrap composed ones to (-180, 180]
        world.yawDegrees = std::fmod(world.yawDegrees, 360.0f);
        if (world.yawDegrees > 180.0f)
            world.yawDegrees -= 360.0f;
        else if (world.yawDegrees <= -180.0f)
            world.yawDegrees += 360.0f;
    }
    return world;
}

std::optional<Guid> readId(const Json& j, const std::string& where, std::string* error)
{
    const auto id = j.find("id");
    if (id == j.end() || !id->is_string()) {
        fail(error, where + ": missing \"id\"");
        return std::nullopt;
    }
    const auto guid = Guid::parse(id->get<std::string>());
    if (!guid || guid->isNull()) {
        fail(error, where + ": invalid id");
        return std::nullopt;
    }
    return guid;
}

std::optional<TransformComponent> readTransform(const Json& j)
{
    TransformComponent t;
    if (const auto it = j.find("transform"); it != j.end()) {
        // at().get() rather than jsonGetOr so malformed values are reported, not ignored.
        if (it->contains("position"))
            t.position = it->at("position").get<glm::vec3>();
        if (it->contains("yaw"))
            t.yawDegrees = it->at("yaw").get<float>();
    }
    return t;
}

// Components of a plain entity (id, name and transform are read by the caller).
bool parseComponents(const Json& j, const std::string& label, MapEntity& e, std::string* error)
{
    if (const auto s = j.find("shape"); s != j.end()) {
        ShapeComponent shape;
        const std::string type = jsonGetOr<std::string>(*s, "type", "box");
        if (type == "box" || type == "ramp") {
            shape.type = type == "box" ? ShapeType::Box : ShapeType::Ramp;
            shape.size = s->at("size").get<glm::vec3>();
        } else if (type == "cylinder") {
            shape.type = ShapeType::Cylinder;
            const float radius = s->at("radius").get<float>();
            shape.size = {2.0f * radius, s->at("height").get<float>(), 2.0f * radius};
        } else {
            return fail(error, label + ": unknown shape type '" + type + "'");
        }
        shape.material = jsonGetOr<std::string>(*s, "material", shape.material);
        if (shape.size.x <= 0.0f || shape.size.y <= 0.0f || shape.size.z <= 0.0f)
            return fail(error, label + ": shape size must be positive");
        e.shape = shape;
    }
    if (const auto s = j.find("spawn"); s != j.end())
        e.spawn = SpawnComponent{jsonGetOr(*s, "team", 0), jsonGetOr(*s, "radius", 10.0f)};
    if (const auto p = j.find("pickup"); p != j.end()) {
        PickupComponent pickup;
        const std::string type = p->at("type").get<std::string>();
        if (type == "armor")
            pickup.type = PickupType::Armor;
        else if (type == "ammo")
            pickup.type = PickupType::Ammo;
        else
            return fail(error, label + ": unknown pickup type '" + type + "'");
        pickup.respawnTime = jsonGetOr(*p, "respawn", pickup.respawnTime);
        e.pickup = pickup;
    }
    if (const auto f = j.find("flag"); f != j.end()) {
        FlagComponent flag{jsonGetOr(*f, "team", 0)};
        if (flag.team < 0 || flag.team >= 4)
            return fail(error, label + ": flag team must be 0-3");
        e.flag = flag;
    }
    if (const auto t = j.find("target"); t != j.end()) {
        if (!e.shape || e.shape->type != ShapeType::Box)
            return fail(error, label + ": target needs a box shape");
        TargetComponent target;
        target.hitPoints = jsonGetOr(*t, "hp", target.hitPoints);
        target.respawnTime = jsonGetOr(*t, "respawn", target.respawnTime);
        e.target = target;
    }
    if (const auto m = j.find("mover"); m != j.end()) {
        MoverComponent mover;
        const std::string mode = jsonGetOr<std::string>(*m, "mode", "loop");
        if (mode == "loop")
            mover.mode = MoverMode::Loop;
        else if (mode == "pingpong")
            mover.mode = MoverMode::PingPong;
        else if (mode == "triggered")
            mover.mode = MoverMode::Triggered;
        else
            return fail(error, label + ": unknown mover mode '" + mode + "'");
        mover.hold = jsonGetOr(*m, "hold", mover.hold);
        const Json& path = m->at("path");
        if (!path.is_array())
            return fail(error, label + ": mover \"path\" must be an array");
        for (const Json& k : path) {
            MoverKey key;
            key.time = k.at("time").get<float>();
            key.position = jsonGetOr(k, "position", key.position);
            key.yawDegrees = jsonGetOr(k, "yaw", key.yawDegrees);
            mover.path.push_back(key);
        }
        e.mover = std::move(mover);
    }
    if (const auto t = j.find("trigger"); t != j.end()) {
        TriggerComponent trigger;
        trigger.size = t->at("size").get<glm::vec3>();
        trigger.team = jsonGetOr(*t, "team", trigger.team);
        for (const Json& id : t->value("movers", Json::array())) {
            const auto guid = Guid::parse(id.get<std::string>());
            if (!guid || guid->isNull())
                return fail(error, label + ": trigger names an invalid mover id");
            trigger.movers.push_back(*guid);
        }
        e.trigger = std::move(trigger);
    }
    return true;
}

class Expander {
public:
    Expander(const PrefabSource* source, const ModelSource* models, Map& map, std::string* error)
        : m_source(source), m_models(models), m_map(map), m_error(error)
    {
    }

    bool expand(const Json& entities, const Placement& at, const std::string& where)
    {
        for (std::size_t i = 0; i < entities.size(); ++i)
            if (!expandEntity(entities[i], at, where + "entity #" + std::to_string(i)))
                return false;
        return true;
    }

    // The top level: records which entry of the list each loaded entity came from.
    bool expandTop(const Json& entities, std::vector<std::size_t>* sources)
    {
        for (std::size_t i = 0; i < entities.size(); ++i) {
            const std::size_t before = m_map.entities.size();
            if (!expandEntity(entities[i], Placement{}, "entity #" + std::to_string(i)))
                return false;
            if (sources)
                sources->insert(sources->end(), m_map.entities.size() - before, i);
        }
        return true;
    }

private:
    bool expandEntity(const Json& j, const Placement& at, const std::string& where)
    {
        if (!j.is_object())
            return fail(m_error, where + ": not an object");
        const auto localId = readId(j, where, m_error);
        if (!localId)
            return false;
        const std::string localName = jsonGetOr<std::string>(j, "name", "");
        const std::string label = localName.empty() ? where : where + " (" + localName + ")";
        const Guid id = at.instance.isNull() ? *localId : derivedGuid(at.instance, *localId);
        const std::string name = localName.empty() ? std::string() : at.namePrefix + localName;

        try {
            const auto local = readTransform(j);
            const TransformComponent world = compose(at.transform, *local);
            if (const auto p = j.find("prefab"); p != j.end())
                return expandInstance(j, *p, Placement{world, id, name.empty() ? at.namePrefix : name + "/"}, label);

            MapEntity e;
            e.id = id;
            e.name = name;
            e.transform = world;
            if (!parseComponents(j, label, e, m_error))
                return false;
            // A trigger in a prefab names movers by their ids in the prefab: they get derived ids too.
            if (e.trigger && !at.instance.isNull())
                for (Guid& m : e.trigger->movers)
                    m = derivedGuid(at.instance, m);
            if (const auto m = j.find("model"); m != j.end())
                if (!parseModel(*m, label, e))
                    return false;
            return add(std::move(e));
        } catch (const Json::exception& ex) {
            return fail(m_error, label + ": " + ex.what());
        }
    }

    bool expandInstance(const Json& j, const Json& p, const Placement& at, const std::string& label)
    {
        for (const auto& [key, value] : j.items())
            if (key != "id" && key != "name" && key != "transform" && key != "prefab")
                return fail(m_error, label + ": a prefab instance can't have \"" + key + "\"");
        if (!m_source)
            return fail(m_error, label + ": prefabs are not available here");
        if (!p.is_object() || !p.contains("name") || !p.at("name").is_string())
            return fail(m_error, label + ": prefab needs a \"name\"");
        const std::string prefabName = p.at("name").get<std::string>();
        if (!isValidPrefabName(prefabName))
            return fail(m_error, label + ": invalid prefab name '" + prefabName + "'");
        if (std::find(m_chain.begin(), m_chain.end(), prefabName) != m_chain.end())
            return fail(m_error, label + ": prefab '" + prefabName + "' contains itself");
        if (static_cast<int>(m_chain.size()) >= Map::kMaxPrefabDepth)
            return fail(m_error, label + ": prefabs nested too deeply");

        const Json* prefab = load(prefabName, label);
        if (!prefab)
            return false;
        const Json& children = prefab->at("entities");

        // Overrides: a merge patch per child, keyed by the child's own id.
        std::map<Guid, const Json*> overrides;
        if (const auto o = p.find("overrides"); o != p.end()) {
            if (!o->is_object())
                return fail(m_error, label + ": \"overrides\" must be an object");
            std::set<Guid> childIds;
            for (const Json& c : children)
                if (c.is_object() && c.contains("id") && c.at("id").is_string())
                    if (const auto g = Guid::parse(c.at("id").get<std::string>()))
                        childIds.insert(*g);
            for (const auto& [key, patch] : o->items()) {
                const auto g = Guid::parse(key);
                if (!g || !childIds.contains(*g))
                    return fail(m_error, label + ": override for '" + key + "', which is not in '" + prefabName + "'");
                if (!patch.is_object() || patch.contains("id"))
                    return fail(m_error, label + ": override for '" + key + "' must be an object without \"id\"");
                overrides[*g] = &patch;
            }
        }

        m_chain.push_back(prefabName);
        const std::string where = "prefab '" + prefabName + "' ";
        for (std::size_t i = 0; i < children.size(); ++i) {
            const Json& child = children[i];
            bool ok = false;
            const auto childId = child.is_object() && child.contains("id") && child.at("id").is_string()
                                     ? Guid::parse(child.at("id").get<std::string>())
                                     : std::nullopt;
            const auto it = childId ? overrides.find(*childId) : overrides.end();
            if (it != overrides.end()) {
                Json patched = child;
                patched.merge_patch(*it->second);
                ok = expandEntity(patched, at, where + "entity #" + std::to_string(i));
            } else {
                ok = expandEntity(child, at, where + "entity #" + std::to_string(i));
            }
            if (!ok) {
                if (m_error)
                    *m_error = label + ": " + *m_error;
                return false;
            }
        }
        m_chain.pop_back();
        return true;
    }

    bool parseModel(const Json& j, const std::string& label, MapEntity& e)
    {
        if (!j.is_object() || !j.contains("name") || !j.at("name").is_string())
            return fail(m_error, label + ": model needs a \"name\"");
        if (e.target)
            return fail(m_error, label + ": a target can't have a model");
        ModelComponent model;
        model.name = j.at("name").get<std::string>();
        if (!isValidPrefabName(model.name))
            return fail(m_error, label + ": invalid model name '" + model.name + "'");
        model.tint = jsonGetOr(j, "tint", model.tint);
        model.collision = jsonGetOr(j, "collision", model.collision);
        const std::string material = jsonGetOr<std::string>(j, "material", "prop");
        if (!m_models || !*m_models)
            return fail(m_error, label + ": models are not available here");

        const std::vector<PlacedShape>* colliders = nullptr;
        if (const auto it = m_modelCache.find(model.name); it != m_modelCache.end()) {
            colliders = &it->second;
        } else {
            std::string why;
            auto loaded = (*m_models)(model.name, &why);
            if (!loaded)
                return fail(m_error, label + ": model '" + model.name + "': " + why);
            m_map.models.push_back(model.name);
            colliders = &m_modelCache.emplace(model.name, std::move(*loaded)).first->second;
        }
        if (model.collision) {
            for (const PlacedShape& local : *colliders) {
                PlacedShape placed{local.shape, compose(e.transform, local.transform)};
                placed.shape.material = material;
                model.colliders.push_back(std::move(placed));
            }
        }
        e.model = std::move(model);
        return true;
    }

    const Json* load(const std::string& name, const std::string& label)
    {
        if (const auto it = m_cache.find(name); it != m_cache.end())
            return &it->second;
        std::string why;
        auto json = (*m_source)(name, &why);
        if (!json) {
            fail(m_error, label + ": prefab '" + name + "': " + why);
            return nullptr;
        }
        if (!json->is_object() || jsonGetOr(*json, "format", 0) != Map::kFormatVersion) {
            fail(m_error, label + ": prefab '" + name + "': unsupported format");
            return nullptr;
        }
        if (!json->contains("entities") || !json->at("entities").is_array()) {
            fail(m_error, label + ": prefab '" + name + "': missing \"entities\" array");
            return nullptr;
        }
        m_map.prefabs.push_back(name);
        return &m_cache.emplace(name, std::move(*json)).first->second;
    }

    bool add(MapEntity e)
    {
        if (m_map.entities.size() >= Map::kMaxEntities)
            return fail(m_error, "map: more than " + std::to_string(Map::kMaxEntities) + " entities");
        if (!m_ids.insert(e.id).second)
            return fail(m_error, "map: duplicate id " + e.id.toString());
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
std::optional<Json> upgradeV1(const Json& v1, std::string* error)
{
    Json v2 = v1;
    v2["format"] = 2;
    Json header = Json::object();
    for (const char* key : {"name", "author", "license", "url"})
        if (v2.contains(key)) {
            header[key] = v2.at(key);
            v2.erase(key);
        }
    v2["header"] = header;
    if (v2.contains("entities") && v2.at("entities").is_array())
        for (Json& e : v2.at("entities")) {
            if (!e.is_object())
                continue;
            if (e.contains("prefab") || e.contains("shape")) {
                fail(error, "map: format 1 has no prefabs or shapes");
                return std::nullopt;
            }
            if (e.contains("box")) {
                Json shape = e.at("box");
                if (shape.is_object())
                    shape["type"] = "box";
                e["shape"] = shape;
                e.erase("box");
            }
        }
    return v2;
}

std::optional<Map> parse(const Json& input, const PrefabSource* prefabs, const ModelSource* models,
                         std::vector<std::size_t>* sources, std::string* error)
{
    if (!input.is_object()) {
        fail(error, "map: root must be an object");
        return std::nullopt;
    }
    const int format = jsonGetOr(input, "format", 0);
    std::optional<Json> upgraded;
    if (format == 1) {
        upgraded = upgradeV1(input, error);
        if (!upgraded)
            return std::nullopt;
    } else if (format != Map::kFormatVersion) {
        fail(error, "map: unsupported format " + std::to_string(format));
        return std::nullopt;
    }
    const Json& json = upgraded ? *upgraded : input;

    Map map;
    try {
        if (const auto h = json.find("header"); h != json.end()) {
            if (!h->is_object()) {
                fail(error, "map: \"header\" must be an object");
                return std::nullopt;
            }
            map.name = jsonGetOr<std::string>(*h, "name", "untitled");
            map.author = jsonGetOr<std::string>(*h, "author", "");
            map.license = jsonGetOr<std::string>(*h, "license", "");
            map.url = jsonGetOr<std::string>(*h, "url", "");
        } else {
            map.name = "untitled";
        }
        map.size = jsonGetOr(json, "size", map.size);
    } catch (const Json::exception& ex) {
        fail(error, std::string("map: ") + ex.what());
        return std::nullopt;
    }

    const auto entities = json.find("entities");
    if (entities == json.end() || !entities->is_array()) {
        fail(error, "map: missing \"entities\" array");
        return std::nullopt;
    }
    Expander expander(prefabs, models, map, error);
    if (sources)
        sources->clear();
    if (!expander.expandTop(*entities, sources))
        return std::nullopt;
    std::sort(map.prefabs.begin(), map.prefabs.end());
    std::sort(map.models.begin(), map.models.end());
    if (!validateMap(map, error))
        return std::nullopt;
    return map;
}

bool finite(float v)
{
    return std::isfinite(v);
}

bool finite(const glm::vec3& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool validPosition(const glm::vec3& p)
{
    return finite(p) && std::abs(p.x) <= Map::kMaxCoordinate && std::abs(p.y) <= Map::kMaxCoordinate &&
           std::abs(p.z) <= Map::kMaxCoordinate;
}

bool validTransform(const TransformComponent& t)
{
    return validPosition(t.position) && finite(t.yawDegrees) && std::abs(t.yawDegrees) <= 3600.0f;
}

bool validShape(const ShapeComponent& s, const std::string& label, std::string* error)
{
    if (static_cast<int>(s.type) > static_cast<int>(ShapeType::Cylinder))
        return fail(error, label + ": unknown shape type");
    if (!finite(s.size) || s.size.x <= 0.0f || s.size.y <= 0.0f || s.size.z <= 0.0f ||
        s.size.x > Map::kMaxCoordinate || s.size.y > Map::kMaxCoordinate || s.size.z > Map::kMaxCoordinate)
        return fail(error, label + ": shape size must be positive");
    if (s.type == ShapeType::Cylinder && s.size.x != s.size.z)
        return fail(error, label + ": a cylinder must be round");
    if (s.material.size() > Map::kMaxNameLength)
        return fail(error, label + ": material name too long");
    return true;
}

bool validTime(float t)
{
    return finite(t) && t >= 0.0f && t <= 86400.0f;
}

} // namespace

bool validateMap(const Map& map, std::string* error)
{
    if (map.name.size() > Map::kMaxNameLength || map.author.size() > Map::kMaxTextLength ||
        map.license.size() > Map::kMaxTextLength || map.url.size() > Map::kMaxTextLength)
        return fail(error, "map: header text too long");
    if (!std::isfinite(map.size.x) || !std::isfinite(map.size.y) || map.size.x <= 0.0f || map.size.y <= 0.0f ||
        map.size.x > 2.0f * Map::kMaxCoordinate || map.size.y > 2.0f * Map::kMaxCoordinate)
        return fail(error, "map: size must be positive");
    if (map.entities.size() > Map::kMaxEntities)
        return fail(error, "map: more than " + std::to_string(Map::kMaxEntities) + " entities");
    const auto sortedUnique = [](const std::vector<std::string>& names) {
        for (std::size_t i = 0; i < names.size(); ++i)
            if (!isValidPrefabName(names[i]) || (i > 0 && !(names[i - 1] < names[i])))
                return false;
        return true;
    };
    if (!sortedUnique(map.prefabs) || !sortedUnique(map.models))
        return fail(error, "map: bad prefab or model list");

    std::unordered_map<Guid, const MapEntity*> byId;
    for (std::size_t i = 0; i < map.entities.size(); ++i) {
        const MapEntity& e = map.entities[i];
        const std::string label = "map: entity " + (e.name.empty() ? "#" + std::to_string(i) : "'" + e.name + "'");
        if (e.id.isNull() || !byId.emplace(e.id, &e).second)
            return fail(error, label + ": null or duplicate id");
        if (e.name.size() > Map::kMaxNameLength)
            return fail(error, label + ": name too long");
        if (!validTransform(e.transform))
            return fail(error, label + ": bad transform");
        if (e.shape && !validShape(*e.shape, label, error))
            return false;
        if (e.spawn && (e.spawn->team < 0 || e.spawn->team >= 4 || !finite(e.spawn->radius) ||
                        e.spawn->radius < 0.0f || e.spawn->radius > Map::kMaxCoordinate))
            return fail(error, label + ": spawn team must be 0-3 and radius non-negative");
        if (e.target) {
            if (!e.shape || e.shape->type != ShapeType::Box)
                return fail(error, label + ": target needs a box shape");
            if (e.model)
                return fail(error, label + ": a target can't have a model");
            if (!finite(e.target->hitPoints) || e.target->hitPoints <= 0.0f || e.target->hitPoints > 1.0e6f ||
                !validTime(e.target->respawnTime))
                return fail(error, label + ": bad target values");
        }
        if (e.pickup && (static_cast<int>(e.pickup->type) > static_cast<int>(PickupType::Ammo) ||
                         !validTime(e.pickup->respawnTime)))
            return fail(error, label + ": bad pickup");
        if (e.flag && (e.flag->team < 0 || e.flag->team >= 4))
            return fail(error, label + ": flag team must be 0-3");
        if (e.model) {
            const ModelComponent& m = *e.model;
            if (!std::binary_search(map.models.begin(), map.models.end(), m.name))
                return fail(error, label + ": model '" + m.name + "' is not in the map's model list");
            if (!finite(m.tint) || m.tint.x < 0.0f || m.tint.y < 0.0f || m.tint.z < 0.0f || m.tint.x > 16.0f ||
                m.tint.y > 16.0f || m.tint.z > 16.0f)
                return fail(error, label + ": bad model tint");
            if (m.colliders.size() > kMaxModelColliders || (!m.collision && !m.colliders.empty()))
                return fail(error, label + ": bad model colliders");
            for (const PlacedShape& c : m.colliders) {
                if (!validTransform(c.transform))
                    return fail(error, label + ": bad collider transform");
                if (!validShape(c.shape, label + " collider", error))
                    return false;
            }
        }
        if (e.mover) {
            const MoverComponent& m = *e.mover;
            if (static_cast<int>(m.mode) > static_cast<int>(MoverMode::Triggered))
                return fail(error, label + ": unknown mover mode");
            if (!e.shape && !e.model)
                return fail(error, label + ": a mover needs a shape or a model to move");
            if (e.target || e.spawn || e.pickup || e.flag || e.trigger)
                return fail(error, label + ": targets, spawns, pickups, flags and triggers can't move");
            if (m.path.size() < 2 || m.path.size() > MoverComponent::kMaxKeys)
                return fail(error, label + ": a mover path needs 2 to " + std::to_string(MoverComponent::kMaxKeys) +
                                       " keys");
            if (m.path[0].time != 0.0f || m.path[0].position != glm::vec3(0.0f) || m.path[0].yawDegrees != 0.0f)
                return fail(error, label + ": a mover path starts at time 0 with no offset (the rest pose)");
            for (std::size_t k = 0; k < m.path.size(); ++k) {
                const MoverKey& key = m.path[k];
                if (!finite(key.time) || !validPosition(key.position) || !finite(key.yawDegrees) ||
                    std::abs(key.yawDegrees) > 3600.0f)
                    return fail(error, label + ": bad mover key");
                if (k > 0 && !(key.time > m.path[k - 1].time))
                    return fail(error, label + ": mover key times must increase");
            }
            if (m.path.back().time > MoverComponent::kMaxDuration || !validTime(m.hold) ||
                m.hold > MoverComponent::kMaxDuration)
                return fail(error, label + ": mover path or hold too long");
        }
        if (e.trigger) {
            const TriggerComponent& t = *e.trigger;
            if (!finite(t.size) || t.size.x <= 0.0f || t.size.y <= 0.0f || t.size.z <= 0.0f ||
                t.size.x > Map::kMaxCoordinate || t.size.y > Map::kMaxCoordinate || t.size.z > Map::kMaxCoordinate)
                return fail(error, label + ": trigger size must be positive");
            if (t.team < -1 || t.team >= 4)
                return fail(error, label + ": trigger team must be -1 (any) or 0-3");
            if (t.movers.size() > TriggerComponent::kMaxMovers)
                return fail(error, label + ": a trigger names at most " + std::to_string(TriggerComponent::kMaxMovers) +
                                       " movers");
        }
    }
    // Triggers name triggered movers that exist.
    for (const MapEntity& e : map.entities) {
        if (!e.trigger)
            continue;
        for (const Guid& id : e.trigger->movers) {
            const auto it = byId.find(id);
            if (it == byId.end() || !it->second->mover || it->second->mover->mode != MoverMode::Triggered)
                return fail(error, "map: trigger '" + e.name + "' names " + id.toString() +
                                       ", which is not a triggered mover");
        }
    }
    return true;
}

bool isValidPrefabName(std::string_view name)
{
    if (name.empty() || name.size() > 128 || name.front() == '/' || name.back() == '/')
        return false;
    char previous = 0;
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '-' || c == '/';
        if (!ok || (c == '/' && previous == '/'))
            return false;
        previous = c;
    }
    return true; // no '.' at all, so no ".." either
}

std::filesystem::path prefabFile(const std::filesystem::path& dir, const std::string& name)
{
    return dir / std::filesystem::path(name + ".json");
}

PrefabSource prefabFolder(const std::filesystem::path& dir)
{
    return [dir](const std::string& name, std::string* error) -> std::optional<Json> {
        if (!isValidPrefabName(name)) {
            fail(error, "invalid prefab name");
            return std::nullopt;
        }
        return loadJsonFile(prefabFile(dir, name), error);
    };
}

std::filesystem::path modelFile(const std::filesystem::path& dir, const std::string& name)
{
    return dir / std::filesystem::path(name + ".glb");
}

ModelSource modelFolder(const std::filesystem::path& dir)
{
    return [dir](const std::string& name, std::string* error) -> std::optional<std::vector<PlacedShape>> {
        if (!isValidPrefabName(name)) {
            fail(error, "invalid model name");
            return std::nullopt;
        }
        return loadModelColliders(modelFile(dir, name), error);
    };
}

std::optional<Map> parseMap(const Json& json, std::string* error)
{
    return parse(json, nullptr, nullptr, nullptr, error);
}

std::optional<Map> parseMap(const Json& json, const PrefabSource& prefabs, std::string* error)
{
    return parse(json, &prefabs, nullptr, nullptr, error);
}

std::optional<Map> parseMap(const Json& json, const PrefabSource& prefabs, const ModelSource& models,
                            std::string* error)
{
    return parse(json, &prefabs, &models, nullptr, error);
}

std::optional<Map> parseMap(const Json& json, const PrefabSource& prefabs, const ModelSource& models,
                            std::vector<std::size_t>* sources, std::string* error)
{
    return parse(json, &prefabs, &models, sources, error);
}

std::filesystem::path prefabDirForMap(const std::filesystem::path& mapFile)
{
    return mapFile.parent_path().parent_path() / "prefabs";
}

std::filesystem::path modelDirForMap(const std::filesystem::path& mapFile)
{
    return mapFile.parent_path().parent_path() / "models";
}

std::optional<Map> loadMapFile(const std::filesystem::path& file, std::string* error)
{
    const auto json = loadJsonFile(file, error);
    if (!json)
        return std::nullopt;
    auto map = parseMap(*json, prefabFolder(prefabDirForMap(file)), modelFolder(modelDirForMap(file)), error);
    if (!map && error)
        *error = file.filename().string() + ": " + *error;
    return map;
}

Guid derivedGuid(const Guid& instance, const Guid& child)
{
    std::array<std::uint8_t, 32> bytes{};
    const std::uint64_t parts[4] = {instance.hi, instance.lo, child.hi, child.lo};
    for (int p = 0; p < 4; ++p)
        for (int b = 0; b < 8; ++b)
            bytes[static_cast<std::size_t>(p * 8 + b)] = static_cast<std::uint8_t>(parts[p] >> (56 - 8 * b));
    const ContentHash h = hashBytes(bytes);
    Guid g;
    for (int b = 0; b < 8; ++b) {
        g.hi = (g.hi << 8) | h.bytes[static_cast<std::size_t>(b)];
        g.lo = (g.lo << 8) | h.bytes[static_cast<std::size_t>(8 + b)];
    }
    // Mark it as an RFC 4122 version 4 (random) GUID, like generated ones.
    g.hi = (g.hi & ~0xF000ull) | 0x4000ull;
    g.lo = (g.lo & ~(0xC0ull << 56)) | (0x80ull << 56);
    return g;
}

} // namespace tg::sim
