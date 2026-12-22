// Map format v2: shapes, the header, prefabs (nested, with overrides) and the
// v1 upgrade path.

#include "core/Paths.h"
#include "sim/Map.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>

#include <algorithm>
#include <map>
#include <set>
#include <string>

using namespace tg;
using namespace tg::sim;

namespace {

Json transform(glm::vec3 p, float yaw = 0.0f)
{
    return {{"position", {p.x, p.y, p.z}}, {"yaw", yaw}};
}

Json boxEntity(const std::string& id, const std::string& name, glm::vec3 p, float yaw = 0.0f,
               std::string material = "wall")
{
    return {{"id", id},
            {"name", name},
            {"transform", transform(p, yaw)},
            {"shape", {{"type", "box"}, {"size", {2, 3, 4}}, {"material", material}}}};
}

Json instance(const std::string& id, const std::string& name, const std::string& prefab, glm::vec3 p,
              float yaw = 0.0f, Json overrides = nullptr)
{
    Json j = {{"id", id}, {"name", name}, {"transform", transform(p, yaw)}, {"prefab", {{"name", prefab}}}};
    if (!overrides.is_null())
        j["prefab"]["overrides"] = std::move(overrides);
    return j;
}

// {x} with one Json element is x itself, not an array of one: wrap it.
Json listOf(Json entities)
{
    return entities.is_array() ? entities : Json::array({std::move(entities)});
}

Json mapJson(Json entities)
{
    entities = listOf(std::move(entities));
    return {{"format", 2},
            {"header", {{"name", "Test"}, {"author", "me"}, {"license", "CC0-1.0"}, {"url", "https://x"}}},
            {"size", {100, 80}},
            {"entities", std::move(entities)}};
}

// Prefabs from memory.
struct Prefabs {
    std::map<std::string, Json> files;
    PrefabSource source()
    {
        return [this](const std::string& name, std::string* error) -> std::optional<Json> {
            const auto it = files.find(name);
            if (it == files.end()) {
                if (error)
                    *error = "not found";
                return std::nullopt;
            }
            return it->second;
        };
    }
    void add(const std::string& name, Json entities)
    {
        files[name] = {{"format", 2}, {"name", name}, {"entities", listOf(std::move(entities))}};
    }
};

MapEntity named(const Map& map, const std::string& name)
{
    const auto it = std::find_if(map.entities.begin(), map.entities.end(),
                                 [&](const MapEntity& e) { return e.name == name; });
    REQUIRE_MESSAGE(it != map.entities.end(), name);
    return *it;
}

const std::string kPostId = "11111111-1111-4111-8111-111111111111";
const std::string kCapId = "22222222-2222-4222-8222-222222222222";
const std::string kLeftId = "33333333-3333-4333-8333-333333333333";
const std::string kRightId = "44444444-4444-4444-8444-444444444444";

} // namespace

TEST_CASE("Format v1 and v2 describe the same map")
{
    const Json v1 = {{"format", 1},
                     {"name", "Old"},
                     {"author", "a"},
                     {"size", {50, 60}},
                     {"entities",
                      {{{"id", kPostId},
                        {"transform", transform({1, 2, 3}, 30)},
                        {"box", {{"size", {2, 3, 4}}, {"material", "wall"}}}}}}};
    const Json v2 = {{"format", 2},
                     {"header", {{"name", "Old"}, {"author", "a"}}},
                     {"size", {50, 60}},
                     {"entities", {boxEntity(kPostId, "", {1, 2, 3}, 30)}}};
    std::string error;
    const auto a = parseMap(v1, &error);
    REQUIRE_MESSAGE(a, error);
    const auto b = parseMap(v2, &error);
    REQUIRE_MESSAGE(b, error);
    for (const Map* m : {&*a, &*b}) {
        CHECK(m->name == "Old");
        CHECK(m->author == "a");
        CHECK(m->size == glm::vec2(50, 60));
        REQUIRE(m->entities.size() == 1);
        const MapEntity& e = m->entities[0];
        CHECK(e.id == *Guid::parse(kPostId));
        REQUIRE(e.shape);
        CHECK(e.shape->type == ShapeType::Box);
        CHECK(e.shape->size == glm::vec3(2, 3, 4));
        CHECK(e.shape->material == "wall");
        CHECK(e.transform.position == glm::vec3(1, 2, 3));
        CHECK(e.transform.yawDegrees == 30.0f);
    }

    // v1 knows no shapes or prefabs; v2 no boxes of other types (yet).
    Json mixed = v1;
    mixed["entities"][0]["shape"] = {{"size", {1, 1, 1}}};
    CHECK_FALSE(parseMap(mixed, &error));
    Json cone = v2;
    cone["entities"][0]["shape"]["type"] = "cone";
    CHECK_FALSE(parseMap(cone, &error));
    CHECK(error.find("cone") != std::string::npos);
}

