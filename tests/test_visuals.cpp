// Tank visuals (defs/visuals.json): every chassis, weapon and accessory has a
// look whose models load, as do pickups, projectiles, the drone, the flag and
// the team marker; each hull's sidecar has every mount point; a tank
// is assembled from its loadout onto the right mounts; and a server's content
// manifest carries the kit.

#include "core/Paths.h"
#include "game/Content.h"
#include "render/ModelData.h"
#include "sim/Defs.h"
#include "sim/MapBinary.h"
#include "sim/ModelSetup.h"
#include "sim/Visuals.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>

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

const Defs& GetDefs()
{
    static const Defs d = []
    {
        std::string error;
        auto loaded = LoadDefs(DataDir(), &error);
        REQUIRE_MESSAGE(loaded, error);
        return std::move(*loaded);
    }();
    return d;
}

const TankPart* PartOn(const TankLook& look, const std::string& mount)
{
    const auto it = std::find_if(look.parts.begin(), look.parts.end(),
                                 [&](const TankPart& p)
                                 {
                                     return p.mount == mount;
                                 });
    return it != look.parts.end() ? &*it : nullptr;
}

} // namespace

TEST_CASE("Every chassis, weapon and accessory has a visual, and its models load")
{
    const TankVisuals& v = GetDefs().visuals;
    for (const auto& [id, c] : GetDefs().chassis)
    {
        CAPTURE(id);
        REQUIRE(v.chassis.contains(id));
        CHECK(c.model == "models/" + v.chassis.at(id).hull + ".glb");
    }
    for (const auto& [id, w] : GetDefs().weapons)
    {
        CHECK_MESSAGE(v.weapons.contains(id), "weapon " << id);
    }
    for (const auto& [id, a] : GetDefs().accessories)
    {
        CHECK_MESSAGE(v.accessories.contains(id), "accessory " << id);
    }
    // Both pickup types have a model (they are in the kit, so loaded and sent like the rest).
    for (const char* type : {"armor", "ammo"})
    {
        CAPTURE(type);
        REQUIRE(v.pickups.contains(type));
        const auto names = v.ModelNames();
        CHECK(std::find(names.begin(), names.end(), v.pickups.at(type).model) != names.end());
    }
    // So do every projectile weapon's shots, the Drone Turret and the flag.
    const auto names = v.ModelNames();
    const auto listed = [&](const std::string& model)
    {
        return std::find(names.begin(), names.end(), model) != names.end();
    };
    for (const auto& [id, w] : GetDefs().weapons)
    {
        if (w.type == WeaponType::PROJECTILE)
        {
            CAPTURE(id);
            REQUIRE(v.projectiles.contains(id));
            CHECK(listed(v.projectiles.at(id).model));
        }
    }
    REQUIRE_FALSE(v.drone.model.empty());
    REQUIRE_FALSE(v.flag.model.empty());
    REQUIRE_FALSE(v.marker.model.empty());
    CHECK(listed(v.drone.model));
    CHECK(listed(v.flag.model));
    CHECK(listed(v.marker.model));
    // Turbo Boost and Jump Jets say where their nozzles are; jets point down.
    REQUIRE(v.accessories.at("turbo").exhausts.size() == 2);
    // Jump jets: two on the booster and two under the nose, all pointing down.
    const auto& jj = v.accessories.at("jumpjets").exhausts;
    REQUIRE(jj.size() == 4);
    CHECK(std::count_if(jj.begin(), jj.end(),
                        [](const PartExhaust& ex)
                        {
                            return ex.mount == "front";
                        }) == 2);
    for (const PartExhaust& ex : jj)
    {
        CHECK(ex.dir.y < -0.5f);
    }
    for (const PartExhaust& ex : v.accessories.at("turbo").exhausts)
    {
        CHECK(ex.dir.z > 0.9f); // out of the back (kit space faces -Z)
    }

    // Every model the visuals name reads cleanly; hulls have a turret and a barrel to articulate.
    std::set<std::string> hulls;
    for (const auto& [id, c] : v.chassis)
    {
        hulls.insert(c.hull);
    }
    for (const std::string& name : v.ModelNames())
    {
        CAPTURE(name);
        std::string error;
        const auto model = render::ReadModel(ModelFile(DataDir() / "models", name), &error);
        REQUIRE_MESSAGE(model, error);
        CHECK(model->warnings.empty());
        if (hulls.contains(name))
        {
            const auto has = [&](const char* node)
            {
                return std::any_of(model->nodes.begin(), model->nodes.end(),
                                   [&](const render::NodeData& n)
                                   {
                                       return n.name == node;
                                   });
            };
            CHECK(has("turret"));
            CHECK(has("barrel"));
        }
        // The drone's head turns and the flag's cloth sways: they need those nodes.
        if (name == v.drone.model)
        {
            CHECK(std::any_of(model->nodes.begin(), model->nodes.end(),
                              [](const render::NodeData& n)
                              {
                                  return n.name == "turret";
                              }));
        }
        if (name == v.flag.model)
        {
            CHECK(std::any_of(model->nodes.begin(), model->nodes.end(),
                              [](const render::NodeData& n)
                              {
                                  return n.name == "cloth";
                              }));
        }
    }

    // Each hull's sidecar has every mount point, and its turret point is the chassis's pivot.
    for (const auto& [id, c] : v.chassis)
    {
        CAPTURE(id);
        std::string error;
        const auto setup = LoadModelSetup(ModelFile(DataDir() / "models", c.hull), &error);
        REQUIRE_MESSAGE(setup, error);
        for (const auto& [mount, def] : v.mounts)
        {
            CHECK_MESSAGE(setup->FindPoint(mount), "no point " << mount);
        }
        REQUIRE(setup->FindPoint("turret"));
        const glm::vec3 pivot = c.ToTank(setup->FindPoint("turret")->position);
        CHECK(glm::distance(pivot, GetDefs().chassis.at(id).turretPivot) < 1e-5f);
        CHECK(glm::distance(c.ToKit(pivot), setup->FindPoint("turret")->position) < 1e-5f);
        // Every shipped build places every accessory it carries.
        const TankLook look = AssembleTank(v, GetDefs().DefaultLoadout(id));
        CHECK(look.parts.size() == 1 + !GetDefs().DefaultLoadout(id).alt.empty() +
                                       GetDefs().DefaultLoadout(id).passives.size() +
                                       !GetDefs().DefaultLoadout(id).active.empty());
    }
    for (const auto& [id, preset] : GetDefs().presets)
    {
        CAPTURE(id);
        const Loadout& l = preset.loadout;
        const TankLook look = AssembleTank(v, l);
        CHECK(look.parts.size() == 1 + !l.alt.empty() + l.passives.size() + !l.active.empty());
    }
}

