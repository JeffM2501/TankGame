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

namespace
{

const std::filesystem::path& DataDir()
{
    static const std::filesystem::path dir = []
    {
        const auto found = FindDataDir();
        REQUIRE_MESSAGE(found, "data/ directory not found");
        return *found;
    }();
    return dir;
}

Guid MakeGuid(std::uint64_t n)
{
    return Guid{0x1234, n};
}

// A small map with every component, built directly.
Map SampleMap()
{
    Map m;
    m.name = "sample";
    m.author = "tests";
    m.license = "CC0";
    m.url = "https://example.invalid/sample";
    m.size = {120, 80};
    m.models = {"props/crate"};
    m.assets = {AssetRef{AssetKind::MODEL, "props/crate", 1234, HashBytes(std::vector<std::uint8_t>{1, 2, 3})}};
    m.prefabs = {"walls/corner"};

    MapEntity wall;
    wall.id = MakeGuid(1);
    wall.name = "corner/wall";
    wall.transform = {{10, 0, -5}, 30};
    wall.shape = ShapeComponent{ShapeType::BOX, {4, 3, 1}, "wall"};
    MapEntity ramp;
    ramp.id = MakeGuid(2);
    ramp.transform = {{0, 0, 20}, -90};
    ramp.shape = ShapeComponent{ShapeType::RAMP, {4, 2, 8}, "box"};
    MapEntity pillar;
    pillar.id = MakeGuid(3);
    pillar.transform = {{-20, 0, 0}, 0};
    pillar.shape = ShapeComponent{ShapeType::CYLINDER, {2, 6, 2}, "stone"};
    MapEntity spawn;
    spawn.id = MakeGuid(4);
    spawn.transform = {{0, 0, -30}, 180};
    spawn.spawn = SpawnComponent{1, 12};
    MapEntity target;
    target.id = MakeGuid(5);
    target.shape = ShapeComponent{ShapeType::BOX, {1, 2, 1}, "target"};
    target.target = TargetComponent{150, 5};
    MapEntity pickup;
    pickup.id = MakeGuid(6);
    pickup.pickup = PickupComponent{PickupType::AMMO, 15};
    MapEntity flag;
    flag.id = MakeGuid(7);
    flag.flag = FlagComponent{3};
    MapEntity prop;
    prop.id = MakeGuid(8);
    prop.name = "crate";
    prop.transform = {{5, 0, 5}, 15};
    ModelComponent model;
    model.name = "props/crate";
    model.tint = {1, 0.8f, 0.6f};
    model.colliders.push_back(PlacedShape{ShapeComponent{ShapeType::BOX, {1.5f, 1.5f, 1.5f}, "prop"}, {{5, 0, 5}, 15}});
    prop.model = model;
    MapEntity decoration = prop;
    decoration.id = MakeGuid(9);
    decoration.model->collision = false;
    decoration.model->colliders.clear();
    m.entities = {wall, ramp, pillar, spawn, target, pickup, flag, prop, decoration};
    return m;
}

void CheckSameShape(const ShapeComponent& a, const ShapeComponent& b)
{
    CHECK(a.type == b.type);
    CHECK(a.size == b.size);
    CHECK(a.material == b.material);
}

void CheckSameTransform(const TransformComponent& a, const TransformComponent& b)
{
    CHECK(a.position == b.position);
    CHECK(a.yawDegrees == b.yawDegrees);
}

// Field by field, so a lossy encoding shows which field it loses.
void CheckSameMap(const Map& a, const Map& b)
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
    for (std::size_t i = 0; i < a.entities.size(); ++i)
    {
        const MapEntity& x = a.entities[i];
        const MapEntity& y = b.entities[i];
        CAPTURE(i);
        CHECK(x.id == y.id);
        CHECK(x.name == y.name);
        CheckSameTransform(x.transform, y.transform);
        REQUIRE(x.shape.has_value() == y.shape.has_value());
        if (x.shape)
        {
            CheckSameShape(*x.shape, *y.shape);
        }
        REQUIRE(x.spawn.has_value() == y.spawn.has_value());
        if (x.spawn)
        {
            CHECK(x.spawn->team == y.spawn->team);
            CHECK(x.spawn->radius == y.spawn->radius);
        }
        REQUIRE(x.target.has_value() == y.target.has_value());
        if (x.target)
        {
            CHECK(x.target->hitPoints == y.target->hitPoints);
            CHECK(x.target->respawnTime == y.target->respawnTime);
        }
        REQUIRE(x.pickup.has_value() == y.pickup.has_value());
        if (x.pickup)
        {
            CHECK(x.pickup->type == y.pickup->type);
            CHECK(x.pickup->respawnTime == y.pickup->respawnTime);
        }
        REQUIRE(x.flag.has_value() == y.flag.has_value());
        if (x.flag)
        {
            CHECK(x.flag->team == y.flag->team);
        }
        REQUIRE(x.model.has_value() == y.model.has_value());
        if (x.model)
        {
            CHECK(x.model->name == y.model->name);
            CHECK(x.model->tint == y.model->tint);
            CHECK(x.model->collision == y.model->collision);
            REQUIRE(x.model->colliders.size() == y.model->colliders.size());
            for (std::size_t c = 0; c < x.model->colliders.size(); ++c)
            {
                CheckSameShape(x.model->colliders[c].shape, y.model->colliders[c].shape);
                CheckSameTransform(x.model->colliders[c].transform, y.model->colliders[c].transform);
            }
        }
    }
}

