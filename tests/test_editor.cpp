// The editor's document, undo and redo, scene picking, inspector fields and camera.

#include "core/Paths.h"
#include "edit/Camera.h"
#include "edit/EntityFields.h"
#include "edit/MapDocument.h"
#include "edit/Scene.h"
#include "sim/Map.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>

using namespace tg;
using namespace tg::edit;

namespace
{

std::filesystem::path DataDir()
{
    const auto dir = FindDataDir();
    REQUIRE(dir.has_value());
    return *dir;
}

std::string ReadFile(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

MapDocument TwoBoxes()
{
    auto doc = MapDocument::FromText(R"({
  "format": 2,
  "header": { "name": "Test" },
  "size": [100, 100],
  "entities": [
    { "id": "00000000-0000-4000-8000-000000000001", "name": "a",
      "transform": { "position": [10, 0, 0], "yaw": 0 },
      "shape": { "type": "box", "size": [4, 2, 4], "material": "wall" }, "x-note": "kept" },
    { "id": "00000000-0000-4000-8000-000000000002", "name": "b",
      "transform": { "position": [-10, 0, 0], "yaw": 0 },
      "shape": { "type": "box", "size": [4, 6, 4] } }
  ]
})",
                                     nullptr);
    REQUIRE(doc.has_value());
    return std::move(*doc);
}

bool Build(Scene& scene, const MapDocument& doc, std::string* error = nullptr)
{
    const auto dir = DataDir();
    return scene.Build(doc.GetJson(), sim::PrefabFolder(dir / "prefabs"), sim::ModelFolder(dir / "models"), error);
}

} // namespace

TEST_CASE("Editor: every map and prefab saves back byte for byte")
{
    const auto dir = DataDir();
    int files = 0;
    for (const char* folder : {"maps", "prefabs"})
    {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(dir / folder))
        {
            if (entry.path().extension() != ".json")
            {
                continue;
            }
            CAPTURE(entry.path().string());
            std::string error;
            const auto doc = MapDocument::Load(entry.path(), &error);
            REQUIRE_MESSAGE(doc.has_value(), error);
            CHECK(doc->Text() == ReadFile(entry.path()));
            CHECK_FALSE(doc->Dirty());
            ++files;
        }
    }
    CHECK(files >= 5);
}

TEST_CASE("Editor: saving keeps the file's line endings, unknown fields and key order")
{
    auto lf = MapDocument::FromText("{\n  \"b\": 1,\n  \"a\": {\"z\": 2, \"y\": 3}\n}\n", nullptr);
    REQUIRE(lf);
    CHECK(lf->Text() == "{\n  \"b\": 1,\n  \"a\": {\n    \"z\": 2,\n    \"y\": 3\n  }\n}\n");
    auto crlf = MapDocument::FromText("{\r\n  \"b\": 1\r\n}\r\n", nullptr);
    REQUIRE(crlf);
    CHECK(crlf->Text() == "{\r\n  \"b\": 1\r\n}\r\n");
    CHECK_FALSE(MapDocument::FromText("[1, 2]", nullptr).has_value());
    std::string error;
    CHECK_FALSE(MapDocument::FromText("{ nope", &error).has_value());
    CHECK_FALSE(error.empty());

    MapDocument doc = TwoBoxes();
    REQUIRE(doc.Set("move", DocPointer("/entities/0/transform/position/0"), 12));
    CHECK(doc.GetJson()["entities"][0]["x-note"] == "kept");
    CHECK(doc.Text().find("\"x-note\": \"kept\"") != std::string::npos);
}