TEST_CASE("Prefabs: placement, derived ids and names")
{
    Prefabs prefabs;
    prefabs.add("post", {boxEntity(kPostId, "post", {2, 0, 0}, 10), boxEntity(kCapId, "cap", {2, 3, 0}, 0, "metal")});
    const std::string instId = "55555555-5555-4555-8555-555555555555";
    const Json json = mapJson({instance(instId, "gate", "post", {10, 1, 5}, 90)});
    std::string error;
    const auto map = parseMap(json, prefabs.source(), &error);
    REQUIRE_MESSAGE(map, error);
    REQUIRE(map->entities.size() == 2);
    CHECK(map->name == "Test");
    CHECK(map->prefabs == std::vector<std::string>{"post"});

    const MapEntity post = named(*map, "gate/post");
    CHECK(post.id == derivedGuid(*Guid::parse(instId), *Guid::parse(kPostId)));
    // (2, 0, 0) turned a quarter turn by the instance lands at -z, exactly.
    CHECK(post.transform.position == glm::vec3(10, 1, 3));
    CHECK(post.transform.yawDegrees == 100.0f);
    const MapEntity cap = named(*map, "gate/cap");
    CHECK(cap.transform.position == glm::vec3(10, 4, 3));
    CHECK(cap.shape->material == "metal");

    // The same prefab placed twice gets distinct, stable ids.
    const std::string otherId = "66666666-6666-4666-8666-666666666666";
    const auto twice = parseMap(mapJson({instance(instId, "gate", "post", {10, 1, 5}, 90),
                                         instance(otherId, "", "post", {-10, 0, 0}, 45)}),
                                prefabs.source(), &error);
    REQUIRE_MESSAGE(twice, error);
    REQUIRE(twice->entities.size() == 4);
    CHECK(named(*twice, "gate/post").id == post.id);
    CHECK(named(*twice, "post").id == derivedGuid(*Guid::parse(otherId), *Guid::parse(kPostId)));
    CHECK(named(*twice, "post").id != post.id);
    const glm::vec3 turned = named(*twice, "post").transform.position;
    // Off quarter turns placement rounds to 0.1 mm (so compiled maps match across platforms).
    CHECK(glm::distance(turned, glm::vec3(-10.0f + 2.0f * 0.70710678f, 0.0f, -2.0f * 0.70710678f)) < 1e-4f);

    // Derived ids look like generated ones and depend on both parts.
    const Guid d = derivedGuid(*Guid::parse(instId), *Guid::parse(kPostId));
    CHECK_FALSE(d.isNull());
    CHECK(((d.hi >> 12) & 0xF) == 4);
    CHECK(d != derivedGuid(*Guid::parse(kPostId), *Guid::parse(instId)));
}

TEST_CASE("Prefabs nest, and overrides reach any level")
{
    Prefabs prefabs;
    prefabs.add("post", {boxEntity(kPostId, "post", {0, 0, 0}), boxEntity(kCapId, "cap", {0, 3, 0})});
    prefabs.add("pair", {instance(kLeftId, "left", "post", {-5, 0, 0}), instance(kRightId, "right", "post", {5, 0, 0})});
    const std::string a = "77777777-7777-4777-8777-777777777777";
    const std::string b = "88888888-8888-4888-8888-888888888888";
    // b: the right post's cap becomes metal (through the nested instance),
    //    and the whole left post moves up.
    const Json overrides = {{kRightId, {{"prefab", {{"overrides", {{kCapId, {{"shape", {{"material", "metal"}}}}}}}}}}},
                            {kLeftId, {{"transform", {{"position", {-5, 2, 0}}}}}}};
    const Json json = mapJson({instance(a, "a", "pair", {0, 0, 20}), instance(b, "b", "pair", {0, 0, -20}, 0, overrides)});
    std::string error;
    const auto map = parseMap(json, prefabs.source(), &error);
    REQUIRE_MESSAGE(map, error);
    REQUIRE(map->entities.size() == 8);
    CHECK(map->prefabs == std::vector<std::string>{"pair", "post"});
    std::set<Guid> ids;
    for (const MapEntity& e : map->entities)
        ids.insert(e.id);
    CHECK(ids.size() == 8);

    CHECK(named(*map, "a/right/cap").shape->material == "wall");
    CHECK(named(*map, "b/right/cap").shape->material == "metal");
    CHECK(named(*map, "b/right/post").shape->material == "wall");
    CHECK(named(*map, "a/left/cap").transform.position == glm::vec3(-5, 3, 20));
    CHECK(named(*map, "b/left/cap").transform.position == glm::vec3(-5, 5, -20));
    CHECK(named(*map, "b/left/cap").shape->size == glm::vec3(2, 3, 4)); // a patch, not a replacement
    // Nested ids derive from the inner instance's derived id.
    const Guid outer = *Guid::parse(a);
    const Guid inner = derivedGuid(outer, *Guid::parse(kLeftId));
    CHECK(named(*map, "a/left/post").id == derivedGuid(inner, *Guid::parse(kPostId)));
}

