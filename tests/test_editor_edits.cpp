// The component schema against the map loader, and the editor's edit operations.

#include "core/Paths.h"
#include "edit/EntityFields.h"
#include "edit/MapEdits.h"
#include "sim/Map.h"
#include "sim/MapSchema.h"

#include <doctest/doctest.h>

#include <cmath>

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

// Loads one entity in an otherwise empty map, the way the game would.
bool Loads(const Json& entity, std::string* error = nullptr)
{
    Json map = {{"format", 2}, {"size", {200, 200}}, {"entities", Json::array({entity})}};
    const auto dir = DataDir();
    std::string why;
    const bool ok =
        sim::ParseMap(map, sim::PrefabFolder(dir / "prefabs"), sim::ModelFolder(dir / "models"), &why).has_value();
    if (error)
    {
        *error = why;
    }
    return ok;
}

// An entity carrying a component (and what it needs), every field at its default.
Json WithComponent(const sim::ComponentSpec& c)
{
    Json e = {{"id", "00000000-0000-4000-8000-0000000000aa"}, {"transform", {{"position", {0, 0, 0}}, {"yaw", 0}}}};
    if (!c.needs.empty())
    {
        e[c.needs.front()] = sim::DefaultComponent(*sim::FindComponent(c.needs.front()));
    }
    e[c.key] = sim::DefaultComponent(c);
    return e;
}

MapDocument DocWith(const std::string& entities)
{
    auto doc = MapDocument::FromText(R"({ "format": 2, "size": [100, 100], "entities": )" + entities + "}", nullptr);
    REQUIRE(doc);
    return std::move(*doc);
}

const char* const ID1 = "00000000-0000-4000-8000-000000000001";
const char* const ID2 = "00000000-0000-4000-8000-000000000002";
const char* const ID3 = "00000000-0000-4000-8000-000000000003";

} // namespace

TEST_CASE("Schema: every component's defaults load")
{
    for (const sim::ComponentSpec& c : sim::ComponentSchema())
    {
        CAPTURE(c.key);
        std::string error;
        CHECK_MESSAGE(Loads(WithComponent(c), &error), error);
    }
}

TEST_CASE("Schema: the limits are the loader's limits")
{
    int checked = 0;
    for (const sim::ComponentSpec& c : sim::ComponentSchema())
    {
        for (const sim::FieldSpec& f : c.fields)
        {
            const bool vector = f.type == sim::FieldType::VEC3;
            if (f.type != sim::FieldType::NUMBER && f.type != sim::FieldType::INTEGER && !vector)
            {
                continue;
            }
            Json e = WithComponent(c);
            if (!sim::FieldApplies(f, e[c.key]))
            {
                // A cylinder's fields: switch the shape to a cylinder first.
                e[c.key] = {{"type", "cylinder"}, {"radius", 2}, {"height", 2}};
            }
            const auto with = [&](double v)
            {
                Json copy = e;
                copy[c.key][f.key] = vector ? Json::array({v, v, v}) : Json(v);
                return copy;
            };
            CAPTURE(c.key);
            CAPTURE(f.key);
            if (std::isfinite(f.min))
            {
                if (!f.minExclusive)
                {
                    CHECK(Loads(with(f.min)));
                }
                CHECK_FALSE(Loads(with(f.minExclusive ? f.min : f.min - 1.0)));
                ++checked;
            }
            if (std::isfinite(f.max))
            {
                CHECK(Loads(with(f.max)));
                CHECK_FALSE(Loads(with(f.max + std::max(1.0, f.max * 0.01))));
                ++checked;
            }
            // And the schema's own check agrees.
            if (std::isfinite(f.min) && !f.minExclusive)
            {
                CHECK(sim::CheckValue(f, vector ? Json::array({f.min, f.min, f.min}) : Json(f.min)).empty());
            }
            if (std::isfinite(f.max))
            {
                CHECK_FALSE(sim::CheckValue(f, Json(f.max * 2 + 1)).empty());
            }
        }
    }
    CHECK(checked >= 15);
}