TEST_CASE("Editor: undo and redo restore the document exactly")
{
    MapDocument doc = TwoBoxes();
    const std::string original = doc.Text();
    CHECK_FALSE(doc.CanUndo());
    CHECK_FALSE(doc.Dirty());

    REQUIRE(doc.Set("rename", DocPointer("/entities/0/name"), "first"));
    const std::string renamed = doc.Text();
    CHECK(doc.Dirty());
    REQUIRE(doc.Insert("add", DocPointer("/entities/-"), DocJson{{"id", "x"}}));
    CHECK(doc.EntityCount() == 3);
    REQUIRE(doc.Remove("delete", MapDocument::EntityPath(1)));
    CHECK(doc.EntityCount() == 2);
    REQUIRE(doc.Set("new key", DocPointer("/entities/0/spawn"), DocJson{{"team", 1}}));
    const std::string edited = doc.Text();
    CHECK(doc.UndoLabel() == "new key");

    REQUIRE(doc.Undo());
    REQUIRE(doc.Undo());
    REQUIRE(doc.Undo());
    CHECK(doc.Text() == renamed);
    REQUIRE(doc.Undo());
    CHECK(doc.Text() == original);
    CHECK_FALSE(doc.Dirty()); // back where it was loaded
    CHECK_FALSE(doc.Undo());

    while (doc.Redo())
    {
    }
    CHECK(doc.Text() == edited);
    CHECK(doc.Dirty());

    // A new edit after undoing drops what could have been redone.
    REQUIRE(doc.Undo());
    REQUIRE(doc.Set("other", DocPointer("/size/0"), 50));
    CHECK_FALSE(doc.CanRedo());
}

TEST_CASE("Editor: edits that change nothing or do not fit change nothing")
{
    MapDocument doc = TwoBoxes();
    const std::string original = doc.Text();
    const auto revision = doc.Revision();
    CHECK_FALSE(doc.Set("same", DocPointer("/entities/0/name"), "a")); // already so
    CHECK_FALSE(doc.Remove("missing", DocPointer("/entities/0/nothing")));
    CHECK_FALSE(doc.Insert("past the end", DocPointer("/entities/9"), 1));
    CHECK_FALSE(doc.Set("no parent", DocPointer("/nowhere/at/all"), 1));
    // A batch with one bad edit is undone whole.
    CHECK_FALSE(doc.Apply("batch", {DocEdit::Set(DocPointer("/entities/0/name"), "changed"),
                                    DocEdit::Remove(DocPointer("/entities/7"))}));
    CHECK(doc.Text() == original);
    CHECK(doc.Revision() == revision);
    CHECK_FALSE(doc.CanUndo());
}

TEST_CASE("Editor: saving marks the document clean, and undoing past it dirty")
{
    const auto file = std::filesystem::temp_directory_path() / "tankgame_editor_test.json";
    MapDocument doc = TwoBoxes();
    REQUIRE(doc.Set("rename", DocPointer("/entities/0/name"), "saved"));
    std::string error;
    REQUIRE_MESSAGE(doc.Save(file, &error), error);
    CHECK_FALSE(doc.Dirty());
    CHECK(doc.Path() == file);
    CHECK(ReadFile(file) == doc.Text());
    REQUIRE(doc.Undo());
    CHECK(doc.Dirty());
    REQUIRE(doc.Redo());
    CHECK_FALSE(doc.Dirty());
    const auto reloaded = MapDocument::Load(file, &error);
    REQUIRE(reloaded);
    CHECK(reloaded->Text() == doc.Text());
    std::filesystem::remove(file);
}

TEST_CASE("Editor: clicking a prefab's piece selects the instance")
{
    std::string error;
    const auto doc = MapDocument::Load(DataDir() / "maps" / "twin_bases.json", &error);
    REQUIRE_MESSAGE(doc, error);
    Scene scene;
    REQUIRE_MESSAGE(Build(scene, *doc, &error), error);
    REQUIRE(scene.Sources().size() == scene.GetMap().entities.size());
    CHECK(scene.GetMap().entities.size() > doc->EntityCount()); // prefabs expanded

    const DocJson& list = doc->Entities();
    REQUIRE(list[11]["name"] == "red base");
    REQUIRE(list[12]["name"] == "blue base");
    // Straight down onto each base's back wall (6 m behind the instance, turned with it).
    const auto red = scene.Pick({-76, 50, 0}, {0, -1, 0});
    REQUIRE(red);
    CHECK(red->source == 11);
    CHECK(red->distance == doctest::Approx(47.0f).epsilon(0.01));
    const auto blue = scene.Pick({76, 50, 0}, {0, -1, 0});
    REQUIRE(blue);
    CHECK(blue->source == 12);
    CHECK_FALSE(scene.Pick({0, 50, 45}, {0, 1, 0})); // looking up at the sky

    const auto bounds = scene.GetBounds(11);
    REQUIRE(bounds);
    CHECK(bounds->min.x <= -76.9f);
    CHECK(bounds->max.y >= 3.0f);
}

