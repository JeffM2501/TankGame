#include "edit/MapEdits.h"

#include "core/Guid.h"
#include "edit/EntityFields.h"
#include "sim/Map.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace tg::edit {

namespace {

bool fail(std::string* error, const std::string& message)
{
    if (error)
        *error = message;
    return false;
}

std::nullopt_t none(std::string* error, const std::string& message)
{
    fail(error, message);
    return std::nullopt;
}

const DocJson* entityAt(const MapDocument& doc, std::size_t index)
{
    const DocJson& list = doc.entities();
    return index < list.size() && list[index].is_object() ? &list[index] : nullptr;
}

// A float as the file should have it: rounded to a tenth of a millimetre, so
// 0.1f is written 0.1 and not 0.10000000149011612.
DocJson tidy(float v)
{
    return numberJson(std::round(static_cast<double>(v) * 10000.0) / 10000.0);
}

DocJson vecJson(const glm::vec3& v)
{
    return DocJson::array({tidy(v.x), tidy(v.y), tidy(v.z)});
}

std::string idOf(const DocJson& entity)
{
    const auto it = entity.find("id");
    return it != entity.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::string nameOf(const DocJson& entity)
{
    const auto it = entity.find("name");
    return it != entity.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::set<std::string> takenNames(const MapDocument& doc)
{
    std::set<std::string> names;
    for (const DocJson& e : doc.entities())
        if (e.is_object())
            names.insert(nameOf(e));
    return names;
}

std::string uniqueIn(std::set<std::string>& taken, const std::string& base)
{
    std::string name = base;
    for (int n = 2; taken.contains(name); ++n)
        name = base + " " + std::to_string(n);
    taken.insert(name);
    return name;
}

// "name 3" -> "name": copies are numbered from the plain name.
std::string baseName(const std::string& name)
{
    const auto space = name.find_last_of(' ');
    if (space == std::string::npos || space + 1 >= name.size())
        return name;
    for (std::size_t i = space + 1; i < name.size(); ++i)
        if (name[i] < '0' || name[i] > '9')
            return name;
    return name.substr(0, space);
}

DocJson entityBase(const std::string& name, const glm::vec3& position)
{
    DocJson e = DocJson::object();
    e["id"] = newId();
    e["name"] = name;
    e["transform"] = DocJson{{"position", vecJson(position)}, {"yaw", 0}};
    return e;
}

DocJson fromJson(const Json& j)
{
    return DocJson::parse(j.dump());
}

std::vector<std::size_t> sortedUnique(std::vector<std::size_t> v)
{
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

} // namespace

std::string newId()
{
    return Guid::generate().toString();
}

std::string uniqueName(const MapDocument& doc, const std::string& base)
{
    std::set<std::string> taken = takenNames(doc);
    return uniqueIn(taken, base);
}

std::optional<DocJson> newEntity(const MapDocument& doc, const std::string& kind, const glm::vec3& position)
{
    DocJson e = entityBase(uniqueName(doc, kind), position);
    if (kind == "box") {
        e["shape"] = DocJson{{"type", "box"}, {"size", {4, 2, 4}}, {"material", "wall"}};
    } else if (kind == "ramp") {
        e["shape"] = DocJson{{"type", "ramp"}, {"size", {4, 2, 8}}, {"material", "wall"}};
    } else if (kind == "cylinder") {
        e["shape"] = DocJson{{"type", "cylinder"}, {"radius", 2}, {"height", 3}, {"material", "wall"}};
    } else if (kind == "spawn") {
        e["spawn"] = DocJson{{"team", 0}, {"radius", 10}};
    } else if (kind == "armor pickup" || kind == "ammo pickup") {
        e["pickup"] = DocJson{{"type", kind == "armor pickup" ? "armor" : "ammo"}, {"respawn", 20}};
    } else if (kind == "flag") {
        e["flag"] = DocJson{{"team", 0}};
    } else if (kind == "target") {
        e["shape"] = DocJson{{"type", "box"}, {"size", {2, 2, 0.5}}, {"material", "target"}};
        e["target"] = DocJson{{"hp", 100}, {"respawn", 3}};
    } else if (kind == "trigger") {
        e["trigger"] = DocJson{{"size", {8, 4, 8}}, {"team", -1}, {"movers", DocJson::array()}};
    } else if (kind != "empty") {
        return std::nullopt;
    }
    return e;
}

DocJson newModelEntity(const MapDocument& doc, const std::string& model, const glm::vec3& position)
{
    const auto slash = model.find_last_of('/');
    DocJson e = entityBase(uniqueName(doc, slash == std::string::npos ? model : model.substr(slash + 1)), position);
    e["model"] = DocJson{{"name", model}};
    return e;
}

DocJson newPrefabEntity(const MapDocument& doc, const std::string& prefab, const glm::vec3& position)
{
    DocJson e = entityBase(uniqueName(doc, prefab), position);
    e["prefab"] = DocJson{{"name", prefab}};
    return e;
}

std::vector<DocEdit> addEntities(const std::vector<DocJson>& entities)
{
    std::vector<DocEdit> edits;
    for (const DocJson& e : entities)
        edits.push_back(DocEdit::insert(DocPointer("/entities/-"), e));
    return edits;
}

Edits deleteEntities(const MapDocument& doc, std::vector<std::size_t> indices, std::string* error)
{
    indices = sortedUnique(std::move(indices));
    const DocJson& list = doc.entities();
    std::set<std::string> gone;
    for (const std::size_t i : indices) {
        if (i >= list.size())
            return none(error, "no such entity");
        gone.insert(idOf(list[i]));
    }
    if (indices.empty())
        return none(error, "nothing is selected");
    std::vector<DocEdit> edits;
    // Triggers that stay forget the movers that go (before any index moves).
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (std::binary_search(indices.begin(), indices.end(), i) || !list[i].is_object())
            continue;
        const auto t = list[i].find("trigger");
        if (t == list[i].end() || !t->is_object() || !t->contains("movers") || !(*t)["movers"].is_array())
            continue;
        DocJson kept = DocJson::array();
        for (const DocJson& id : (*t)["movers"])
            if (!(id.is_string() && gone.contains(id.get<std::string>())))
                kept.push_back(id);
        if (kept.size() != (*t)["movers"].size())
            edits.push_back(DocEdit::set(MapDocument::entityPath(i) / "trigger" / "movers", kept));
    }
    for (auto it = indices.rbegin(); it != indices.rend(); ++it)
        edits.push_back(DocEdit::remove(MapDocument::entityPath(*it)));
    return edits;
}

Edits duplicateEntities(const MapDocument& doc, const std::vector<std::size_t>& indicesIn, const glm::vec3& offset,
                        std::vector<std::string>* ids, std::string* error)
{
    const std::vector<std::size_t> indices = sortedUnique(indicesIn);
    if (indices.empty())
        return none(error, "nothing is selected");
    const DocJson& list = doc.entities();
    std::set<std::string> taken = takenNames(doc);
    std::map<std::string, std::string> renamed; // old id -> new id
    std::vector<DocJson> copies;
    for (const std::size_t i : indices) {
        if (i >= list.size() || !list[i].is_object())
            return none(error, "no such entity");
        DocJson copy = list[i];
        const std::string id = newId();
        renamed[idOf(copy)] = id;
        copy["id"] = id;
        if (const std::string name = nameOf(copy); !name.empty())
            copy["name"] = uniqueIn(taken, baseName(name));
        const Placement p = placementOf(doc, i);
        const glm::vec3 moved = p.position + offset;
        if (copy.contains("transform") && copy["transform"].is_object())
            copy["transform"]["position"] = vecJson(moved);
        else
            copy["transform"] = DocJson{{"position", vecJson(moved)}, {"yaw", 0}};
        copies.push_back(std::move(copy));
    }
    // A copied trigger starts the copied movers.
    for (DocJson& copy : copies) {
        const auto t = copy.find("trigger");
        if (t == copy.end() || !t->is_object() || !t->contains("movers") || !(*t)["movers"].is_array())
            continue;
        for (DocJson& id : (*t)["movers"])
            if (id.is_string())
                if (const auto r = renamed.find(id.get<std::string>()); r != renamed.end())
                    id = r->second;
    }
    if (ids) {
        ids->clear();
        for (const DocJson& c : copies)
            ids->push_back(c["id"].get<std::string>());
    }
    return addEntities(copies);
}

Placement placementOf(const MapDocument& doc, std::size_t index)
{
    Placement p;
    p.index = index;
    if (const DocJson* e = entityAt(doc, index)) {
        const EntityInfo info = describeEntity(*e);
        p.position = {static_cast<float>(info.x), static_cast<float>(info.y), static_cast<float>(info.z)};
        p.yaw = static_cast<float>(info.yaw);
    }
    return p;
}

Edits setPlacements(const MapDocument& doc, const std::vector<Placement>& placements, std::string* error)
{
    std::vector<DocEdit> edits;
    const sim::FieldSpec& positionSpec = sim::transformSchema()[0];
    const sim::FieldSpec& yawSpec = sim::transformSchema()[1];
    for (const Placement& p : placements) {
        const DocJson* e = entityAt(doc, p.index);
        if (!e)
            return none(error, "no such entity");
        // Round off float noise from dragging (to a millimetre, a hundredth of a degree).
        const glm::vec3 position = glm::round(p.position * 1000.0f) / 1000.0f;
        const double yaw = std::round(static_cast<double>(p.yaw) * 100.0) / 100.0;
        const DocJson positionJson = vecJson(position);
        if (const std::string why = sim::checkValue(positionSpec, Json::parse(positionJson.dump())); !why.empty())
            return none(error, "position " + why);
        if (const std::string why = sim::checkValue(yawSpec, yaw); !why.empty())
            return none(error, "yaw " + why);
        const Placement now = placementOf(doc, p.index);
        const DocPointer path = MapDocument::entityPath(p.index) / "transform";
        const auto t = e->find("transform");
        if (t == e->end() || !t->is_object()) {
            edits.push_back(DocEdit::set(path, DocJson{{"position", positionJson}, {"yaw", numberJson(yaw)}}));
            continue;
        }
        if (glm::round(now.position * 1000.0f) != glm::round(position * 1000.0f))
            edits.push_back(DocEdit::set(path / "position", positionJson));
        if (std::round(now.yaw * 100.0) != std::round(yaw * 100.0))
            edits.push_back(DocEdit::set(path / "yaw", numberJson(yaw)));
    }
    return edits;
}

std::vector<std::string> addableComponents(const MapDocument& doc, std::size_t index)
{
    std::vector<std::string> out;
    const DocJson* e = entityAt(doc, index);
    if (!e || e->contains("prefab"))
        return out;
    for (const sim::ComponentSpec& c : sim::componentSchema()) {
        if (e->contains(c.key))
            continue;
        bool ok = c.needs.empty();
        for (const std::string& n : c.needs)
            ok = ok || e->contains(n);
        for (const std::string& x : c.excludes)
            ok = ok && !e->contains(x);
        // Excluded the other way round too (a target keeps a mover off).
        for (const sim::ComponentSpec& other : sim::componentSchema())
            if (e->contains(other.key) &&
                std::find(other.excludes.begin(), other.excludes.end(), c.key) != other.excludes.end())
                ok = false;
        if (ok)
            out.push_back(c.key);
    }
    return out;
}

Edits addComponent(const MapDocument& doc, std::size_t index, const std::string& component, std::string* error)
{
    const DocJson* e = entityAt(doc, index);
    const sim::ComponentSpec* spec = sim::findComponent(component);
    if (!e || !spec)
        return none(error, "no such entity or component");
    const auto addable = addableComponents(doc, index);
    if (std::find(addable.begin(), addable.end(), component) == addable.end())
        return none(error, "a " + spec->label + " can't go with what this entity has");
    if (component == "target") {
        const auto s = e->find("shape");
        if (s != e->end() && s->is_object() && s->value("type", "box") != "box")
            return none(error, "a target needs a box shape");
    }
    return std::vector<DocEdit>{
        DocEdit::set(MapDocument::entityPath(index) / component, fromJson(sim::defaultComponent(*spec)))};
}

Edits removeComponent(const MapDocument& doc, std::size_t index, const std::string& component, std::string* error)
{
    const DocJson* e = entityAt(doc, index);
    if (!e || !e->contains(component))
        return none(error, "the entity has no " + component);
    // What needs it, with nothing else it could do with.
    for (const sim::ComponentSpec& other : sim::componentSchema()) {
        if (!e->contains(other.key) || other.needs.empty() ||
            std::find(other.needs.begin(), other.needs.end(), component) == other.needs.end())
            continue;
        bool alternative = false;
        for (const std::string& n : other.needs)
            alternative = alternative || (n != component && e->contains(n));
        if (!alternative)
            return none(error, "the " + other.label + " needs it: remove that first");
    }
    return std::vector<DocEdit>{DocEdit::remove(MapDocument::entityPath(index) / component)};
}

std::optional<DocJson> fieldValueFromText(const sim::FieldSpec& field, const DocJson& current, int part,
                                          const std::string& text, std::string* error)
{
    switch (field.type) {
    case sim::FieldType::Number:
    case sim::FieldType::Integer: {
        const auto n = parseNumber(text);
        if (!n)
            return none(error, "'" + text + "' is not a number");
        return numberJson(*n);
    }
    case sim::FieldType::Vec2:
    case sim::FieldType::Vec3: {
        const std::size_t size = field.type == sim::FieldType::Vec2 ? 2 : 3;
        DocJson v = current.is_array() && current.size() == size ? current : fromJson(field.fallback);
        if (part < 0 || static_cast<std::size_t>(part) >= size)
            return none(error, "no such part");
        const auto n = parseNumber(text);
        if (!n)
            return none(error, "'" + text + "' is not a number");
        v[static_cast<std::size_t>(part)] = numberJson(*n);
        return v;
    }
    case sim::FieldType::Bool:
        if (text == "true" || text == "1" || text == "on")
            return DocJson(true);
        if (text == "false" || text == "0" || text == "off" || text.empty())
            return DocJson(false);
        return none(error, "must be true or false");
    case sim::FieldType::Text:
    case sim::FieldType::Choice:
    case sim::FieldType::Prefab:
    case sim::FieldType::Model:
    case sim::FieldType::Material:
        return DocJson(text);
    case sim::FieldType::Keys:
    case sim::FieldType::Movers:
        break;
    }
    return none(error, "this field is edited with its own controls");
}

Edits setComponentField(const MapDocument& doc, std::size_t index, const std::string& component,
                        const std::string& field, const DocJson& value, std::string* error)
{
    const DocJson* e = entityAt(doc, index);
    const sim::ComponentSpec* spec = sim::findComponent(component);
    if (!e || !spec || !e->contains(component) || !(*e)[component].is_object())
        return none(error, "the entity has no " + component);
    const sim::FieldSpec* f = sim::findField(*spec, field);
    if (!f)
        return none(error, "no such field");
    if (const std::string why = sim::checkValue(*f, Json::parse(value.dump())); !why.empty())
        return none(error, f->label + " " + why);
    const DocJson& comp = (*e)[component];
    const DocPointer path = MapDocument::entityPath(index) / component;
    std::vector<DocEdit> edits;

    if (component == "shape" && field == "type") {
        const std::string from = comp.value("type", "box");
        const std::string to = value.get<std::string>();
        if (to != "box" && e->contains("target"))
            return none(error, "a target needs a box shape");
        const bool wasRound = from == "cylinder", isRound = to == "cylinder";
        edits.push_back(DocEdit::set(path / "type", value));
        if (wasRound != isRound) {
            const Json plain = Json::parse(comp.dump());
            if (isRound) { // a box's footprint becomes the circle round it
                const glm::vec3 size = jsonGetOr(plain, "size", glm::vec3(4, 2, 4));
                edits.push_back(DocEdit::remove(path / "size"));
                edits.push_back(DocEdit::set(path / "radius", numberJson(std::max(size.x, size.z) * 0.5)));
                edits.push_back(DocEdit::set(path / "height", numberJson(size.y)));
            } else {
                const double r = jsonGetOr(plain, "radius", 2.0), h = jsonGetOr(plain, "height", 2.0);
                if (comp.contains("radius"))
                    edits.push_back(DocEdit::remove(path / "radius"));
                if (comp.contains("height"))
                    edits.push_back(DocEdit::remove(path / "height"));
                edits.push_back(DocEdit::set(path / "size", DocJson::array({numberJson(2 * r), numberJson(h),
                                                                             numberJson(2 * r)})));
            }
            // Keep the key order readable: type first (it already is), the rest after.
        }
        return edits;
    }
    if (!sim::fieldApplies(*f, Json::parse(comp.dump())))
        return none(error, f->label + " doesn't apply here");
    edits.push_back(DocEdit::set(path / field, value));
    return edits;
}

// ---------------------------------------------------------------------------
// Mover keys and trigger lists
// ---------------------------------------------------------------------------

namespace {

const DocJson* moverPath(const MapDocument& doc, std::size_t index, std::string* error)
{
    const DocJson* e = entityAt(doc, index);
    if (!e || !e->contains("mover") || !(*e)["mover"].is_object() || !(*e)["mover"].contains("path") ||
        !(*e)["mover"]["path"].is_array()) {
        fail(error, "the entity has no mover path");
        return nullptr;
    }
    return &(*e)["mover"]["path"];
}

double keyTime(const DocJson& key)
{
    return key.is_object() && key.contains("time") && key["time"].is_number() ? key["time"].get<double>() : 0.0;
}

} // namespace

Edits addMoverKey(const MapDocument& doc, std::size_t index, std::string* error)
{
    const DocJson* path = moverPath(doc, index, error);
    if (!path)
        return std::nullopt;
    if (path->size() >= sim::MoverComponent::kMaxKeys)
        return none(error, "a path has at most " + std::to_string(sim::MoverComponent::kMaxKeys) + " keys");
    DocJson key = path->empty() ? DocJson::object() : path->back();
    if (!key.is_object())
        key = DocJson::object();
    const double time = (path->empty() ? 0.0 : keyTime(path->back()) + 2.0);
    if (time > sim::MoverComponent::kMaxDuration)
        return none(error, "the path is already as long as it can be");
    key["time"] = numberJson(time);
    return std::vector<DocEdit>{
        DocEdit::insert(MapDocument::entityPath(index) / "mover" / "path" / "-", key)};
}

Edits removeMoverKey(const MapDocument& doc, std::size_t index, std::size_t key, std::string* error)
{
    const DocJson* path = moverPath(doc, index, error);
    if (!path)
        return std::nullopt;
    if (key == 0)
        return none(error, "the first key is where the entity rests");
    if (key >= path->size())
        return none(error, "no such key");
    if (path->size() <= 2)
        return none(error, "a path needs two keys");
    return std::vector<DocEdit>{DocEdit::remove(MapDocument::entityPath(index) / "mover" / "path" / key)};
}

Edits setMoverKey(const MapDocument& doc, std::size_t index, std::size_t key, const std::string& part,
                  const std::string& text, std::string* error)
{
    const DocJson* path = moverPath(doc, index, error);
    if (!path)
        return std::nullopt;
    if (key >= path->size())
        return none(error, "no such key");
    if (key == 0)
        return none(error, "the first key is where the entity rests: move the entity instead");
    const auto n = parseNumber(text);
    if (!n)
        return none(error, "'" + text + "' is not a number");
    const DocPointer at = MapDocument::entityPath(index) / "mover" / "path" / key;
    const DocJson& k = (*path)[key];
    if (part == "time") {
        const double before = keyTime((*path)[key - 1]);
        const double after = key + 1 < path->size() ? keyTime((*path)[key + 1]) : sim::MoverComponent::kMaxDuration + 1;
        if (!(*n > before) || !(*n < after) || *n > sim::MoverComponent::kMaxDuration)
            return none(error, "a key's time must be between its neighbours' (and at most 600 s)");
        return std::vector<DocEdit>{DocEdit::set(at / "time", numberJson(*n))};
    }
    if (part == "yaw") {
        if (std::abs(*n) > 3600)
            return none(error, "yaw must be within 3600 degrees");
        return std::vector<DocEdit>{DocEdit::set(at / "yaw", numberJson(*n))};
    }
    const int axis = part == "x" ? 0 : part == "y" ? 1 : part == "z" ? 2 : -1;
    if (axis < 0)
        return none(error, "no such part");
    if (std::abs(*n) > sim::Map::kMaxCoordinate)
        return none(error, "too far");
    DocJson position = k.is_object() && k.contains("position") && k["position"].is_array() && k["position"].size() == 3
                           ? k["position"]
                           : DocJson::array({0, 0, 0});
    position[static_cast<std::size_t>(axis)] = numberJson(*n);
    return std::vector<DocEdit>{DocEdit::set(at / "position", position)};
}

std::vector<std::pair<std::string, std::string>> triggeredMovers(const MapDocument& doc)
{
    std::vector<std::pair<std::string, std::string>> out;
    for (const DocJson& e : doc.entities()) {
        if (!e.is_object())
            continue;
        const auto m = e.find("mover");
        if (m != e.end() && m->is_object() && m->value("mode", "loop") == "triggered")
            out.emplace_back(idOf(e), nameOf(e).empty() ? "(unnamed)" : nameOf(e));
    }
    return out;
}

Edits addTriggerMover(const MapDocument& doc, std::size_t index, const std::string& moverId, std::string* error)
{
    const DocJson* e = entityAt(doc, index);
    if (!e || !e->contains("trigger"))
        return none(error, "the entity has no trigger");
    const auto movers = triggeredMovers(doc);
    if (std::none_of(movers.begin(), movers.end(), [&](const auto& m) { return m.first == moverId; }))
        return none(error, "that is not a triggered mover");
    const DocJson& t = (*e)["trigger"];
    DocJson list = t.contains("movers") && t["movers"].is_array() ? t["movers"] : DocJson::array();
    if (std::find(list.begin(), list.end(), DocJson(moverId)) != list.end())
        return std::vector<DocEdit>{};
    if (list.size() >= sim::TriggerComponent::kMaxMovers)
        return none(error, "a trigger starts at most 64 movers");
    list.push_back(moverId);
    return std::vector<DocEdit>{DocEdit::set(MapDocument::entityPath(index) / "trigger" / "movers", list)};
}

Edits removeTriggerMover(const MapDocument& doc, std::size_t index, const std::string& moverId, std::string* error)
{
    const DocJson* e = entityAt(doc, index);
    if (!e || !e->contains("trigger"))
        return none(error, "the entity has no trigger");
    const DocJson& t = (*e)["trigger"];
    if (!t.contains("movers") || !t["movers"].is_array())
        return std::vector<DocEdit>{};
    DocJson list = DocJson::array();
    for (const DocJson& id : t["movers"])
        if (id != DocJson(moverId))
            list.push_back(id);
    return std::vector<DocEdit>{DocEdit::set(MapDocument::entityPath(index) / "trigger" / "movers", list)};
}

// ---------------------------------------------------------------------------
// Prefabs and the header
// ---------------------------------------------------------------------------

Edits setPrefabName(const MapDocument& doc, std::size_t index, const std::string& prefab, std::string* error)
{
    const DocJson* e = entityAt(doc, index);
    if (!e || !e->contains("prefab") || !(*e)["prefab"].is_object())
        return none(error, "the entity is not a prefab instance");
    if (!sim::isValidPrefabName(prefab))
        return none(error, "'" + prefab + "' is not a valid prefab name");
    const DocPointer path = MapDocument::entityPath(index) / "prefab";
    std::vector<DocEdit> edits{DocEdit::set(path / "name", prefab)};
    // Overrides name the old prefab's pieces.
    if ((*e)["prefab"].value("name", "") != prefab && (*e)["prefab"].contains("overrides"))
        edits.push_back(DocEdit::remove(path / "overrides"));
    return edits;
}

Edits clearOverrides(const MapDocument& doc, std::size_t index, std::string* error)
{
    const DocJson* e = entityAt(doc, index);
    if (!e || !e->contains("prefab") || !(*e)["prefab"].is_object() || !(*e)["prefab"].contains("overrides"))
        return none(error, "the instance has no overrides");
    return std::vector<DocEdit>{DocEdit::remove(MapDocument::entityPath(index) / "prefab" / "overrides")};
}

Edits setHeaderField(const MapDocument& doc, const std::string& field, int part, const std::string& text,
                     std::string* error)
{
    const sim::FieldSpec* spec = nullptr;
    for (const sim::FieldSpec& f : sim::headerSchema())
        if (f.key == field)
            spec = &f;
    if (!spec)
        return none(error, "no such header field");
    const bool inHeader = field != "size";
    const DocJson& root = doc.json();
    const DocJson current = inHeader ? (root.contains("header") && root["header"].is_object()
                                            ? root["header"].value(field, DocJson())
                                            : DocJson())
                                     : root.value("size", DocJson());
    const auto value = fieldValueFromText(*spec, current, part, text, error);
    if (!value)
        return std::nullopt;
    if (const std::string why = sim::checkValue(*spec, Json::parse(value->dump())); !why.empty())
        return none(error, spec->label + " " + why);
    if (!inHeader)
        return std::vector<DocEdit>{DocEdit::set(DocPointer("/size"), *value)};
    if (!root.contains("header") || !root["header"].is_object())
        return std::vector<DocEdit>{DocEdit::set(DocPointer("/header"), DocJson{{field, *value}})};
    return std::vector<DocEdit>{DocEdit::set(DocPointer("/header") / field, *value)};
}

std::optional<MadePrefab> makePrefab(const MapDocument& doc, const std::vector<std::size_t>& indicesIn,
                                     const std::string& name, const glm::vec3& pivot, std::string* error)
{
    const std::vector<std::size_t> indices = sortedUnique(indicesIn);
    if (indices.empty())
        return none(error, "nothing is selected");
    if (!sim::isValidPrefabName(name))
        return none(error, "'" + name + "' is not a valid prefab name (letters, digits, _ - and / between parts)");
    const DocJson& list = doc.entities();
    std::set<std::string> inside;
    for (const std::size_t i : indices) {
        if (i >= list.size() || !list[i].is_object())
            return none(error, "no such entity");
        inside.insert(idOf(list[i]));
    }
    // Triggers and the movers they start must go in together or stay out together.
    for (std::size_t i = 0; i < list.size(); ++i) {
        const DocJson& e = list[i];
        if (!e.is_object() || !e.contains("trigger") || !e["trigger"].is_object() ||
            !e["trigger"].contains("movers") || !e["trigger"]["movers"].is_array())
            continue;
        const bool triggerInside = inside.contains(idOf(e));
        for (const DocJson& id : e["trigger"]["movers"])
            if (id.is_string() && inside.contains(id.get<std::string>()) != triggerInside)
                return none(error, "a trigger and the movers it starts must both go in the prefab, or neither");
    }

    MadePrefab made;
    made.prefab = DocJson::object();
    made.prefab["format"] = sim::Map::kFormatVersion;
    const auto slash = name.find_last_of('/');
    made.prefab["name"] = slash == std::string::npos ? name : name.substr(slash + 1);
    made.prefab["entities"] = DocJson::array();
    for (const std::size_t i : indices) {
        DocJson child = list[i];
        const Placement p = placementOf(doc, i);
        const DocJson relative = vecJson(glm::round((p.position - pivot) * 1000.0f) / 1000.0f);
        if (child.contains("transform") && child["transform"].is_object())
            child["transform"]["position"] = relative;
        else
            child["transform"] = DocJson{{"position", relative}, {"yaw", 0}};
        made.prefab["entities"].push_back(std::move(child));
    }

    DocJson instance = newPrefabEntity(doc, name, pivot);
    made.instanceId = instance["id"].get<std::string>();
    for (auto it = indices.rbegin(); it != indices.rend(); ++it)
        made.edits.push_back(DocEdit::remove(MapDocument::entityPath(*it)));
    made.edits.push_back(DocEdit::insert(MapDocument::entityPath(indices.front()), instance));
    return made;
}

} // namespace tg::edit