TEST_CASE("Schema: choices, required fields and what can't go together")
{
    for (const sim::ComponentSpec& c : sim::ComponentSchema())
    {
        CAPTURE(c.key);
        for (const sim::FieldSpec& f : c.fields)
        {
            CAPTURE(f.key);
            if (f.type == sim::FieldType::CHOICE)
            {
                for (const std::string& value : f.choices)
                {
                    Json e = WithComponent(c);
                    e[c.key][f.key] = value;
                    for (const sim::FieldSpec& g : c.fields) // the fields that value brings
                    {
                        if (sim::FieldApplies(g, e[c.key]) && !e[c.key].contains(g.key))
                        {
                            e[c.key][g.key] = g.fallback;
                        }
                    }
                    if (!(c.key == "shape" && value != "box" && e.contains("target")))
                    {
                        CHECK(Loads(e));
                    }
                }
                Json e = WithComponent(c);
                e[c.key][f.key] = "no-such-choice";
                CHECK_FALSE(Loads(e));
            }
            if (f.required)
            {
                Json e = WithComponent(c);
                if (sim::FieldApplies(f, e[c.key]))
                {
                    e[c.key].erase(f.key);
                    CHECK_FALSE(Loads(e));
                }
            }
        }
        for (const std::string& other : c.excludes)
        {
            CAPTURE(other);
            Json e = WithComponent(c);
            const sim::ComponentSpec* o = sim::FindComponent(other);
            REQUIRE(o);
            for (const std::string& n : o->needs)
            {
                if (!e.contains(n))
                {
                    e[n] = sim::DefaultComponent(*sim::FindComponent(n));
                }
            }
            e[other] = sim::DefaultComponent(*o);
            if (!o->needs.empty() && !e.contains(o->needs.front()))
            {
                e[o->needs.front()] = sim::DefaultComponent(*sim::FindComponent(o->needs.front()));
            }
            CHECK_FALSE(Loads(e));
        }
        if (!c.needs.empty())
        {
            Json e = WithComponent(c);
            for (const std::string& n : c.needs)
            {
                e.erase(n);
            }
            CHECK_FALSE(Loads(e)); // alone, it doesn't load
        }
    }
}

TEST_CASE("Editor edits: new entities load and get unique names")
{
    MapDocument doc = DocWith("[]");
    for (const std::string& kind : NEW_ENTITY_KINDS)
    {
        CAPTURE(kind);
        const auto e = NewEntity(doc, kind, {1.5f, 0, -2});
        REQUIRE(e);
        CHECK(Loads(Json::parse(e->dump())));
        REQUIRE(doc.Apply("add", AddEntities({*e})));
    }
    CHECK_FALSE(NewEntity(doc, "spaceship", {}).has_value());
    REQUIRE(doc.Apply("add", AddEntities({*NewEntity(doc, "box", {})})));
    CHECK(doc.Entities().back()["name"] == "box 2");
    const DocJson model = NewModelEntity(doc, "props/crate", {0, 0, 0});
    CHECK(model["name"] == "crate");
    CHECK(Loads(Json::parse(model.dump())));
    const DocJson prefab = NewPrefabEntity(doc, "twin_bases/base", {0, 0, 0});
    CHECK(Loads(Json::parse(prefab.dump())));
    CHECK(doc.Entities()[0]["transform"]["position"].dump() == "[1.5,0,-2]");
}