TEST_CASE("Editor: picking finds the nearest volume, markers stand in for spawns")
{
    MapDocument doc = TwoBoxes();
    REQUIRE(doc.Insert("spawn", DocPointer("/entities/-"),
                       DocJson{{"id", "00000000-0000-4000-8000-000000000003"},
                               {"transform", {{"position", {0, 0, 20}}, {"yaw", 0}}},
                               {"spawn", {{"team", 0}}}}));
    Scene scene;
    std::string error;
    REQUIRE_MESSAGE(Build(scene, doc, &error), error);
    // Along +X through both boxes: b (at x = -10) first.
    const auto hit = scene.Pick({-50, 1, 0}, {1, 0, 0});
    REQUIRE(hit);
    CHECK(hit->source == 1);
    CHECK(hit->distance == doctest::Approx(38.0f));
    // From inside a, a is skipped.
    const auto inside = scene.Pick({10, 1, 0}, {-1, 0, 0});
    REQUIRE(inside);
    CHECK(inside->source == 1);
    const auto spawn = scene.Pick({0, 20, 20}, {0, -1, 0});
    REQUIRE(spawn);
    CHECK(spawn->source == 2);
    CHECK(scene.Volumes().back().marker);

    // A document that stops loading leaves the scene invalid (the editor keeps its last one).
    REQUIRE(doc.Set("break", DocPointer("/entities/0/shape/type"), "blob"));
    Scene broken;
    CHECK_FALSE(Build(broken, doc, &error));
    CHECK_FALSE(broken.Valid());
}

TEST_CASE("Editor: inspector fields")
{
    MapDocument doc = TwoBoxes();
    EntityInfo info = DescribeEntity(doc.Entities()[0]);
    CHECK(info.name == "a");
    CHECK(info.summary == "box (wall), x-note");
    CHECK(FieldText(info, Field::X) == "10");
    CHECK(info.components == std::vector<std::string>{"shape", "x-note"});

    std::string error;
    auto edits = FieldEdits(doc, 0, Field::Y, " 2.5 ", &error);
    REQUIRE(edits);
    REQUIRE(doc.Apply("y", *edits));
    CHECK(doc.GetJson()["entities"][0]["transform"]["position"].dump() == "[10,2.5,0]");
    edits = FieldEdits(doc, 0, Field::X, "-3", &error);
    REQUIRE(edits);
    REQUIRE(doc.Apply("x", *edits));
    CHECK(doc.GetJson()["entities"][0]["transform"]["position"].dump() == "[-3,2.5,0]"); // whole numbers stay integers
    edits = FieldEdits(doc, 0, Field::YAW, "90", &error);
    REQUIRE(edits);
    REQUIRE(doc.Apply("yaw", *edits));
    CHECK(doc.GetJson()["entities"][0]["transform"]["yaw"] == 90);

    CHECK(FieldEdits(doc, 0, Field::X, "-3.0", &error)->empty()); // what it has
    CHECK_FALSE(FieldEdits(doc, 0, Field::Z, "abc", &error));
    CHECK(error.find("not a number") != std::string::npos);
    CHECK_FALSE(FieldEdits(doc, 0, Field::Z, "inf", &error));
    CHECK_FALSE(FieldEdits(doc, 0, Field::Z, "1e999", &error));
    CHECK_FALSE(FieldEdits(doc, 5, Field::Z, "1", &error));

    edits = FieldEdits(doc, 0, Field::NAME, "", &error); // clearing a name removes the key
    REQUIRE(edits);
    REQUIRE(doc.Apply("unname", *edits));
    CHECK_FALSE(doc.GetJson()["entities"][0].contains("name"));

    // An entity with no transform gets one.
    REQUIRE(doc.Insert("bare", DocPointer("/entities/-"), DocJson{{"id", "bare"}}));
    edits = FieldEdits(doc, 2, Field::Z, "4", &error);
    REQUIRE(edits);
    REQUIRE(doc.Apply("z", *edits));
    CHECK(doc.GetJson()["entities"][2]["transform"].dump() == R"({"position":[0,0,4],"yaw":0})");

    CHECK(FormatNumber(-0.0) == "0");
    CHECK(FormatNumber(0.1) == "0.1");
    CHECK(NumberJson(3.0).is_number_integer());
    CHECK(NumberJson(3.25).is_number_float());
}

