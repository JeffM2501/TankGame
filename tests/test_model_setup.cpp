// Model setup sidecars (tank_medium.model.json): colliders and attachment
// points kept beside a .glb without rewriting it.

#include "core/Guid.h"
#include "core/Hash.h"
#include "core/Paths.h"
#include "game/Content.h"
#include "net/Messages.h"
#include "sim/Defs.h"
#include "sim/MapBinary.h"
#include "sim/ModelCollision.h"
#include "sim/ModelSetup.h"
#include "sim/World.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

using namespace tg;
using namespace tg::sim;

namespace
{

std::filesystem::path DataDir()
{
    const auto dir = FindDataDir();
    REQUIRE(dir);
    return *dir;
}

// A scratch folder laid out as data/ is: maps/ and models/ side by side.
struct Scratch
{
    std::filesystem::path root;
    explicit Scratch(const std::string& name) : root(std::filesystem::temp_directory_path() / name)
    {
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root / "maps");
        std::filesystem::create_directories(root / "models" / "props");
    }
    ~Scratch()
    {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
    [[nodiscard]] std::filesystem::path Models() const
    {
        return root / "models";
    }
    void Write(const std::filesystem::path& file, const Json& json) const
    {
        std::ofstream(file) << json.dump(2);
    }
};

Json CrateMap()
{
    return {{"format", 2},
            {"size", {200, 200}},
            {"entities", Json::array({{{"id", Guid::Generate()},
                                       {"transform", {{"position", {0, 0, 10}}, {"yaw", 0}}},
                                       {"model", {{"name", "props/crate"}}}},
                                      {{"id", Guid::Generate()},
                                       {"transform", {{"position", {0, 0, -80}}, {"yaw", 0}}},
                                       {"spawn", {{"team", 0}}}}})}};
}

const Defs& GetDefs()
{
    static const Defs d = []
    {
        std::string error;
        auto loaded = LoadDefs(DataDir(), &error);
        REQUIRE_MESSAGE(loaded, error);
        return *loaded;
    }();
    return d;
}

} // namespace

TEST_CASE("Model setups round-trip, and bad ones are errors")
{
    const Json file = Json::parse(R"({
        "format": 1,
        "colliders": [
            { "type": "box", "position": [0, 0, 0.5], "size": [2, 1.5, 3] },
            { "type": "ramp", "position": [1, 0, -2], "yaw": 90, "size": [2, 1, 4] },
            { "type": "cylinder", "position": [0, 1.5, 0], "radius": 0.75, "height": 0.5 } ],
        "points": { "turret": [0, 1.4, 0], "muzzle": [0, 1.6, 2.6], "exhaust_left": [-0.8, 1, -2] } })");
    std::string error;
    const auto setup = ParseModelSetup(file, &error);
    REQUIRE_MESSAGE(setup, error);
    REQUIRE(setup->colliders);
    REQUIRE(setup->colliders->size() == 3);
    CHECK((*setup->colliders)[1].shape.type == ShapeType::RAMP);
    CHECK((*setup->colliders)[1].transform.yawDegrees == 90.0f);
    CHECK((*setup->colliders)[2].shape.size == glm::vec3(1.5f, 0.5f, 1.5f));
    REQUIRE(setup->FindPoint("muzzle"));
    CHECK(setup->FindPoint("muzzle")->position == glm::vec3(0.0f, 1.6f, 2.6f));
    CHECK(setup->points.size() == 3);
    CHECK_FALSE(setup->FindPoint("nowhere"));

    // Written and read again: the same setup (and the same text).
    const Json written = ModelSetupJson(*setup);
    const auto again = ParseModelSetup(written, &error);
    REQUIRE_MESSAGE(again, error);
    CHECK(ModelSetupJson(*again) == written);
    CHECK(again->points == setup->points);
    CHECK(written == file);

    // No colliders key: the .glb's nodes stay in charge. An empty list: none.
    CHECK_FALSE(ParseModelSetup(Json::parse(R"({"format": 1})"))->colliders);
    CHECK(ParseModelSetup(Json::parse(R"({"colliders": []})"))->colliders->empty());

    for (const char* bad :
         {R"({"format": 2})", R"({"colliders": {}})", R"({"colliders": [{"type": "cone"}]})",
          R"({"colliders": [{"type": "box", "size": [1, 0, 1]}]})",
          R"({"colliders": [{"type": "cylinder", "radius": 1}]})", R"({"points": {"bad name": [0, 0, 0]}})",
          R"({"points": {"turret": [0, 0]}})", R"({"points": []})"})
    {
        CAPTURE(bad);
        CHECK_FALSE(ParseModelSetup(Json::parse(bad)));
    }
    CHECK(ModelSetupFile("models/tank_medium.glb") == std::filesystem::path("models/tank_medium.model.json"));
}