TEST_CASE("Editor edits: deleting forgets the deleted movers in triggers")
{
    MapDocument doc = DocWith(std::string(R"([
      { "id": ")") + ID1 + R"(", "name": "door", "shape": { "size": [4, 4, 1] },
        "mover": { "mode": "triggered", "path": [ { "time": 0 }, { "time": 1, "position": [0, 4, 0] } ] } },
      { "id": ")" + ID2 + R"(", "name": "pad", "trigger": { "size": [4, 2, 4], "movers": [ ")" +
                              ID1 + R"(" ] } },
      { "id": ")" + ID3 + R"(", "name": "crate", "shape": { "size": [1, 1, 1] } } ])");
    std::string error;
    auto edits = DeleteEntities(doc, {0, 2}, &error);
    REQUIRE(edits);
    REQUIRE(doc.Apply("delete", *edits));
    REQUIRE(doc.EntityCount() == 1);
    CHECK(doc.Entities()[0]["name"] == "pad");
    CHECK(doc.Entities()[0]["trigger"]["movers"].empty());
    REQUIRE(doc.Undo());
    CHECK(doc.EntityCount() == 3);
    CHECK(doc.Entities()[1]["trigger"]["movers"].size() == 1);
    CHECK_FALSE(DeleteEntities(doc, {}, &error));
    CHECK_FALSE(DeleteEntities(doc, {9}, &error));
}

TEST_CASE("Editor edits: duplicates get new ids, numbered names, and their own movers")
{
    MapDocument doc = DocWith(std::string(R"([
      { "id": ")") + ID1 + R"(", "name": "door", "transform": { "position": [10, 0, 0], "yaw": 90 },
        "shape": { "size": [4, 4, 1] },
        "mover": { "mode": "triggered", "path": [ { "time": 0 }, { "time": 1, "position": [0, 4, 0] } ] } },
      { "id": ")" + ID2 + R"(", "name": "pad", "trigger": { "size": [4, 2, 4], "movers": [ ")" +
                              ID1 + R"(" ] } } ])");
    std::string error;
    std::vector<std::string> ids;
    auto edits = DuplicateEntities(doc, {0, 1}, {2, 0, 2}, &ids, &error);
    REQUIRE(edits);
    REQUIRE(doc.Apply("duplicate", *edits));
    REQUIRE(doc.EntityCount() == 4);
    REQUIRE(ids.size() == 2);
    const DocJson& door2 = doc.Entities()[2];
    const DocJson& pad2 = doc.Entities()[3];
    CHECK(door2["id"] == ids[0]);
    CHECK(door2["name"] == "door 2");
    CHECK(door2["transform"]["position"].dump() == "[12,0,2]");
    CHECK(door2["transform"]["yaw"] == 90);
    CHECK(pad2["trigger"]["movers"][0] == ids[0]); // the copy starts the copied door
    CHECK(doc.Entities()[1]["trigger"]["movers"][0] == ID1);
    // The whole map still loads (ids unique, triggers name triggered movers).
    CHECK(Loads(Json::parse(door2.dump())));

    // Copying a copy counts on from the plain name.
    edits = DuplicateEntities(doc, {2}, {0, 0, 0}, &ids, &error);
    REQUIRE(edits);
    REQUIRE(doc.Apply("duplicate", *edits));
    CHECK(doc.Entities().back()["name"] == "door 3");
}

TEST_CASE("Editor edits: moving and turning")
{
    MapDocument doc = DocWith(std::string(R"([ { "id": ")") + ID1 +
                              R"(", "transform": { "position": [1, 0, 2], "yaw": 0 } }, { "id": ")" + ID2 + R"(" } ])");
    std::string error;
    auto edits = SetPlacements(doc, {{0, {1.1f, 0, 2}, 45.0f}, {1, {0.1f, 0.2f, 0.3f}, 0}}, &error);
    REQUIRE(edits);
    REQUIRE(doc.Apply("move", *edits));
    CHECK(doc.Entities()[0]["transform"]["position"].dump() == "[1.1,0,2]"); // tidy decimals
    CHECK(doc.Entities()[0]["transform"]["yaw"] == 45);
    CHECK(doc.Entities()[1]["transform"].dump() == R"({"position":[0.1,0.2,0.3],"yaw":0})");
    // Nothing changes: no edits.
    edits = SetPlacements(doc, {{0, {1.1f, 0, 2}, 45.0f}}, &error);
    REQUIRE(edits);
    CHECK(edits->empty());
    CHECK_FALSE(SetPlacements(doc, {{0, {1e6f, 0, 0}, 0}}, &error));
    CHECK_FALSE(SetPlacements(doc, {{0, {0, 0, 0}, 9000}}, &error));
}