TEST_CASE("Editor: summaries say what an entity is")
{
    CHECK(DescribeEntity(DocJson{{"prefab", {{"name", "a/b"}}}}).summary == "prefab a/b");
    CHECK(DescribeEntity(DocJson{{"spawn", {{"team", 1}}}}).summary == "spawn team 1");
    CHECK(DescribeEntity(DocJson{{"pickup", {{"type", "ammo"}}}}).summary == "ammo pickup");
    CHECK(DescribeEntity(DocJson{{"shape", {{"type", "ramp"}}}, {"mover", DocJson::object()}}).summary ==
          "ramp, mover");
    CHECK(DescribeEntity(DocJson{{"id", "x"}}).summary == "empty");
}

TEST_CASE("Editor: the camera's rays and framing")
{
    OrbitCamera camera;
    camera.target = {5, 0, -3};
    const glm::vec2 viewport{1600, 900};
    const Ray centre = camera.GetRay(viewport * 0.5f, viewport);
    CHECK(glm::dot(centre.dir, camera.Forward()) == doctest::Approx(1.0f).epsilon(1e-4));
    // The ray through the centre passes through the target.
    const glm::vec3 toTarget = camera.target - centre.origin;
    CHECK(glm::length(glm::cross(toTarget, centre.dir)) / glm::length(toTarget) == doctest::Approx(0.0f).epsilon(1e-3));
    // The left edge's ray points left of forward.
    const Ray left = camera.GetRay({0, 450}, viewport);
    CHECK(glm::dot(left.dir, camera.Right()) < 0.0f);

    camera.Frame({-10, 0, -10}, {10, 4, 10});
    CHECK(camera.target.x == doctest::Approx(0.0f));
    CHECK(camera.target.y == doctest::Approx(2.0f));
    CHECK(camera.distance > 14.0f);

    const float before = camera.distance;
    camera.Zoom(1.0f);
    CHECK(camera.distance < before);
    camera.Zoom(-1000.0f);
    CHECK(camera.distance == OrbitCamera::MAX_DISTANCE);
    camera.Orbit({0, 100000});
    CHECK(camera.pitch < 1.56f);
}

TEST_CASE("Editor: the loader names each entity's source")
{
    std::string error;
    const auto json = LoadJsonFile(DataDir() / "maps" / "twin_bases.json", &error);
    REQUIRE(json);
    std::vector<std::size_t> sources;
    const auto dir = DataDir();
    const auto map =
        sim::ParseMap(*json, sim::PrefabFolder(dir / "prefabs"), sim::ModelFolder(dir / "models"), &sources, &error);
    REQUIRE_MESSAGE(map, error);
    REQUIRE(sources.size() == map->entities.size());
    CHECK(std::is_sorted(sources.begin(), sources.end()));
    CHECK(sources.back() == (*json)["entities"].size() - 1);
    // The red base's pieces are named after it.
    for (std::size_t i = 0; i < sources.size(); ++i)
    {
        if (sources[i] == 11)
        {
            CHECK(map->entities[i].name.rfind("red base/", 0) == 0);
        }
    }
}
