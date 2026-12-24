// Tank visuals (defs/visuals.json): every chassis, weapon and accessory has a
// look whose models load; each hull's sidecar has every mount point; a tank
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

const Defs& defs()
{
    static const Defs d = [] {
        std::string error;
        auto loaded = loadDefs(dataDir(), &error);
        REQUIRE_MESSAGE(loaded, error);
        return std::move(*loaded);
    }();
    return d;
}

const TankPart* partOn(const TankLook& look, const std::string& mount)
{
    const auto it = std::find_if(look.parts.begin(), look.parts.end(), [&](const TankPart& p) { return p.mount == mount; });
    return it != look.parts.end() ? &*it : nullptr;
}

} // namespace

TEST_CASE("Every chassis, weapon and accessory has a visual, and its models load")
{
    const TankVisuals& v = defs().visuals;
    for (const auto& [id, c] : defs().chassis) {
        CAPTURE(id);
        REQUIRE(v.chassis.contains(id));
        CHECK(c.model == "models/" + v.chassis.at(id).hull + ".glb");
    }
    for (const auto& [id, w] : defs().weapons)
        CHECK_MESSAGE(v.weapons.contains(id), "weapon " << id);
    for (const auto& [id, a] : defs().accessories)
        CHECK_MESSAGE(v.accessories.contains(id), "accessory " << id);

    // Every model the visuals name reads cleanly; hulls have a turret and a barrel to articulate.
    std::set<std::string> hulls;
    for (const auto& [id, c] : v.chassis)
        hulls.insert(c.hull);
    for (const std::string& name : v.modelNames()) {
        CAPTURE(name);
        std::string error;
        const auto model = render::readModel(modelFile(dataDir() / "models", name), &error);
        REQUIRE_MESSAGE(model, error);
        CHECK(model->warnings.empty());
        if (hulls.contains(name)) {
            const auto has = [&](const char* node) {
                return std::any_of(model->nodes.begin(), model->nodes.end(),
                                   [&](const render::NodeData& n) { return n.name == node; });
            };
            CHECK(has("turret"));
            CHECK(has("barrel"));
        }
    }

    // Each hull's sidecar has every mount point, and its turret point is the chassis's pivot.
    for (const auto& [id, c] : v.chassis) {
        CAPTURE(id);
        std::string error;
        const auto setup = loadModelSetup(modelFile(dataDir() / "models", c.hull), &error);
        REQUIRE_MESSAGE(setup, error);
        for (const auto& [mount, def] : v.mounts)
            CHECK_MESSAGE(setup->findPoint(mount), "no point " << mount);
        REQUIRE(setup->findPoint("turret"));
        const glm::vec3 pivot = c.toTank(setup->findPoint("turret")->position);
        CHECK(glm::distance(pivot, defs().chassis.at(id).turretPivot) < 1e-5f);
        CHECK(glm::distance(c.toKit(pivot), setup->findPoint("turret")->position) < 1e-5f);
        // Every shipped build places every accessory it carries.
        const TankLook look = assembleTank(v, defs().defaultLoadout(id));
        CHECK(look.parts.size() == 1 + !defs().defaultLoadout(id).alt.empty() +
                                       defs().defaultLoadout(id).passives.size() +
                                       !defs().defaultLoadout(id).active.empty());
    }
    for (const auto& [id, preset] : defs().presets) {
        CAPTURE(id);
        const Loadout& l = preset.loadout;
        const TankLook look = assembleTank(v, l);
        CHECK(look.parts.size() == 1 + !l.alt.empty() + l.passives.size() + !l.active.empty());
    }
}