TEST_CASE("A sidecar's colliders replace the model's nodes, and collide as they would")
{
    Scratch s("tankgame_model_setup");
    const auto glb = s.Models() / "props" / "crate.glb";
    std::filesystem::copy_file(sim::ModelFile(DataDir() / "models", "props/crate"), glb);
    std::string error;
    const auto fromNodes = LoadModelColliders(glb, &error);
    REQUIRE_MESSAGE(fromNodes, error);
    REQUIRE_FALSE(fromNodes->empty());

    const auto worldFrom = [&]()
    {
        auto map = ParseMap(CrateMap(), PrefabFolder(s.root / "prefabs"), ModelFolder(s.Models()), &error);
        REQUIRE_MESSAGE(map, error);
        return World(GetDefs(), *map, {});
    };
    const float nodesHit = worldFrom().RaycastStatic({0, 1, 0}, {0, 0, 1}, 50.0f);
    CHECK(nodesHit == doctest::Approx(9.2f)); // the crate's front face

    // The same shapes in a sidecar: the same collision.
    ModelSetup setup;
    setup.colliders = *fromNodes;
    s.Write(ModelSetupFile(glb), ModelSetupJson(setup));
    const auto fromSidecar = LoadModelColliders(glb, &error);
    REQUIRE_MESSAGE(fromSidecar, error);
    ModelSetup a, b;
    a.colliders = *fromSidecar;
    b.colliders = *fromNodes;
    CHECK(ModelSetupJson(a) == ModelSetupJson(b));
    CHECK(worldFrom().RaycastStatic({0, 1, 0}, {0, 0, 1}, 50.0f) == doctest::Approx(nodesHit));

    // A bigger box in the sidecar: tanks and shots meet that instead.
    setup.colliders = std::vector<PlacedShape>{{{ShapeType::BOX, {4, 2, 4}, "box"}, {}}};
    s.Write(ModelSetupFile(glb), ModelSetupJson(setup));
    CHECK(worldFrom().RaycastStatic({0, 1, 0}, {0, 0, 1}, 50.0f) == doctest::Approx(8.0f));
    // None at all: nothing to hit.
    setup.colliders = std::vector<PlacedShape>{};
    s.Write(ModelSetupFile(glb), ModelSetupJson(setup));
    CHECK(worldFrom().RaycastStatic({0, 1, 0}, {0, 0, 1}, 50.0f) == doctest::Approx(50.0f));
    // A sidecar that doesn't load is the model's error.
    std::ofstream(ModelSetupFile(glb)) << "{ \"colliders\": [ { \"type\": \"cone\" } ] }";
    CHECK_FALSE(LoadModelColliders(glb, &error));
    CHECK(error.find("crate.model.json") != std::string::npos);
}

