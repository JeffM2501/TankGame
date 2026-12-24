// Props: collision primitives read from glTF nodes, the map's model
// component, the shipped placeholder props, and tanks and shots meeting them.

#include "core/Paths.h"
#include "game/Protocol.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/ModelCollision.h"
#include "sim/World.h"
#include "sim/MapBinary.h"

#include <doctest/doctest.h>

#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <map>

using namespace tg;
using namespace tg::sim;

namespace {

constexpr float kDt = 1.0f / 60.0f;

const std::filesystem::path& dataDir()
{
    static const std::filesystem::path dir = [] {
        const auto found = findDataDir();
        REQUIRE_MESSAGE(found, "data/ directory not found");
        return *found;
    }();
    return dir;
}

const Defs& defs()
{
    static const Defs d = [] {
        std::string error;
        auto loaded = loadDefs(dataDir(), &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

// A .gltf (JSON, no buffers) with the given nodes, all of them in the scene.
std::optional<std::vector<PlacedShape>> collidersOf(const Json& nodes, std::string* error = nullptr)
{
    Json roots = Json::array();
    std::vector<bool> child(nodes.size(), false);
    for (const Json& n : nodes)
        if (n.contains("children"))
            for (const Json& c : n.at("children"))
                child[c.get<std::size_t>()] = true;
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (!child[i])
            roots.push_back(i);
    const Json gltf = {{"asset", {{"version", "2.0"}}},
                       {"nodes", nodes},
                       {"scenes", Json::array({{{"nodes", roots}}})},
                       {"scene", 0}};
    const std::string text = gltf.dump();
    return parseModelColliders(text.data(), text.size(), error);
}

Json yawQuaternion(float degrees)
{
    const float half = glm::radians(degrees) * 0.5f;
    return Json::array({0.0f, std::sin(half), 0.0f, std::cos(half)});
}

Json propEntity(const std::string& model, glm::vec3 p, float yaw, Json extra = Json::object())
{
    Json m = {{"name", model}};
    m.update(extra);
    return {{"id", Guid::generate()},
            {"transform", {{"position", {p.x, p.y, p.z}}, {"yaw", yaw}}},
            {"model", m}};
}

Json spawnEntity(glm::vec3 p)
{
    return {{"id", Guid::generate()},
            {"transform", {{"position", {p.x, p.y, p.z}}, {"yaw", 0}}},
            {"spawn", {{"team", 0}}}};
}

// A map using the shipped models.
Map propMap(Json entities)
{
    entities.push_back(spawnEntity({0, 0, -80}));
    std::string error;
    auto map = parseMap({{"format", 2}, {"size", {200, 200}}, {"entities", entities}},
                        prefabFolder(dataDir() / "prefabs"), modelFolder(dataDir() / "models"), &error);
    REQUIRE_MESSAGE(map, error);
    return *map;
}

std::uint32_t place(World& world, glm::vec3 pos, float yawDeg)
{
    const std::uint32_t id = world.addTank(Loadout{"medium", "blaster", "", {}, ""}, 0);
    REQUIRE(id != 0);
    world.setTankState(id, pos, glm::radians(yawDeg));
    return id;
}

void drive(World& world, std::uint32_t id, float forward, float yawDeg)
{
    TankInput in;
    in.forward = forward;
    in.aimYaw = glm::radians(yawDeg);
    world.setInput(id, in);
    world.step(kDt);
}

} // namespace

TEST_CASE("Colliders are read from named glTF nodes")
{
    // A turned parent moves its collider child; meshes and other nodes are ignored.
    const Json nodes = Json::array({
        {{"name", "frame"}, {"translation", {1, 0, 2}}, {"rotation", yawQuaternion(90)}, {"children", {1}}},
        {{"name", "col_box.001"}, {"translation", {2, 0.5, 0}}, {"scale", {2, 1, 4}}},
        {{"name", "col_cyl_post"}, {"translation", {0, 1, 0}}, {"scale", {3, 2, 3}}},
        {{"name", "col_ramp"}, {"translation", {-5, 0.75, 0}}, {"rotation", yawQuaternion(-30)}, {"scale", {4, 1.5, 6}}},
        {{"name", "decoration"}, {"translation", {9, 9, 9}}},
    });
    std::string error;
    const auto colliders = collidersOf(nodes, &error);
    REQUIRE_MESSAGE(colliders, error);
    REQUIRE(colliders->size() == 3);

    const PlacedShape& box = (*colliders)[0];
    CHECK(box.shape.type == ShapeType::Box);
    CHECK(box.shape.size == glm::vec3(2, 1, 4));
    CHECK(box.transform.position.x == doctest::Approx(1.0f)); // (2, 0) turned 90 degrees is (0, -2)
    CHECK(box.transform.position.y == 0.0f);                    // bottom centre
    CHECK(box.transform.position.z == doctest::Approx(0.0f));
    CHECK(box.transform.yawDegrees == 90.0f); // exporter noise rounded away

    const PlacedShape& cyl = (*colliders)[1];
    CHECK(cyl.shape.type == ShapeType::Cylinder);
    CHECK(cyl.shape.size == glm::vec3(3, 2, 3));
    CHECK(cyl.transform.position == glm::vec3(0, 0, 0));
    CHECK(cyl.transform.yawDegrees == 0.0f);

    const PlacedShape& ramp = (*colliders)[2];
    CHECK(ramp.shape.type == ShapeType::Ramp);
    CHECK(ramp.shape.size == glm::vec3(4, 1.5f, 6));
    CHECK(ramp.transform.position == glm::vec3(-5, 0, 0));
    CHECK(ramp.transform.yawDegrees == -30.0f);

    CHECK(isColliderNodeName("col_box"));
    CHECK_FALSE(isColliderNodeName("collar"));
}

TEST_CASE("Bad colliders are errors")
{
    auto expectError = [](const Json& node, const std::string& needle) {
        std::string error;
        CHECK_FALSE(collidersOf(Json::array({node}), &error));
        CHECK_MESSAGE(error.find(needle) != std::string::npos, error);
    };
    const float s = std::sin(glm::radians(10.0f)), c = std::cos(glm::radians(10.0f));
    expectError({{"name", "col_box"}, {"rotation", {s, 0, 0, c}}}, "vertical axis");      // tilted
    expectError({{"name", "col_box"}, {"scale", {1, -1, 1}}}, "vertical axis");           // mirrored
    expectError({{"name", "col_cyl"}, {"scale", {2, 1, 3}}}, "X and Z scales must match"); // oval
    expectError({{"name", "col_sphere"}}, "unknown kind");
    expectError({{"name", "col_box"}, {"scale", {0, 1, 1}}}, "zero scale");

    std::string error;
    const std::string junk = "not a model";
    CHECK_FALSE(parseModelColliders(junk.data(), junk.size(), &error));
    CHECK_FALSE(loadModelColliders(dataDir() / "models" / "props" / "no_such_prop.glb", &error));
}

TEST_CASE("Maps place a model's colliders with the entity")
{
    // A stub source: one 2 m box a metre to the model's right.
    int loads = 0;
    const ModelSource models = [&](const std::string& name, std::string* error) -> std::optional<std::vector<PlacedShape>> {
        ++loads;
        if (name == "missing") {
            *error = "no such file";
            return std::nullopt;
        }
        PlacedShape box;
        box.shape.size = {2, 2, 2};
        box.transform.position = {1, 0, 0};
        return std::vector<PlacedShape>{box};
    };
    const PrefabSource noPrefabs = [](const std::string&, std::string* error) -> std::optional<Json> {
        *error = "none";
        return std::nullopt;
    };
    auto parse = [&](Json entities, std::string* error) {
        return parseMap({{"format", 2}, {"entities", std::move(entities)}}, noPrefabs, models, error);
    };

    std::string error;
    const auto map = parse(Json::array({propEntity("rocks/big", {10, 0, 10}, 90, {{"tint", {1, 0.5, 0.5}}}),
                                        propEntity("rocks/big", {0, 0, 0}, 0, {{"material", "stone"}}),
                                        propEntity("bush", {5, 0, 5}, 0, {{"collision", false}})}),
                           &error);
    REQUIRE_MESSAGE(map, error);
    CHECK(loads == 2); // each model read once
    CHECK(map->models == std::vector<std::string>{"bush", "rocks/big"});

    const ModelComponent& turned = *map->entities[0].model;
    CHECK(turned.tint == glm::vec3(1, 0.5f, 0.5f));
    REQUIRE(turned.colliders.size() == 1);
    CHECK(turned.colliders[0].transform.position == glm::vec3(10, 0, 9)); // quarter turns are exact
    CHECK(turned.colliders[0].transform.yawDegrees == 90.0f);
    CHECK(turned.colliders[0].shape.material == "prop");
    CHECK(map->entities[1].model->colliders[0].shape.material == "stone");
    CHECK(map->entities[2].model->colliders.empty()); // decoration

    // In the world the colliders are solids, belonging to the entity, not drawn.
    Json withSpawn = Json::array({propEntity("rocks/big", {10, 0, 10}, 90), spawnEntity({0, 0, -50})});
    const auto playable = parse(withSpawn, &error);
    REQUIRE_MESSAGE(playable, error);
    World world(defs(), *playable, {});
    REQUIRE(world.solids().size() == 1);
    CHECK_FALSE(world.solids()[0].visible);
    CHECK(world.solids()[0].entity == playable->entities[0].id);

    CHECK_FALSE(parse(Json::array({propEntity("missing", {}, 0)}), &error));
    CHECK(error.find("no such file") != std::string::npos);
    CHECK_FALSE(parse(Json::array({propEntity("../escape", {}, 0)}), &error));
    CHECK(error.find("invalid model name") != std::string::npos);
    CHECK_FALSE(parseMap({{"format", 2}, {"entities", Json::array({propEntity("rocks/big", {}, 0)})}}, &error));
    CHECK(error.find("models are not available") != std::string::npos);
}

TEST_CASE("The placeholder props carry their collision")
{
    const std::map<std::string, std::size_t> expected = {{"crate", 1}, {"crate_stack", 3}, {"barrier", 1},
                                                         {"tower", 6}, {"ramp", 1},        {"pillar", 2}};
    for (const auto& [name, count] : expected) {
        CAPTURE(name);
        std::string error;
        const auto colliders = loadModelColliders(modelFile(dataDir() / "models", "props/" + name), &error);
        REQUIRE_MESSAGE(colliders, error);
        CHECK(colliders->size() == count);
        for (const PlacedShape& c : *colliders)
            CHECK(c.transform.position.y >= 0.0f); // nothing below the model's origin
    }
    std::string error;
    const auto crate = loadModelColliders(modelFile(dataDir() / "models", "props/crate"), &error);
    REQUIRE(crate);
    CHECK((*crate)[0].shape.size == glm::vec3(1.6f));
    CHECK((*crate)[0].transform.position == glm::vec3(0.0f));
    const auto stack = loadModelColliders(modelFile(dataDir() / "models", "props/crate_stack"), &error);
    REQUIRE(stack);
    CHECK((*stack)[2].transform.yawDegrees == 20.0f);
    CHECK((*stack)[2].transform.position.y == 1.6f);
    const auto ramp = loadModelColliders(modelFile(dataDir() / "models", "props/ramp"), &error);
    REQUIRE(ramp);
    CHECK((*ramp)[0].shape.type == ShapeType::Ramp);
    const auto pillar = loadModelColliders(modelFile(dataDir() / "models", "props/pillar"), &error);
    REQUIRE(pillar);
    CHECK((*pillar)[0].shape.type == ShapeType::Cylinder);
    CHECK((*pillar)[0].shape.size.x == 1.8f);

    // Proving Ground places them, and its content hash covers the model files.
    const auto map = loadMapFile(dataDir() / "maps" / "proving_ground.json", &error);
    REQUIRE_MESSAGE(map, error);
    CHECK(std::find(map->models.begin(), map->models.end(), "props/tower") != map->models.end());
    World world(defs(), *map, {});
    const auto hidden = std::count_if(world.solids().begin(), world.solids().end(),
                                      [](const Solid& s) { return !s.visible; });
    CHECK(hidden == 2 * 1 + 3 + 3 * 1 + 6 + 1 + 2); // crates, stack, barriers, tower, ramp, pillar
    const auto compiled = compileMapFile(dataDir() / "maps" / "proving_ground.json", &error);
    REQUIRE_MESSAGE(compiled, error);
    CHECK(compiled->map.assets.size() == map->models.size());
    CHECK(game::hashGameContent(dataDir(), defs(), *compiled));
}

TEST_CASE("Tanks and shots meet props by their colliders")
{
    // A crate ahead, the prop ramp to the side.
    World world(defs(), propMap(Json::array({propEntity("props/crate", {0, 0, 10}, 0),
                                             propEntity("props/ramp", {20, 0, 0}, 0)})),
                {});
    const std::uint32_t id = place(world, {0, 0, -5}, 0);
    const Tank& t = *world.findTank(id);
    for (int i = 0; i < 120; ++i)
        drive(world, id, 1.0f, 0.0f);
    CHECK(t.position.z < 10.0f - 0.8f - t.chassis->collisionRadius + 0.01f);
    CHECK(t.position.z > 10.0f - 0.8f - t.chassis->collisionRadius - 0.3f); // stopped by it, not short of it

    // Rays hit the crate's front face (shots and sight use the same shapes).
    CHECK(world.raycastStatic({0, 1, 0}, {0, 0, 1}, 50.0f) == doctest::Approx(9.2f));
    CHECK_FALSE(world.lineOfSight({0, 1, 0}, {0, 1, 20}));
    CHECK(world.lineOfSight({0, 2, 0}, {0, 2, 20})); // over it

    // The ramp prop is 14 degrees: tanks drive up it.
    const std::uint32_t climber = place(world, {20, 0, -10}, 0);
    const Tank& c = *world.findTank(climber);
    float highest = 0.0f;
    for (int i = 0; i < 90; ++i) {
        drive(world, climber, 1.0f, 0.0f);
        highest = std::max(highest, c.position.y);
    }
    CHECK(highest > 1.2f);
}
