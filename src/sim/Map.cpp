#include "sim/Map.h"

#include <unordered_set>

namespace tg::sim {

namespace {

bool fail(std::string* error, const std::string& message)
{
    if (error)
        *error = message;
    return false;
}

bool parseEntity(const Json& j, std::size_t index, MapEntity& e, std::string* error)
{
    const std::string where = "entity #" + std::to_string(index);
    if (!j.is_object())
        return fail(error, where + ": not an object");

    const auto id = j.find("id");
    if (id == j.end() || !id->is_string())
        return fail(error, where + ": missing \"id\"");
    const auto guid = Guid::parse(id->get<std::string>());
    if (!guid || guid->isNull())
        return fail(error, where + ": invalid id");
    e.id = *guid;
    e.name = jsonGetOr<std::string>(j, "name", "");
    const std::string label = e.name.empty() ? where : where + " (" + e.name + ")";

    try {
        if (const auto t = j.find("transform"); t != j.end()) {
            // at().get() rather than jsonGetOr so malformed values are reported, not ignored.
            if (t->contains("position"))
                e.transform.position = t->at("position").get<glm::vec3>();
            if (t->contains("yaw"))
                e.transform.yawDegrees = t->at("yaw").get<float>();
        }
        if (const auto b = j.find("box"); b != j.end()) {
            BoxComponent box;
            box.size = b->at("size").get<glm::vec3>();
            box.material = jsonGetOr<std::string>(*b, "material", box.material);
            if (box.size.x <= 0.0f || box.size.y <= 0.0f || box.size.z <= 0.0f)
                return fail(error, label + ": box size must be positive");
            e.box = box;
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
            if (!e.box)
                return fail(error, label + ": target needs a box");
            TargetComponent target;
            target.hitPoints = jsonGetOr(*t, "hp", target.hitPoints);
            target.respawnTime = jsonGetOr(*t, "respawn", target.respawnTime);
            e.target = target;
        }
    } catch (const Json::exception& ex) {
        return fail(error, label + ": " + ex.what());
    }
    return true;
}

} // namespace

std::optional<Map> parseMap(const Json& json, std::string* error)
{
    if (!json.is_object()) {
        fail(error, "map: root must be an object");
        return std::nullopt;
    }
    const int format = jsonGetOr(json, "format", 0);
    if (format != Map::kFormatVersion) {
        fail(error, "map: unsupported format " + std::to_string(format));
        return std::nullopt;
    }

    Map map;
    map.name = jsonGetOr<std::string>(json, "name", "untitled");
    map.author = jsonGetOr<std::string>(json, "author", "");
    map.license = jsonGetOr<std::string>(json, "license", "");
    map.url = jsonGetOr<std::string>(json, "url", "");
    map.size = jsonGetOr(json, "size", map.size);

    const auto entities = json.find("entities");
    if (entities == json.end() || !entities->is_array()) {
        fail(error, "map: missing \"entities\" array");
        return std::nullopt;
    }

    std::unordered_set<Guid> ids;
    for (std::size_t i = 0; i < entities->size(); ++i) {
        MapEntity e;
        if (!parseEntity((*entities)[i], i, e, error))
            return std::nullopt;
        if (!ids.insert(e.id).second) {
            fail(error, "map: duplicate id " + e.id.toString());
            return std::nullopt;
        }
        map.entities.push_back(std::move(e));
    }
    return map;
}

std::optional<Map> loadMapFile(const std::filesystem::path& file, std::string* error)
{
    const auto json = loadJsonFile(file, error);
    if (!json)
        return std::nullopt;
    auto map = parseMap(*json, error);
    if (!map && error)
        *error = file.filename().string() + ": " + *error;
    return map;
}

} // namespace tg::sim