TEST_CASE("The manifest lists sidecars, and they travel with their models")
{
    Scratch s("tankgame_model_manifest");
    const auto glb = s.Models() / "props" / "crate.glb";
    std::filesystem::copy_file(sim::ModelFile(DataDir() / "models", "props/crate"), glb);
    s.Write(s.root / "maps" / "crates.json", CrateMap());
    std::string error;

    // Without a sidecar: just the model.
    auto plain = CompileMapFile(s.root / "maps" / "crates.json", &error);
    REQUIRE_MESSAGE(plain, error);
    REQUIRE(plain->map.assets.size() == 1);
    CHECK(plain->map.assets[0].kind == AssetKind::MODEL);

    // With one: the model, then its setup, hashed, and the map compiled with its colliders.
    ModelSetup setup;
    setup.colliders = std::vector<PlacedShape>{{{ShapeType::BOX, {4, 2, 4}, "box"}, {}}};
    setup.points = {{"top", {0, 2, 0}}};
    s.Write(ModelSetupFile(glb), ModelSetupJson(setup));
    auto compiled = CompileMapFile(s.root / "maps" / "crates.json", &error);
    REQUIRE_MESSAGE(compiled, error);
    REQUIRE(compiled->map.assets.size() == 2);
    const AssetRef& ref = compiled->map.assets[1];
    CHECK(ref.kind == AssetKind::MODEL_SETUP);
    CHECK(ref.name == "props/crate");
    CHECK(ref.hash == *HashFile(ModelSetupFile(glb)));
    CHECK(ref.size == std::filesystem::file_size(ModelSetupFile(glb)));
    CHECK(compiled->hash != plain->hash);
    // The compiled file keeps it.
    const auto decoded = LoadCompiledMap(compiled->bytes, &error);
    REQUIRE_MESSAGE(decoded, error);
    CHECK(decoded->map.assets == compiled->map.assets);

    // The content a server offers: map, model, setup; and the Welcome carries the kinds.
    const auto package = game::BuildContentPackage(*compiled, "crates", s.Models(), &error);
    REQUIRE_MESSAGE(package, error);
    REQUIRE(package->manifest.size() == 3);
    CHECK(package->manifest[2].kind == net::ManifestEntry::Kind::MODEL_SETUP);
    CHECK(package->files[2].size() == ref.size);
    net::Welcome welcome;
    welcome.mapName = "crates";
    welcome.manifest = package->manifest;
    const auto back = net::DecodeWelcome(net::Encode(welcome));
    REQUIRE(back);
    REQUIRE(back->manifest.size() == 3);
    CHECK(back->manifest[2].kind == net::ManifestEntry::Kind::MODEL_SETUP);
    CHECK(back->manifest[2].hash == ref.hash);
    CHECK(game::CheckManifest(back->manifest).empty());

    // A sidecar changed after compiling is caught, as a changed model is.
    setup.points.push_back({"side", {1, 1, 0}});
    s.Write(ModelSetupFile(glb), ModelSetupJson(setup));
    CHECK_FALSE(game::BuildContentPackage(*compiled, "crates", s.Models(), &error));
    CHECK(error.find("model setup") != std::string::npos);
}

TEST_CASE("Chassis take the turret pivot and muzzle from their model's sidecar")
{
    // A copy of the defs and mode scripts, with a sidecar beside the medium tank's hull.
    // Hull sidecars are in kit space, which faces -Z (defs/visuals.json turns it to +Z).
    Scratch s("tankgame_chassis_setup");
    std::filesystem::copy(DataDir() / "defs", s.root / "defs", std::filesystem::copy_options::recursive);
    std::filesystem::copy(DataDir() / "scripts", s.root / "scripts", std::filesystem::copy_options::recursive);
    std::filesystem::copy(DataDir() / "textures", s.root / "textures", std::filesystem::copy_options::recursive);
    std::string error;
    {
        const auto plain = LoadDefs(s.root, &error);
        REQUIRE_MESSAGE(plain, error);
        CHECK(plain->chassis.at("medium").turretPivot == glm::vec3(0.0f, 1.4f, 0.0f)); // chassis.json's
        CHECK(plain->setupFiles.empty());
    }
    const auto sidecar = s.root / "models" / "tanks" / "tank_medium_camo.model.json";
    std::filesystem::create_directories(sidecar.parent_path());
    ModelSetup setup;
    setup.points = {{"muzzle", {0.0f, 1.5f, -3.0f}}, {"turret", {0.0f, 1.5f, 0.0f}}};
    s.Write(sidecar, ModelSetupJson(setup));
    const auto withSetup = LoadDefs(s.root, &error);
    REQUIRE_MESSAGE(withSetup, error);
    const ChassisDef& medium = withSetup->chassis.at("medium");
    CHECK(medium.turretPivot.x == doctest::Approx(0.0f));
    CHECK(medium.turretPivot.y == doctest::Approx(1.5f));
    CHECK(medium.turretPivot.z == doctest::Approx(0.0f));
    CHECK(medium.muzzleLength == doctest::Approx(3.0f));
    CHECK(withSetup->chassis.at("light").turretPivot == glm::vec3(0.0f, 1.15f, 0.0f));
    REQUIRE(withSetup->setupFiles.size() == 1);
    CHECK(withSetup->setupFiles[0] == std::filesystem::path("models/tanks/tank_medium_camo.model.json"));

    // A muzzle without a turret pivot is an error, as is a bad sidecar.
    setup.points = {{"muzzle", {0.0f, 1.5f, -3.0f}}};
    s.Write(sidecar, ModelSetupJson(setup));
    CHECK_FALSE(LoadDefs(s.root, &error));
    CHECK(error.find("turret") != std::string::npos);
    std::ofstream(sidecar) << "{ \"points\": [] }";
    CHECK_FALSE(LoadDefs(s.root, &error));
}