TEST_CASE("Rockets and missiles trail fire and smoke from their nozzles; bullets don't")
{
    const auto& p = GetDefs().visuals.projectiles;
    for (const char* id : {"rockets", "missiles"})
    {
        CAPTURE(id);
        const sim::ProjectileTrail& t = p.at(id).trail;
        CHECK(t.on);
        CHECK(t.at < -0.3f); // at the tail, behind the model's centre
    }
    CHECK_FALSE(p.at("chaingun").trail.on);
    CHECK_FALSE(p.at("grenade").trail.on);
}

TEST_CASE("Projectile, drone and flag visuals must name real projectile weapons and fit")
{
    // A copy of the data LoadDefs reads, with visuals.json edited.
    const auto root = std::filesystem::temp_directory_path() / "tankgame_projectile_visuals";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    for (const char* dir : {"defs", "scripts", "textures"})
    {
        std::filesystem::copy(DataDir() / dir, root / dir, std::filesystem::copy_options::recursive);
    }
    std::ifstream in(DataDir() / "defs" / "visuals.json", std::ios::binary);
    const std::string shipped((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::string cannon = "\"cannon\":       { \"model\": \"projectiles/proj_shell\" },";
    const std::string drone = "\"drone\": { \"model\": \"objects/drone_turret\" }";
    REQUIRE(shipped.find(cannon) != std::string::npos);
    REQUIRE(shipped.find(drone) != std::string::npos);
    const auto tryWith = [&](const std::string& from, const std::string& to)
    {
        std::string text = shipped;
        text.replace(text.find(from), from.size(), to);
        std::ofstream(root / "defs" / "visuals.json", std::ios::binary) << text;
        std::string error;
        const bool loaded = LoadDefs(root, &error).has_value();
        return loaded ? std::string() : error;
    };
    CHECK(tryWith(cannon, cannon).empty());
    CHECK(tryWith(cannon, cannon + " \"laser\": { \"model\": \"projectiles/proj_bolt\" },")
              .find("doesn't fire projectiles") != std::string::npos);
    CHECK(
        tryWith(cannon, cannon + " \"zap\": { \"model\": \"projectiles/proj_bolt\" },").find("unknown weapon 'zap'") !=
        std::string::npos);
    CHECK(tryWith(drone, "\"drone\": { \"model\": \"objects/drone_turret\", \"scale\": 0 }")
              .find("scale must be positive") != std::string::npos);
    CHECK(tryWith("\"at\": -0.44,", "\"at\": -0.44, \"scale\": 0,").find("trail scale must be positive") !=
          std::string::npos);
    CHECK(tryWith("\"dir\": [0, -1, 0.35]", "\"dir\": [0, 0, 0]").find("exhaust dir must not be zero") !=
          std::string::npos);
    CHECK(tryWith("\"mount\": \"front\"", "\"mount\": \"nose\"").find("unknown mount 'nose'") != std::string::npos);
    CHECK(tryWith("\"mount\": \"front\"", "\"mount\": \"turret_top\"").find("must be on the hull") !=
          std::string::npos);
    std::filesystem::remove_all(root);
}

TEST_CASE("A tank is assembled from its loadout onto the right mounts")
{
    const TankVisuals& v = GetDefs().visuals;
    const ChassisVisual& heavy = v.chassis.at("heavy");
    Loadout l{"heavy", "cannon", "rockets", {"generator", "ammorack"}, "jamming"};
    const TankLook look = AssembleTank(v, l);
    REQUIRE(look.chassis == &heavy);
    CHECK(look.hideBarrel);
    REQUIRE(look.parts.size() == 5);

    const TankPart* main = PartOn(look, "main");
    REQUIRE(main);
    CHECK(main->model == v.weapons.at("cannon").model);
    CHECK(main->node == MountNode::BARREL);
    CHECK(glm::length(main->offset) < 1e-6f); // the main mount is the barrel pivot itself

    const TankPart* alt = PartOn(look, "alt");
    REQUIRE(alt);
    CHECK(alt->model == v.weapons.at("rockets").model);
    CHECK(alt->node == MountNode::TURRET);
    // Each part knows what it shows and its visual (jets find their nozzles there).
    CHECK(main->item == "cannon");
    CHECK(main->visual == &v.weapons.at("cannon"));
    CHECK(alt->item == "rockets");
    CHECK(glm::distance(alt->offset + heavy.turretPivot, heavy.points.at("alt")) < 1e-6f);
    CHECK(alt->scale == doctest::Approx(v.mounts.at("alt").scale));

    // Both passives want the deck first: the second takes its next choice.
    REQUIRE(PartOn(look, "deck"));
    CHECK(PartOn(look, "deck")->model == v.accessories.at("generator").model);
    REQUIRE(PartOn(look, "rear"));
    CHECK(PartOn(look, "rear")->model == v.accessories.at("ammorack").model);
    CHECK(PartOn(look, "deck")->offset == heavy.points.at("deck"));
    REQUIRE(PartOn(look, "turret_top"));
    CHECK(PartOn(look, "turret_top")->model == v.accessories.at("jamming").model);
    CHECK(PartOn(look, "turret_top")->node == MountNode::TURRET);

    // No room left: an accessory whose mounts are all taken isn't drawn; unknown ids are skipped.
    Loadout crowded{"heavy", "nonesuch", "", {"generator", "ammorack", "motors"}, ""};
    const TankLook packed = AssembleTank(v, crowded);
    CHECK_FALSE(packed.hideBarrel); // no main weapon part: the hull keeps its own barrel
    CHECK(packed.parts.size() == 2);
    CHECK_FALSE(AssembleTank(v, Loadout{"hover", "cannon", "", {}, ""}).chassis);

    // Kit space faces -Z; the tank faces +Z.
    const glm::vec3 ahead = heavy.ToTank(glm::vec3(0.0f, 0.0f, -1.0f));
    CHECK(ahead.z == doctest::Approx(heavy.scale));
    CHECK(ahead.x == doctest::Approx(0.0f).epsilon(1e-6));
}

TEST_CASE("A server's content manifest carries the tank kit")
{
    std::string error;
    const auto file = DataDir() / "maps" / "proving_ground.json";
    const auto compiled = CompileMapFile(file, &error);
    REQUIRE_MESSAGE(compiled, error);
    const std::vector<std::string> kit = GetDefs().visuals.ModelNames();
    const auto package =
        game::BuildContentPackage(*compiled, "proving_ground", ModelDirForMap(file), &error, kit, DataDir() / "models");
    REQUIRE_MESSAGE(package, error);
    CHECK(game::CheckManifest(package->manifest).empty());
    for (const std::string& name : kit)
    {
        CAPTURE(name);
        const auto it = std::find_if(package->manifest.begin(), package->manifest.end(),
                                     [&](const auto& e)
                                     {
                                         return e.kind == net::ManifestEntry::Kind::MODEL && e.name == name;
                                     });
        REQUIRE(it != package->manifest.end());
        std::ifstream in(ModelFile(DataDir() / "models", name), std::ios::binary);
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
        CHECK(it->size == bytes.size());
        CHECK(it->hash == HashBytes(bytes));
        CHECK(package->files[static_cast<std::size_t>(it - package->manifest.begin())] == bytes);
    }
    // Listed once even when the map places one of them too, and a missing one is an error.
    std::vector<std::string> twice = kit;
    twice.push_back(kit.front());
    const auto again = game::BuildContentPackage(*compiled, "proving_ground", ModelDirForMap(file), &error, twice,
                                                 DataDir() / "models");
    REQUIRE_MESSAGE(again, error);
    CHECK(again->manifest.size() == package->manifest.size());
    const std::vector<std::string> missing = {"tanks/no_such_tank"};
    CHECK_FALSE(game::BuildContentPackage(*compiled, "proving_ground", ModelDirForMap(file), &error, missing,
                                          DataDir() / "models"));
    CHECK(error.find("no_such_tank") != std::string::npos);
}

TEST_CASE("Map materials come from defs/materials.json, and the shipped maps name only listed ones")
{
    const MapMaterials& m = GetDefs().materials;
    for (const char* needed : {"ground", "target", "wall", "box", "crate", "metal", "hazard"})
    {
        CHECK_MESSAGE(m.materials.contains(needed), needed);
    }
    CHECK(&m.Find("no such material") == &m.Find(m.fallback));
    CHECK(m.Find("wall").Textured());
    CHECK(m.Find("crate").faceMapped);

    // Every texture they name is a PNG that decodes, square and a power of two in size (it tiles and mipmaps).
    for (const auto& [name, def] : m.materials)
    {
        for (const std::string* texture : {&def.albedo, &def.normal, &def.roughnessMap, &def.metallicMap})
        {
            if (texture->empty())
            {
                continue;
            }
            INFO(name, ": ", *texture);
            std::ifstream in(DataDir() / "textures" / (*texture + ".png"), std::ios::binary);
            const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
            render::ImageData image;
            std::string why;
            REQUIRE_MESSAGE(render::DecodePng(bytes.data(), bytes.size(), image, &why), why);
            CHECK(image.width == image.height);
            CHECK((image.width & (image.width - 1)) == 0);
        }
    }

    // What the editor saves reads back the same.
    {
        std::string current;
        const MapMaterials again =
            ParseMapMaterials(Json::parse(WriteMapMaterials(m), nullptr, true, true), DataDir(), current);
        CHECK(again.fallback == m.fallback);
        REQUIRE(again.materials.size() == m.materials.size());
        for (const auto& [name, a] : m.materials)
        {
            INFO(name);
            REQUIRE(again.materials.contains(name));
            const MapMaterialDef& b = again.materials.at(name);
            CHECK(a.color == b.color);
            CHECK(a.metallic == b.metallic);
            CHECK(a.roughness == b.roughness);
            CHECK(a.albedo == b.albedo);
            CHECK(a.normal == b.normal);
            CHECK(a.roughnessMap == b.roughnessMap);
            CHECK(a.metallicMap == b.metallicMap);
            CHECK(a.faceMapped == b.faceMapped);
            if (!a.faceMapped && a.Textured())
            {
                CHECK(a.tile == b.tile);
            }
            if (!a.Textured())
            {
                CHECK(a.grid == b.grid);
            }
        }
    }

    // Every shape in the shipped maps and prefabs names a listed material.
    for (const char* folder : {"maps", "prefabs"})
    {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(DataDir() / folder))
        {
            if (entry.path().extension() != ".json")
            {
                continue;
            }
            std::string error;
            const auto json = LoadJsonFile(entry.path(), &error);
            REQUIRE_MESSAGE(json, error);
            if (!json->contains("entities"))
            {
                continue;
            }
            for (const Json& e : json->at("entities"))
            {
                if (e.contains("shape") && e["shape"].contains("material"))
                {
                    const std::string material = e["shape"]["material"].get<std::string>();
                    INFO(entry.path().filename().string(), ": ", material);
                    CHECK(m.materials.contains(material));
                }
            }
        }
    }

    // Textures, tiled or across each face; and what is refused.
    const auto dir = std::filesystem::temp_directory_path() / "tg_materials_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "textures");
    {
        std::ofstream(dir / "textures" / "brick.png", std::ios::binary) << "not read here";
    }
    const auto parse = [&](const char* text)
    {
        std::string current;
        return ParseMapMaterials(Json::parse(text), dir, current);
    };
    const MapMaterials ok = parse(R"({"fallback": "box", "materials": {
        "ground": {"color": [0.5, 0.5, 0.5], "grid": 4},
        "target": {},
        "box":    {"textures": {"albedo": "brick", "tile": 3}, "roughness": 0.5},
        "crate":  {"textures": {"albedo": "brick", "normal": "brick", "mapping": "face"}}}})");
    CHECK(ok.Find("box").Textured());
    CHECK_FALSE(ok.Find("box").faceMapped);
    CHECK(ok.Find("box").tile == doctest::Approx(3.0f));
    CHECK(ok.Find("box").roughness == doctest::Approx(0.5f));
    CHECK(ok.Find("crate").faceMapped);
    CHECK(ok.Find("crate").normal == "brick");
    CHECK_FALSE(ok.Find("ground").Textured());
    CHECK(ok.Find("ground").color.x == doctest::Approx(0.5f));
    const auto refused = [&](const char* text, const char* why)
    {
        CAPTURE(text);
        std::string message;
        try
        {
            parse(text);
        }
        catch (const std::exception& e)
        {
            message = e.what();
        }
        CHECK_MESSAGE(message.find(why) != std::string::npos, message);
    };
    refused(R"({"fallback": "box", "materials": {"box": {}, "target": {}}})", "no material 'ground'");
    refused(R"({"fallback": "box", "materials": {"ground": {}, "target": {}}})", "no material 'box'");
    refused(
        R"({"fallback": "box", "materials": {"ground": {}, "target": {}, "box": {"textures": {"albedo": "nope"}}}})",
        "no texture 'nope'");
    refused(
        R"({"fallback": "box", "materials": {"ground": {}, "target": {}, "box": {"textures": {"albedo": "brick", "mapping": "wrap"}}}})",
        "mapping must be tile or face");
    refused(R"({"fallback": "box", "materials": {"ground": {}, "target": {}, "box": {"color": [1, 0]}}})",
            "color must be");
    refused(R"({"fallback": "box", "materials": {"ground": {}, "target": {}, "box": {"roughness": 2}}})", "roughness");
    std::filesystem::remove_all(dir);
}