TEST_CASE("Editor edits: a drag is one undo step")
{
    MapDocument doc =
        DocWith(std::string(R"([ { "id": ")") + ID1 + R"(", "transform": { "position": [0, 0, 0], "yaw": 0 } } ])");
    const std::string original = doc.Text();
    std::string error;
    for (int i = 1; i <= 5; ++i)
    {
        auto edits = SetPlacements(doc, {{0, {static_cast<float>(i), 0, 0}, 0}}, &error);
        REQUIRE(edits);
        REQUIRE(doc.Apply("move", *edits, 77));
    }
    CHECK(doc.Entities()[0]["transform"]["position"][0] == 5);
    REQUIRE(doc.Undo());
    CHECK(doc.Text() == original);
    CHECK_FALSE(doc.CanUndo());
    REQUIRE(doc.Redo());
    CHECK(doc.Entities()[0]["transform"]["position"][0] == 5);

    // A new token is a new step; cancelling takes it back.
    auto edits = SetPlacements(doc, {{0, {9, 0, 0}, 0}}, &error);
    REQUIRE(doc.Apply("move", *edits, 78));
    CHECK(doc.Cancel(78));
    CHECK(doc.Entities()[0]["transform"]["position"][0] == 5);
    CHECK_FALSE(doc.Cancel(78));
    REQUIRE(doc.Undo());
    CHECK(doc.Text() == original);
}

TEST_CASE("Editor edits: components")
{
    MapDocument doc = DocWith(std::string(R"([ { "id": ")") + ID1 + R"(", "transform": { "position": [0, 0, 0] } } ])");
    std::string error;
    auto addable = AddableComponents(doc, 0);
    CHECK(std::find(addable.begin(), addable.end(), "shape") != addable.end());
    CHECK(std::find(addable.begin(), addable.end(), "target") == addable.end()); // needs a shape
    CHECK(std::find(addable.begin(), addable.end(), "mover") == addable.end());

    REQUIRE(doc.Apply("shape", *AddComponent(doc, 0, "shape", &error)));
    REQUIRE(doc.Apply("target", *AddComponent(doc, 0, "target", &error)));
    addable = AddableComponents(doc, 0);
    CHECK(std::find(addable.begin(), addable.end(), "model") == addable.end());
    CHECK(std::find(addable.begin(), addable.end(), "mover") == addable.end());
    CHECK_FALSE(AddComponent(doc, 0, "model", &error));
    CHECK_FALSE(RemoveComponent(doc, 0, "shape", &error)); // the target needs it
    CHECK(error.find("Target") != std::string::npos);
    CHECK(Loads(Json::parse(doc.Entities()[0].dump())));

    // Fields are checked against the schema.
    CHECK_FALSE(SetComponentField(doc, 0, "target", "hp", DocJson(0), &error));
    CHECK(error.find("above 0") != std::string::npos);
    REQUIRE(doc.Apply("hp", *SetComponentField(doc, 0, "target", "hp", DocJson(250), &error)));
    CHECK_FALSE(SetComponentField(doc, 0, "shape", "type", DocJson("ramp"), &error)); // targets are boxes
    CHECK_FALSE(SetComponentField(doc, 0, "shape", "radius", DocJson(2), &error));    // a box has no radius

    REQUIRE(doc.Apply("untarget", *RemoveComponent(doc, 0, "target", &error)));
    // A box becomes a cylinder round its footprint, and back.
    REQUIRE(doc.Apply("size", *SetComponentField(doc, 0, "shape", "size", DocJson::array({6, 3, 2}), &error)));
    REQUIRE(doc.Apply("round", *SetComponentField(doc, 0, "shape", "type", DocJson("cylinder"), &error)));
    const DocJson& shape = doc.Entities()[0]["shape"];
    CHECK(shape["radius"] == 3);
    CHECK(shape["height"] == 3);
    CHECK_FALSE(shape.contains("size"));
    CHECK(Loads(Json::parse(doc.Entities()[0].dump())));
    REQUIRE(doc.Apply("square", *SetComponentField(doc, 0, "shape", "type", DocJson("box"), &error)));
    CHECK(doc.Entities()[0]["shape"]["size"].dump() == "[6,3,6]");

    // Text to values.
    const sim::FieldSpec& size = *sim::FindField(*sim::FindComponent("shape"), "size");
    const auto v = FieldValueFromText(size, DocJson::array({1, 2, 3}), 1, "7.5", &error);
    REQUIRE(v);
    CHECK(v->dump() == "[1,7.5,3]");
    CHECK_FALSE(FieldValueFromText(size, DocJson::array({1, 2, 3}), 1, "x", &error));
}

TEST_CASE("Editor edits: mover keys and trigger lists")
{
    MapDocument doc = DocWith(std::string(R"([
      { "id": ")") + ID1 + R"(", "name": "door", "shape": { "size": [4, 4, 1] },
        "mover": { "mode": "triggered", "path": [ { "time": 0 }, { "time": 1, "position": [0, 4, 0] } ] } },
      { "id": ")" + ID2 + R"(", "name": "pad", "trigger": { "size": [4, 2, 4] } } ])");
    std::string error;
    REQUIRE(doc.Apply("key", *AddMoverKey(doc, 0, &error)));
    const DocJson& path = doc.Entities()[0]["mover"]["path"];
    REQUIRE(path.size() == 3);
    CHECK(path[2]["time"] == 3);
    CHECK(path[2]["position"].dump() == "[0,4,0]");
    REQUIRE(doc.Apply("key", *SetMoverKey(doc, 0, 2, "x", "5", &error)));
    CHECK(doc.Entities()[0]["mover"]["path"][2]["position"].dump() == "[5,4,0]");
    CHECK_FALSE(SetMoverKey(doc, 0, 2, "time", "0.5", &error)); // before key 1
    CHECK_FALSE(SetMoverKey(doc, 0, 0, "x", "1", &error));      // the rest pose
    CHECK_FALSE(RemoveMoverKey(doc, 0, 0, &error));
    REQUIRE(doc.Apply("unkey", *RemoveMoverKey(doc, 0, 2, &error)));
    CHECK_FALSE(RemoveMoverKey(doc, 0, 1, &error)); // two keys at least

    const auto movers = TriggeredMovers(doc);
    REQUIRE(movers.size() == 1);
    CHECK(movers[0].second == "door");
    REQUIRE(doc.Apply("link", *AddTriggerMover(doc, 1, ID1, &error)));
    CHECK(doc.Entities()[1]["trigger"]["movers"][0] == ID1);
    CHECK(AddTriggerMover(doc, 1, ID1, &error)->empty()); // already there
    CHECK_FALSE(AddTriggerMover(doc, 1, ID2, &error));    // not a mover
    Json map = Json::parse(doc.Text());
    CHECK(sim::ParseMap(map, &error).has_value());
    REQUIRE(doc.Apply("unlink", *RemoveTriggerMover(doc, 1, ID1, &error)));
    CHECK(doc.Entities()[1]["trigger"]["movers"].empty());
}

TEST_CASE("Editor edits: the header, and prefab instances")
{
    MapDocument doc = DocWith(std::string(R"([ { "id": ")") + ID1 + R"(", "name": "base",
        "prefab": { "name": "twin_bases/base", "overrides": { "x": {} } } } ])");
    std::string error;
    REQUIRE(doc.Apply("name", *SetHeaderField(doc, "name", 0, "Harbour", &error)));
    CHECK(doc.GetJson()["header"]["name"] == "Harbour");
    REQUIRE(doc.Apply("size", *SetHeaderField(doc, "size", 1, "150", &error)));
    CHECK(doc.GetJson()["size"].dump() == "[100,150]");
    CHECK_FALSE(SetHeaderField(doc, "size", 0, "0", &error));
    CHECK_FALSE(SetHeaderField(doc, "colour", 0, "red", &error));

    CHECK(doc.Apply("clear", *ClearOverrides(doc, 0, &error)));
    CHECK_FALSE(doc.Entities()[0]["prefab"].contains("overrides"));
    CHECK_FALSE(ClearOverrides(doc, 0, &error));
    CHECK_FALSE(SetPrefabName(doc, 0, "../escape", &error));
    REQUIRE(doc.Apply("prefab", *SetPrefabName(doc, 0, "gatehouse/base", &error)));
    CHECK(doc.Entities()[0]["prefab"]["name"] == "gatehouse/base");
}