TEST_CASE("Sidecars name treads that slide and wheels that turn")
{
    const Json file = Json::parse(R"({
        "format": 1,
        "treads": [ { "node": "treads_L", "scroll": [-2.5, 0] }, { "node": "treads_R", "scroll": [-2.5, 0.25] } ],
        "wheels": [ { "node": "wheel.001", "radius": 0.4 },
                    { "node": "sprocket", "radius": 0.3, "axis": [0, 0, 2], "pivot": [1, 0.3, -1.5] } ] })");
    std::string error;
    const auto setup = ParseModelSetup(file, &error);
    REQUIRE_MESSAGE(setup, error);
    REQUIRE(setup->treads.size() == 2);
    CHECK(setup->treads[1].node == "treads_R");
    CHECK(setup->treads[1].scroll == glm::vec2(-2.5f, 0.25f));
    REQUIRE(setup->wheels.size() == 2);
    CHECK(setup->wheels[0].node == "wheel.001");        // any glTF node name
    CHECK(setup->wheels[0].axis == glm::vec3(1, 0, 0)); // the default
    CHECK_FALSE(setup->wheels[0].pivot);
    CHECK(setup->wheels[1].axis == glm::vec3(0, 0, 1)); // made unit
    REQUIRE(setup->wheels[1].pivot);
    CHECK(*setup->wheels[1].pivot == glm::vec3(1.0f, 0.3f, -1.5f));

    const Json written = ModelSetupJson(*setup);
    const auto again = ParseModelSetup(written, &error);
    REQUIRE_MESSAGE(again, error);
    CHECK(again->treads == setup->treads);
    CHECK(again->wheels == setup->wheels);

    for (const char* bad :
         {R"({"treads": {}})", R"({"treads": [{"scroll": [1, 0]}]})", R"({"treads": [{"node": "t", "scroll": [1]}]})",
          R"({"wheels": [{"node": "w", "radius": 0}]})", R"({"wheels": [{"node": "w", "axis": [0, 0, 0]}]})",
          R"({"wheels": [{"node": "w", "pivot": [0, 0]}]})"})
    {
        CAPTURE(bad);
        CHECK_FALSE(ParseModelSetup(Json::parse(bad)));
    }

    // The shipped tracked hulls carry theirs onto the chassis's look.
    const auto dir = FindDataDir();
    REQUIRE(dir);
    const auto defs = LoadDefs(*dir, &error);
    REQUIRE_MESSAGE(defs, error);
    for (const auto& [id, look] : defs->visuals.chassis)
    {
        CAPTURE(id);
        if (look.hull == "tanks/tank_medium_camo" || look.hull == "tanks/tank_heavy_b50")
        {
            CHECK(look.treads.size() == 2);
        }
    }
}

TEST_CASE("Track motion: forward travel, and each side's share of a turn")
{
    TrackMotion m;
    m.Update({0, 0, 0}, 0.0f); // the first sight of a tank only sets where it is
    CHECK(m.travel == 0.0);
    // Forward is +Z at yaw 0 (ForwardFromYaw).
    for (int i = 1; i <= 10; ++i)
    {
        m.Update({0, 0, static_cast<float>(i)}, 0.0f);
    }
    CHECK(m.travel == doctest::Approx(10.0));
    CHECK(m.TravelAt(-1.5f) == doctest::Approx(10.0)); // straight on, both sides alike
    m.Update({0, 0, 9}, 0.0f);                         // backing up
    CHECK(m.travel == doctest::Approx(9.0));

    // Turning on the spot: the two sides roll opposite ways, as far as an
    // arc at their distance from the middle.
    TrackMotion spin;
    spin.Update({0, 0, 0}, 0.0f);
    spin.Update({0, 0, 0}, 0.5f);
    CHECK(spin.travel == doctest::Approx(0.0));
    CHECK(spin.TravelAt(1.2f) == doctest::Approx(-0.6));
    CHECK(spin.TravelAt(-1.2f) == doctest::Approx(0.6));

    // Across the wrap at pi: a small turn, not most of a circle.
    TrackMotion wrap;
    wrap.Update({0, 0, 0}, 3.1f);
    wrap.Update({0, 0, 0}, -3.1f);
    CHECK(wrap.turned == doctest::Approx(2.0 * 3.14159265 - 6.2).epsilon(0.001));

    // A respawn (a jump of over 4 m) isn't rolled.
    TrackMotion respawn;
    respawn.Update({0, 0, 0}, 0.0f);
    respawn.Update({0, 0, 50}, 0.0f);
    CHECK(respawn.travel == 0.0);
}
