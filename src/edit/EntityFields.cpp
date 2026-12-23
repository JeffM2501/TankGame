#include "edit/EntityFields.h"

#include <charconv>
#include <cmath>
#include <format>

namespace tg::edit {

namespace {

double number(const DocJson& j, double fallback = 0.0)
{
    return j.is_number() ? j.get<double>() : fallback;
}

std::string text(const DocJson& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

void addPart(std::string& summary, const std::string& part)
{
    if (!summary.empty())
        summary += ", ";
    summary += part;
}

} // namespace

EntityInfo describeEntity(const DocJson& entity)
{
    EntityInfo info;
    if (!entity.is_object())
        return info;
    info.id = text(entity, "id");
    info.name = text(entity, "name");
    if (const auto t = entity.find("transform"); t != entity.end() && t->is_object()) {
        if (const auto p = t->find("position"); p != t->end() && p->is_array() && p->size() == 3) {
            info.x = number((*p)[0]);
            info.y = number((*p)[1]);
            info.z = number((*p)[2]);
        }
        if (const auto y = t->find("yaw"); y != t->end())
            info.yaw = number(*y);
    }
    for (const auto& [key, value] : entity.items()) {
        if (key == "id" || key == "name" || key == "transform")
            continue;
        info.components.push_back(key);
        const std::string type = value.is_object() ? text(value, "type") : std::string();
        if (key == "shape") {
            const std::string material = text(value, "material");
            addPart(info.summary, (type.empty() ? std::string("box") : type) +
                                      (material.empty() ? std::string() : " (" + material + ")"));
        } else if (key == "box") { // format 1
            addPart(info.summary, "box");
        } else if (key == "prefab" || key == "model") {
            addPart(info.summary, key + " " + text(value, "name"));
        } else if ((key == "spawn" || key == "flag") && value.is_object() && value.contains("team")) {
            addPart(info.summary, key + " team " + value["team"].dump());
        } else if (key == "pickup" && !type.empty()) {
            addPart(info.summary, type + " pickup");
        } else {
            addPart(info.summary, key);
        }
    }
    if (info.summary.empty())
        info.summary = "empty";
    return info;
}

std::string formatNumber(double value)
{
    if (value == 0.0)
        return "0"; // not "-0"
    return std::format("{}", value);
}

std::optional<double> parseNumber(const std::string& textIn)
{
    std::string_view s = textIn;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
        s.remove_suffix(1);
    if (!s.empty() && s.front() == '+')
        s.remove_prefix(1);
    double value = 0.0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (s.empty() || ec != std::errc() || end != s.data() + s.size() || !std::isfinite(value))
        return std::nullopt;
    return value;
}

DocJson numberJson(double value)
{
    if (value == std::floor(value) && std::abs(value) < 1e15)
        return static_cast<std::int64_t>(value);
    return value;
}

std::string fieldText(const EntityInfo& info, Field field)
{
    switch (field) {
    case Field::Name:
        return info.name;
    case Field::X:
        return formatNumber(info.x);
    case Field::Y:
        return formatNumber(info.y);
    case Field::Z:
        return formatNumber(info.z);
    case Field::Yaw:
        return formatNumber(info.yaw);
    }
    return {};
}

std::string fieldLabel(Field field)
{
    switch (field) {
    case Field::Name:
        return "name";
    case Field::X:
        return "x";
    case Field::Y:
        return "y";
    case Field::Z:
        return "z";
    case Field::Yaw:
        return "yaw";
    }
    return {};
}

std::optional<std::vector<DocEdit>> fieldEdits(const MapDocument& doc, std::size_t index, Field field,
                                               const std::string& value, std::string* error)
{
    const DocJson& list = doc.entities();
    if (index >= list.size() || !list[index].is_object()) {
        if (error)
            *error = "no such entity";
        return std::nullopt;
    }
    const DocJson& entity = list[index];
    const DocPointer path = MapDocument::entityPath(index);
    std::vector<DocEdit> edits;

    if (field == Field::Name) {
        if (value.size() > 256) {
            if (error)
                *error = "names are at most 256 characters";
            return std::nullopt;
        }
        if (value.empty()) {
            if (entity.contains("name"))
                edits.push_back(DocEdit::remove(path / "name"));
        } else if (text(entity, "name") != value) {
            edits.push_back(DocEdit::set(path / "name", value));
        }
        return edits;
    }

    const auto parsed = parseNumber(value);
    if (!parsed) {
        if (error)
            *error = "'" + value + "' is not a number";
        return std::nullopt;
    }
    const EntityInfo info = describeEntity(entity);
    if (fieldText(info, field) == formatNumber(*parsed))
        return edits; // what it already has

    const auto t = entity.find("transform");
    const bool hasTransform = t != entity.end() && t->is_object();
    if (field == Field::Yaw) {
        if (hasTransform)
            edits.push_back(DocEdit::set(path / "transform" / "yaw", numberJson(*parsed)));
        else
            edits.push_back(DocEdit::set(path / "transform",
                                         DocJson{{"position", {0, 0, 0}}, {"yaw", numberJson(*parsed)}}));
        return edits;
    }
    DocJson position = DocJson::array({numberJson(info.x), numberJson(info.y), numberJson(info.z)});
    // Keep the other two coordinates exactly as written.
    if (hasTransform)
        if (const auto p = t->find("position"); p != t->end() && p->is_array() && p->size() == 3)
            position = *p;
    const std::size_t axis = field == Field::X ? 0 : field == Field::Y ? 1 : 2;
    position[axis] = numberJson(*parsed);
    if (hasTransform)
        edits.push_back(DocEdit::set(path / "transform" / "position", position));
    else
        edits.push_back(DocEdit::set(path / "transform", DocJson{{"position", position}, {"yaw", 0}}));
    return edits;
}

} // namespace tg::edit