TEST_CASE("Editor edits: a prefab made from a selection loads as the same pieces")
{
    MapDocument doc = DocWith(std::string(R"([
      { "id": ")") + ID1 + R"(", "name": "left", "transform": { "position": [8, 0, 10], "yaw": 0 },
        "shape": { "size": [2, 3, 2] } },
      { "id": ")" + ID2 + R"(", "name": "right", "transform": { "position": [12, 0, 10], "yaw": 30 },
        "shape": { "size": [2, 3, 2] } },
      { "id": ")" + ID3 + R"(", "name": "elsewhere", "shape": { "size": [1, 1, 1] } } ])");
    std::string error;
    const auto made = MakePrefab(doc, {0, 1}, "test/pair", {10, 0, 10}, &error);
    REQUIRE_MESSAGE(made, error);
    CHECK(made->prefab["entities"].size() == 2);
    CHECK(made->prefab["entities"][0]["transform"]["position"].dump() == "[-2,0,0]");
    CHECK(made->prefab["name"] == "pair");
    REQUIRE(doc.Apply("make prefab", made->edits));
    REQUIRE(doc.EntityCount() == 2);
    CHECK(doc.Entities()[0]["prefab"]["name"] == "test/pair");
    CHECK(doc.Entities()[0]["id"] == made->instanceId);

    // Loaded with the new prefab, the pieces are where they were.
    const Json prefab = Json::parse(made->prefab.dump());
    const sim::PrefabSource source = [&](const std::string& name, std::string* why) -> std::optional<Json>
    {
        if (name == "test/pair")
        {
            return prefab;
        }
        if (why)
        {
            *why = "no such prefab";
        }
        return std::nullopt;
    };
    const auto map = sim::ParseMap(Json::parse(doc.Text()), source, &error);
    REQUIRE_MESSAGE(map, error);
    REQUIRE(map->entities.size() == 3);
    CHECK(map->entities[0].transform.position.x == doctest::Approx(8.0f));
    CHECK(map->entities[1].transform.position.x == doctest::Approx(12.0f));
    CHECK(map->entities[1].transform.yawDegrees == doctest::Approx(30.0f));

    CHECK_FALSE(MakePrefab(doc, {0}, "bad name!", {}, &error));
    CHECK_FALSE(MakePrefab(doc, {}, "x", {}, &error));
}

TEST_CASE("Editor edits: a prefab can't split a trigger from its movers")
{
    MapDocument doc = DocWith(std::string(R"([
      { "id": ")") + ID1 + R"(", "shape": { "size": [4, 4, 1] },
        "mover": { "mode": "triggered", "path": [ { "time": 0 }, { "time": 1, "position": [0, 4, 0] } ] } },
      { "id": ")" + ID2 + R"(", "trigger": { "size": [4, 2, 4], "movers": [ ")" +
                              ID1 + R"(" ] } } ])");
    std::string error;
    CHECK_FALSE(MakePrefab(doc, {0}, "door", {}, &error));
    CHECK(error.find("trigger") != std::string::npos);
    CHECK(MakePrefab(doc, {0, 1}, "door", {}, &error).has_value());
}
