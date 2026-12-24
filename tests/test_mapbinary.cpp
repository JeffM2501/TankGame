// Compiled maps: the binary form, its manifest, round trips against the JSON
// loader, and decoding hostile bytes.

#include "core/Paths.h"
#include "game/Protocol.h"
#include "sim/Defs.h"
#include "sim/Map.h"
#include "sim/MapBinary.h"
#include "sim/World.h"

#include <doctest/doctest.h>

#include <cmath>
#include <fstream>
#include <limits>

using namespace tg;
using namespace tg::sim;

namespace {

const std::filesystem::path& dataDir()
{
    static const std::filesystem::path dir = [] {
        const auto found = findDataDir();
        REQUIRE_MESSAGE(found, "data/ directory not found");
        return *found;
    }();
    return dir;
}

Guid guid(std::uint64_t n)
{
    return Guid{0x1234, n};
}

// A small map with every component, built directly.
Map sampleMap()
{
    Map m;
    m.name = "sample";
    m.author = "tests";
    m.license = "CC0";
    m.url = "https://example.invalid/sample";
    m.size = {120, 80};
    m.models = {"props/crate"};
    m.assets = {AssetRef{AssetKind::Model, "props/crate", 1234, hashBytes(std::vector<std::uint8_t>{1, 2, 3})}};
    m.prefabs = {"walls/corner"};

    MapEntity wall;
    wall.id = guid(1);
    wall.name = "corner/wall";
    wall.transform = {{10, 0, -5}, 30};
    wall.shape = ShapeComponent{ShapeType::Box, {4, 3, 1}, "wall"};
    MapEntity ramp;
    ramp.id = guid(2);
    ramp.transform = {{0, 0, 20}, -90};
    ramp.shape = ShapeComponent{ShapeType::Ramp, {4, 2, 8}, "box"};
    MapEntity pillar;
    pillar.id = guid(3);
    pillar.transform = {{-20, 0, 0}, 0};
    pillar.shape = ShapeComponent{ShapeType::Cylinder, {2, 6, 2}, "stone"};
    MapEntity spawn;
    spawn.id = guid(4);
    spawn.transform = {{0, 0, -30}, 180};
    spawn.spawn = SpawnComponent{1, 12};
    MapEntity target;
    target.id = guid(5);
    target.shape = ShapeComponent{ShapeType::Box, {1, 2, 1}, "target"};
    target.target = TargetComponent{150, 5};
    MapEntity pickup;
    pickup.id = guid(6);
    pickup.pickup = PickupComponent{PickupType::Ammo, 15};
    MapEntity flag;
    flag.id = guid(7);
    flag.flag = FlagComponent{3};
    MapEntity prop;
    prop.id = guid(8);
    prop.name = "crate";
    prop.transform = {{5, 0, 5}, 15};
    ModelComponent model;
    model.name = "props/crate";
    model.tint = {1, 0.8f, 0.6f};
    model.colliders.push_back(PlacedShape{ShapeComponent{ShapeType::Box, {1.5f, 1.5f, 1.5f}, "prop"}, {{5, 0, 5}, 15}});
    prop.model = model;
    MapEntity decoration = prop;
    decoration.id = guid(9);
    decoration.model->collision = false;
    decoration.model->colliders.clear();
    m.entities = {wall, ramp, pillar, spawn, target, pickup, flag, prop, decoration};
    return m;
}

void checkSameShape(const ShapeComponent& a, const ShapeComponent& b)
{
    CHECK(a.type == b.type);
    CHECK(a.size == b.size);
    CHECK(a.material == b.material);
}

void checkSameTransform(const TransformComponent& a, const TransformComponent& b)
{
    CHECK(a.position == b.position);
    CHECK(a.yawDegrees == b.yawDegrees);
}

// Field by field, so a lossy encoding shows which field it loses.
void checkSameMap(const Map& a, const Map& b)
{
    CHECK(a.name == b.name);
    CHECK(a.author == b.author);
    CHECK(a.license == b.license);
    CHECK(a.url == b.url);
    CHECK(a.size == b.size);
    CHECK(a.prefabs == b.prefabs);
    CHECK(a.models == b.models);
    CHECK(a.assets == b.assets);
    REQUIRE(a.entities.size() == b.entities.size());
    for (std::size_t i = 0; i < a.entities.size(); ++i) {
        const MapEntity& x = a.entities[i];
        const MapEntity& y = b.entities[i];
        CAPTURE(i);
        CHECK(x.id == y.id);
        CHECK(x.name == y.name);
        checkSameTransform(x.transform, y.transform);
        REQUIRE(x.shape.has_value() == y.shape.has_value());
        if (x.shape)
            checkSameShape(*x.shape, *y.shape);
        REQUIRE(x.spawn.has_value() == y.spawn.has_value());
        if (x.spawn) {
            CHECK(x.spawn->team == y.spawn->team);
            CHECK(x.spawn->radius == y.spawn->radius);
        }
        REQUIRE(x.target.has_value() == y.target.has_value());
        if (x.target) {
            CHECK(x.target->hitPoints == y.target->hitPoints);
            CHECK(x.target->respawnTime == y.target->respawnTime);
        }
        REQUIRE(x.pickup.has_value() == y.pickup.has_value());
        if (x.pickup) {
            CHECK(x.pickup->type == y.pickup->type);
            CHECK(x.pickup->respawnTime == y.pickup->respawnTime);
        }
        REQUIRE(x.flag.has_value() == y.flag.has_value());
        if (x.flag)
            CHECK(x.flag->team == y.flag->team);
        REQUIRE(x.model.has_value() == y.model.has_value());
        if (x.model) {
            CHECK(x.model->name == y.model->name);
            CHECK(x.model->tint == y.model->tint);
            CHECK(x.model->collision == y.model->collision);
            REQUIRE(x.model->colliders.size() == y.model->colliders.size());
            for (std::size_t c = 0; c < x.model->colliders.size(); ++c) {
                checkSameShape(x.model->colliders[c].shape, y.model->colliders[c].shape);
                checkSameTransform(x.model->colliders[c].transform, y.model->colliders[c].transform);
            }
        }
    }
}

bool decodes(const Map& m)
{
    return decodeMap(encodeMap(m)).has_value();
}

} // namespace