TEST_CASE("Prefab errors are reported")
{
    Prefabs prefabs;
    prefabs.add("post", {boxEntity(kPostId, "post", {0, 0, 0})});
    prefabs.add("loop_a", {instance(kLeftId, "", "loop_b", {0, 0, 0})});
    prefabs.add("loop_b", {instance(kRightId, "", "loop_a", {0, 0, 0})});
    const std::string id = "99999999-9999-4999-8999-999999999999";
    std::string error;
    auto check = [&](const Json& entity, const std::string& expected) {
        error.clear();
        CHECK_FALSE(parseMap(mapJson({entity}), prefabs.source(), &error));
        CHECK_MESSAGE(error.find(expected) != std::string::npos, error);
    };
    check(instance(id, "", "loop_a", {0, 0, 0}), "contains itself");
    check(instance(id, "", "missing", {0, 0, 0}), "not found");
    check(instance(id, "", "../secrets", {0, 0, 0}), "invalid prefab name");
    check(instance(id, "", "post", {0, 0, 0}, 0, {{kCapId, {{"shape", nullptr}}}}), "not in 'post'");
    check(instance(id, "", "post", {0, 0, 0}, 0, {{kPostId, {{"id", kCapId}}}}), "without \"id\"");
    check(instance(id, "", "post", {0, 0, 0}, 0, {{kPostId, {{"shape", {{"size", {0, 1, 1}}}}}}}), "positive");
    Json extra = instance(id, "", "post", {0, 0, 0});
    extra["spawn"] = {{"team", 0}};
    check(extra, "can't have \"spawn\"");

    // Without a prefab source (e.g. a map from the wire), instances are refused.
    CHECK_FALSE(parseMap(mapJson({instance(id, "", "post", {0, 0, 0})}), &error));
    CHECK(error.find("not available") != std::string::npos);

    // Too deep: a chain of nine prefabs.
    Prefabs deep;
    for (int i = 0; i < 9; ++i) {
        const std::string self = "level" + std::to_string(i);
        Json child = i == 8 ? boxEntity(kPostId, "post", {0, 0, 0})
                            : instance(kLeftId, "", "level" + std::to_string(i + 1), {0, 0, 0});
        deep.add(self, {child});
    }
    CHECK_FALSE(parseMap(mapJson({instance(id, "", "level0", {0, 0, 0})}), deep.source(), &error));
    CHECK(error.find("too deeply") != std::string::npos);

    CHECK(isValidPrefabName("crates/stack_2-b"));
    for (const char* bad : {"", "/abs", "a//b", "a/", "a.json", "..", "a b", "C:x"})
        CHECK_FALSE_MESSAGE(isValidPrefabName(bad), bad);
}

TEST_CASE("Twin Bases: two copies of one base prefab, point-symmetric")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    std::string error;
    const auto map = loadMapFile(*dir / "maps" / "twin_bases.json", &error);
    REQUIRE_MESSAGE(map, error);
    CHECK(map->prefabs == std::vector<std::string>{"twin_bases/base"});
    CHECK(map->entities.size() == 39);

    // Everything has a twin turned half a turn about the centre (the centre
    // pieces are their own twins), with the same shape and the other team.
    int flags[2] = {}, spawns[2] = {};
    for (const MapEntity& e : map->entities) {
        if (e.flag)
            ++flags[e.flag->team];
        if (e.spawn)
            ++spawns[e.spawn->team];
        const glm::vec3 mirrored{-e.transform.position.x, e.transform.position.y, -e.transform.position.z};
        const auto twin = std::find_if(map->entities.begin(), map->entities.end(), [&](const MapEntity& o) {
            return o.transform.position == mirrored && o.shape.has_value() == e.shape.has_value() &&
                   (!e.shape || o.shape->size == e.shape->size) && o.pickup.has_value() == e.pickup.has_value() &&
                   o.flag.has_value() == e.flag.has_value() && o.spawn.has_value() == e.spawn.has_value();
        });
        CHECK_MESSAGE(twin != map->entities.end(), e.name);
        if (twin != map->entities.end() && e.flag)
            CHECK(twin->flag->team == 1 - e.flag->team);
    }
    CHECK(flags[0] == 1);
    CHECK(flags[1] == 1);
    CHECK(spawns[0] == 2);
    CHECK(spawns[1] == 2);
    const MapEntity blueFlag = named(*map, "blue base/flag");
    CHECK(blueFlag.transform.position == glm::vec3(70, 0, 0));
    CHECK(blueFlag.flag->team == 1);
    CHECK(named(*map, "blue base/spawn north").transform.yawDegrees == -90.0f);
}