bool Decodes(const Map& m)
{
    return DecodeMap(EncodeMap(m)).has_value();
}

} // namespace

TEST_CASE("Compiled maps round-trip every component")
{
    const Map m = SampleMap();
    REQUIRE(ValidateMap(m));
    const auto bytes = EncodeMap(m);
    std::string error;
    const auto back = DecodeMap(bytes, &error);
    REQUIRE_MESSAGE(back, error);
    CheckSameMap(m, *back);
    CHECK(EncodeMap(*back) == bytes); // and encode again to the same bytes
}

TEST_CASE("The shipped maps compile to what the JSON loader gives")
{
    for (const char* name : {"proving_ground", "twin_bases"})
    {
        CAPTURE(name);
        const auto file = DataDir() / "maps" / (std::string(name) + ".json");
        std::string error;
        const auto source = LoadMapFile(file, &error);
        REQUIRE_MESSAGE(source, error);
        const auto compiled = CompileMapFile(file, &error);
        REQUIRE_MESSAGE(compiled, error);
        CHECK(compiled->hash == HashBytes(compiled->bytes));

        // The manifest names each model file by its hash and size.
        REQUIRE(compiled->map.assets.size() == source->models.size());
        for (const AssetRef& a : compiled->map.assets)
        {
            const auto path = ModelFile(ModelDirForMap(file), a.name);
            CHECK(a.kind == AssetKind::MODEL);
            CHECK(a.size == std::filesystem::file_size(path));
            CHECK(a.hash == *HashFile(path));
        }
        Map withManifest = *source;
        withManifest.assets = compiled->map.assets;
        CheckSameMap(withManifest, compiled->map);

        // Deterministic: compiling again gives the same bytes.
        CHECK(CompileMapFile(file)->bytes == compiled->bytes);

        // The same world either way.
        const auto defs = LoadDefs(DataDir(), &error);
        REQUIRE_MESSAGE(defs, error);
        World a(*defs, *source, {});
        World b(*defs, compiled->map, {});
        REQUIRE(a.Solids().size() == b.Solids().size());
        for (std::size_t i = 0; i < a.Solids().size(); ++i)
        {
            CHECK(a.Solids()[i].shape.base == b.Solids()[i].shape.base);
            CHECK(a.Solids()[i].shape.half == b.Solids()[i].shape.half);
            CHECK(a.Solids()[i].shape.yaw == b.Solids()[i].shape.yaw);
            CHECK(a.Solids()[i].visible == b.Solids()[i].visible);
        }
        CHECK(a.Flags().size() == b.Flags().size());
        CHECK(a.Pickups().size() == b.Pickups().size());
    }
}

TEST_CASE("Compiled map files load as they are")
{
    const auto file = DataDir() / "maps" / "proving_ground.json";
    std::string error;
    const auto compiled = CompileMapFile(file, &error);
    REQUIRE_MESSAGE(compiled, error);
    const auto out = std::filesystem::temp_directory_path() / "tankgame_test_proving_ground.tgmap";
    {
        std::ofstream f(out, std::ios::binary);
        f.write(reinterpret_cast<const char*>(compiled->bytes.data()),
                static_cast<std::streamsize>(compiled->bytes.size()));
    }
    const auto loaded = LoadMap(out, &error);
    std::filesystem::remove(out);
    REQUIRE_MESSAGE(loaded, error);
    CHECK(loaded->hash == compiled->hash);
    CHECK(loaded->bytes == compiled->bytes);
    CheckSameMap(loaded->map, compiled->map);
    CHECK(game::HashGameContent(DataDir(), sim::Defs{}, *loaded) ==
          game::HashGameContent(DataDir(), sim::Defs{}, *compiled));

    // A different model file means different content, even with the same map JSON.
    auto changed = compiled->map;
    REQUIRE_FALSE(changed.assets.empty());
    changed.assets[0].hash.bytes[0] ^= 1;
    const auto other = LoadCompiledMap(EncodeMap(changed), &error);
    REQUIRE_MESSAGE(other, error);
    CHECK(game::HashGameContent(DataDir(), sim::Defs{}, *other) !=
          game::HashGameContent(DataDir(), sim::Defs{}, *compiled));

    CHECK(ResolveMapPath("data", "twin_bases") == std::filesystem::path("data") / "maps" / "twin_bases.json");
    CHECK(ResolveMapPath("data", "x/y.tgmap") == std::filesystem::path("x/y.tgmap"));
    CHECK_FALSE(LoadMap(std::filesystem::temp_directory_path() / "tankgame_no_such_map.tgmap", &error));
}