TEST_CASE("Compiled maps round-trip every component")
{
    const Map m = sampleMap();
    REQUIRE(validateMap(m));
    const auto bytes = encodeMap(m);
    std::string error;
    const auto back = decodeMap(bytes, &error);
    REQUIRE_MESSAGE(back, error);
    checkSameMap(m, *back);
    CHECK(encodeMap(*back) == bytes); // and encode again to the same bytes
}

TEST_CASE("The shipped maps compile to what the JSON loader gives")
{
    for (const char* name : {"proving_ground", "twin_bases"}) {
        CAPTURE(name);
        const auto file = dataDir() / "maps" / (std::string(name) + ".json");
        std::string error;
        const auto source = loadMapFile(file, &error);
        REQUIRE_MESSAGE(source, error);
        const auto compiled = compileMapFile(file, &error);
        REQUIRE_MESSAGE(compiled, error);
        CHECK(compiled->hash == hashBytes(compiled->bytes));

        // The manifest names each model file by its hash and size.
        REQUIRE(compiled->map.assets.size() == source->models.size());
        for (const AssetRef& a : compiled->map.assets) {
            const auto path = modelFile(modelDirForMap(file), a.name);
            CHECK(a.kind == AssetKind::Model);
            CHECK(a.size == std::filesystem::file_size(path));
            CHECK(a.hash == *hashFile(path));
        }
        Map withManifest = *source;
        withManifest.assets = compiled->map.assets;
        checkSameMap(withManifest, compiled->map);

        // Deterministic: compiling again gives the same bytes.
        CHECK(compileMapFile(file)->bytes == compiled->bytes);

        // The same world either way.
        const auto defs = loadDefs(dataDir(), &error);
        REQUIRE_MESSAGE(defs, error);
        World a(*defs, *source, {});
        World b(*defs, compiled->map, {});
        REQUIRE(a.solids().size() == b.solids().size());
        for (std::size_t i = 0; i < a.solids().size(); ++i) {
            CHECK(a.solids()[i].shape.base == b.solids()[i].shape.base);
            CHECK(a.solids()[i].shape.half == b.solids()[i].shape.half);
            CHECK(a.solids()[i].shape.yaw == b.solids()[i].shape.yaw);
            CHECK(a.solids()[i].visible == b.solids()[i].visible);
        }
        CHECK(a.flags().size() == b.flags().size());
        CHECK(a.pickups().size() == b.pickups().size());
    }
}