TEST_CASE("A tank is assembled from its loadout onto the right mounts")
{
    const TankVisuals& v = defs().visuals;
    const ChassisVisual& heavy = v.chassis.at("heavy");
    Loadout l{"heavy", "cannon", "rockets", {"generator", "ammorack"}, "jamming"};
    const TankLook look = assembleTank(v, l);
    REQUIRE(look.chassis == &heavy);
    CHECK(look.hideBarrel);
    REQUIRE(look.parts.size() == 5);

    const TankPart* main = partOn(look, "main");
    REQUIRE(main);
    CHECK(main->model == v.weapons.at("cannon").model);
    CHECK(main->node == MountNode::Barrel);
    CHECK(glm::length(main->offset) < 1e-6f); // the main mount is the barrel pivot itself

    const TankPart* alt = partOn(look, "alt");
    REQUIRE(alt);
    CHECK(alt->model == v.weapons.at("rockets").model);
    CHECK(alt->node == MountNode::Turret);
    CHECK(glm::distance(alt->offset + heavy.turretPivot, heavy.points.at("alt")) < 1e-6f);
    CHECK(alt->scale == doctest::Approx(v.mounts.at("alt").scale));

    // Both passives want the deck first: the second takes its next choice.
    REQUIRE(partOn(look, "deck"));
    CHECK(partOn(look, "deck")->model == v.accessories.at("generator").model);
    REQUIRE(partOn(look, "rear"));
    CHECK(partOn(look, "rear")->model == v.accessories.at("ammorack").model);
    CHECK(partOn(look, "deck")->offset == heavy.points.at("deck"));
    REQUIRE(partOn(look, "turret_top"));
    CHECK(partOn(look, "turret_top")->model == v.accessories.at("jamming").model);
    CHECK(partOn(look, "turret_top")->node == MountNode::Turret);

    // No room left: an accessory whose mounts are all taken isn't drawn; unknown ids are skipped.
    Loadout crowded{"heavy", "nonesuch", "", {"generator", "ammorack", "motors"}, ""};
    const TankLook packed = assembleTank(v, crowded);
    CHECK_FALSE(packed.hideBarrel); // no main weapon part: the hull keeps its own barrel
    CHECK(packed.parts.size() == 2);
    CHECK_FALSE(assembleTank(v, Loadout{"hover", "cannon", "", {}, ""}).chassis);

    // Kit space faces -Z; the tank faces +Z.
    const glm::vec3 ahead = heavy.toTank(glm::vec3(0.0f, 0.0f, -1.0f));
    CHECK(ahead.z == doctest::Approx(heavy.scale));
    CHECK(ahead.x == doctest::Approx(0.0f).epsilon(1e-6));
}

TEST_CASE("A server's content manifest carries the tank kit")
{
    std::string error;
    const auto file = dataDir() / "maps" / "proving_ground.json";
    const auto compiled = compileMapFile(file, &error);
    REQUIRE_MESSAGE(compiled, error);
    const std::vector<std::string> kit = defs().visuals.modelNames();
    const auto package =
        game::buildContentPackage(*compiled, "proving_ground", modelDirForMap(file), &error, kit, dataDir() / "models");
    REQUIRE_MESSAGE(package, error);
    CHECK(game::checkManifest(package->manifest).empty());
    for (const std::string& name : kit) {
        CAPTURE(name);
        const auto it = std::find_if(package->manifest.begin(), package->manifest.end(), [&](const auto& e) {
            return e.kind == net::ManifestEntry::Kind::Model && e.name == name;
        });
        REQUIRE(it != package->manifest.end());
        std::ifstream in(modelFile(dataDir() / "models", name), std::ios::binary);
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
        CHECK(it->size == bytes.size());
        CHECK(it->hash == hashBytes(bytes));
        CHECK(package->files[static_cast<std::size_t>(it - package->manifest.begin())] == bytes);
    }
    // Listed once even when the map places one of them too, and a missing one is an error.
    std::vector<std::string> twice = kit;
    twice.push_back(kit.front());
    const auto again =
        game::buildContentPackage(*compiled, "proving_ground", modelDirForMap(file), &error, twice, dataDir() / "models");
    REQUIRE_MESSAGE(again, error);
    CHECK(again->manifest.size() == package->manifest.size());
    const std::vector<std::string> missing = {"tanks/no_such_tank"};
    CHECK_FALSE(game::buildContentPackage(*compiled, "proving_ground", modelDirForMap(file), &error, missing,
                                          dataDir() / "models"));
    CHECK(error.find("no_such_tank") != std::string::npos);
}