TEST_CASE("The game rules match whichever line endings they were checked out with")
{
    std::string error;
    const auto map = CompileMapFile(DataDir() / "maps" / "proving_ground.json", &error);
    REQUIRE_MESSAGE(map, error);
    const auto root = std::filesystem::temp_directory_path() / "tankgame_test_line_endings";
    // The defs with every line ending `end`, and `extra` after them.
    const auto hash = [&](const std::string& end, const std::string& extra)
    {
        for (const auto& name : DefsFiles())
        {
            std::ifstream in(DataDir() / name, std::ios::binary);
            REQUIRE(in);
            std::filesystem::create_directories((root / name).parent_path());
            std::ofstream out(root / name, std::ios::binary);
            for (std::string line; std::getline(in, line);)
            {
                if (line.ends_with('\r'))
                {
                    line.pop_back();
                }
                out << line << end;
            }
            out << extra;
        }
        return game::HashGameContent(root, Defs{}, *map);
    };
    const auto plain = hash("\n", "");
    REQUIRE(plain);
    CHECK(hash("\r\n", "") == plain);
    CHECK(hash("\n", " ") != plain); // any other difference still counts
    std::filesystem::remove_all(root);
}

TEST_CASE("Decoding rejects truncated, padded and corrupted bytes")
{
    const auto bytes = EncodeMap(SampleMap());
    std::string error;

    // Every prefix is too short.
    for (std::size_t n = 0; n < bytes.size(); ++n)
    {
        CHECK_FALSE(DecodeMap(std::span(bytes.data(), n)));
    }
    auto padded = bytes;
    padded.push_back(0);
    CHECK_FALSE(DecodeMap(padded, &error));
    CHECK(error.find("malformed") != std::string::npos);

    auto magic = bytes;
    magic[0] = 'X';
    CHECK_FALSE(DecodeMap(magic, &error));
    CHECK(error.find("not a compiled map") != std::string::npos);
    auto version = bytes;
    version[8] = static_cast<std::uint8_t>(COMPILED_MAP_VERSION + 1);
    CHECK_FALSE(DecodeMap(version, &error));
    CHECK(error.find("unsupported version") != std::string::npos);

    // Flipped bytes never crash; what decodes still passes validation.
    int decoded = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i)
    {
        for (const std::uint8_t mask : {std::uint8_t{0x01}, std::uint8_t{0x80}, std::uint8_t{0xFF}})
        {
            auto corrupt = bytes;
            corrupt[i] ^= mask;
            if (const auto m = DecodeMap(corrupt))
            {
                ++decoded;
                CHECK(ValidateMap(*m));
            }
        }
    }
    CHECK(decoded > 0); // e.g. a changed letter in a name
}

TEST_CASE("Decoding checks the values")
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    std::string error;
    CHECK(Decodes(SampleMap()));

    Map m = SampleMap();
    m.entities[0].shape->size.y = nan;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[0].shape->size.x = -1;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[2].shape->size.z = 3; // an oval cylinder
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[1].shape->type = static_cast<ShapeType>(7);
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[0].transform.position.x = inf;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[0].transform.position.z = 1.0e7f;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[3].spawn->team = 4;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[6].flag->team = 200;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[5].pickup->type = static_cast<PickupType>(9);
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[5].pickup->respawnTime = -1;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[4].target->hitPoints = 0;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[4].shape->type = ShapeType::CYLINDER; // a target needs a box
    m.entities[4].shape->size = {1, 2, 1};
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[1].id = m.entities[0].id;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[1].id = Guid{};
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[7].model->name = "props/barrel"; // not in the manifest
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[7].model->tint.x = nan;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[8].model->colliders = m.entities[7].model->colliders; // colliders on a decoration
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.entities[7].model->colliders[0].shape.size.y = 0;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.assets.push_back(AssetRef{AssetKind::MODEL, "props/a", 1, {}}); // manifest out of order
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.assets[0].name = "../escape";
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.size.x = 0;
    CHECK_FALSE(Decodes(m));
    m = SampleMap();
    m.name = std::string(Map::MAX_NAME_LENGTH + 1, 'x');
    CHECK_FALSE(DecodeMap(EncodeMap(m), &error));

    // A count far beyond the bytes fails quickly rather than allocating.
    auto head = EncodeMap(Map{});
    head.resize(head.size() - 3); // drop the three empty counts
    std::vector<std::uint8_t> huge = head;
    for (int i = 0; i < 10; ++i)
    {
        huge.push_back(i < 9 ? 0xFF : 0x01); // varint ~2^64
    }
    CHECK_FALSE(DecodeMap(huge, &error));
}