TEST_CASE("Compiled map files load as they are")
{
    const auto file = dataDir() / "maps" / "proving_ground.json";
    std::string error;
    const auto compiled = compileMapFile(file, &error);
    REQUIRE_MESSAGE(compiled, error);
    const auto out = std::filesystem::temp_directory_path() / "tankgame_test_proving_ground.tgmap";
    {
        std::ofstream f(out, std::ios::binary);
        f.write(reinterpret_cast<const char*>(compiled->bytes.data()), static_cast<std::streamsize>(compiled->bytes.size()));
    }
    const auto loaded = loadMap(out, &error);
    std::filesystem::remove(out);
    REQUIRE_MESSAGE(loaded, error);
    CHECK(loaded->hash == compiled->hash);
    CHECK(loaded->bytes == compiled->bytes);
    checkSameMap(loaded->map, compiled->map);
    CHECK(game::hashGameContent(dataDir(), sim::Defs{}, *loaded) == game::hashGameContent(dataDir(), sim::Defs{}, *compiled));

    // A different model file means different content, even with the same map JSON.
    auto changed = compiled->map;
    REQUIRE_FALSE(changed.assets.empty());
    changed.assets[0].hash.bytes[0] ^= 1;
    const auto other = loadCompiledMap(encodeMap(changed), &error);
    REQUIRE_MESSAGE(other, error);
    CHECK(game::hashGameContent(dataDir(), sim::Defs{}, *other) != game::hashGameContent(dataDir(), sim::Defs{}, *compiled));

    CHECK(resolveMapPath("data", "twin_bases") == std::filesystem::path("data") / "maps" / "twin_bases.json");
    CHECK(resolveMapPath("data", "x/y.tgmap") == std::filesystem::path("x/y.tgmap"));
    CHECK_FALSE(loadMap(std::filesystem::temp_directory_path() / "tankgame_no_such_map.tgmap", &error));
}

TEST_CASE("Decoding rejects truncated, padded and corrupted bytes")
{
    const auto bytes = encodeMap(sampleMap());
    std::string error;

    // Every prefix is too short.
    for (std::size_t n = 0; n < bytes.size(); ++n)
        CHECK_FALSE(decodeMap(std::span(bytes.data(), n)));
    auto padded = bytes;
    padded.push_back(0);
    CHECK_FALSE(decodeMap(padded, &error));
    CHECK(error.find("malformed") != std::string::npos);

    auto magic = bytes;
    magic[0] = 'X';
    CHECK_FALSE(decodeMap(magic, &error));
    CHECK(error.find("not a compiled map") != std::string::npos);
    auto version = bytes;
    version[8] = static_cast<std::uint8_t>(kCompiledMapVersion + 1);
    CHECK_FALSE(decodeMap(version, &error));
    CHECK(error.find("unsupported version") != std::string::npos);

    // Flipped bytes never crash; what decodes still passes validation.
    int decoded = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i)
        for (const std::uint8_t mask : {std::uint8_t{0x01}, std::uint8_t{0x80}, std::uint8_t{0xFF}}) {
            auto corrupt = bytes;
            corrupt[i] ^= mask;
            if (const auto m = decodeMap(corrupt)) {
                ++decoded;
                CHECK(validateMap(*m));
            }
        }
    CHECK(decoded > 0); // e.g. a changed letter in a name
}

TEST_CASE("Decoding checks the values")
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    std::string error;
    CHECK(decodes(sampleMap()));

    Map m = sampleMap();
    m.entities[0].shape->size.y = nan;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[0].shape->size.x = -1;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[2].shape->size.z = 3; // an oval cylinder
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[1].shape->type = static_cast<ShapeType>(7);
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[0].transform.position.x = inf;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[0].transform.position.z = 1.0e7f;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[3].spawn->team = 4;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[6].flag->team = 200;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[5].pickup->type = static_cast<PickupType>(9);
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[5].pickup->respawnTime = -1;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[4].target->hitPoints = 0;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[4].shape->type = ShapeType::Cylinder; // a target needs a box
    m.entities[4].shape->size = {1, 2, 1};
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[1].id = m.entities[0].id;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[1].id = Guid{};
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[7].model->name = "props/barrel"; // not in the manifest
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[7].model->tint.x = nan;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[8].model->colliders = m.entities[7].model->colliders; // colliders on a decoration
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.entities[7].model->colliders[0].shape.size.y = 0;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.assets.push_back(AssetRef{AssetKind::Model, "props/a", 1, {}}); // manifest out of order
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.assets[0].name = "../escape";
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.size.x = 0;
    CHECK_FALSE(decodes(m));
    m = sampleMap();
    m.name = std::string(Map::kMaxNameLength + 1, 'x');
    CHECK_FALSE(decodeMap(encodeMap(m), &error));

    // A count far beyond the bytes fails quickly rather than allocating.
    auto head = encodeMap(Map{});
    head.resize(head.size() - 3); // drop the three empty counts
    std::vector<std::uint8_t> huge = head;
    for (int i = 0; i < 10; ++i)
        huge.push_back(i < 9 ? 0xFF : 0x01); // varint ~2^64
    CHECK_FALSE(decodeMap(huge, &error));
}
