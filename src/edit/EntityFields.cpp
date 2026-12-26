#include "edit/EntityFields.h"

#include <charconv>
#include <cmath>
#include <format>

namespace tg::edit
{

namespace
{

double Number(const DocJson& j, double fallback = 0.0)
{
    return j.is_number() ? j.get<double>() : fallback;
}

std::string Text(const DocJson& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

void AddPart(std::string& summary, const std::string& part)
{
    if (!summary.empty())
    {
        summary += ", ";
    }
    summary += part;
}

} // namespace

EntityInfo DescribeEntity(const DocJson& entity)
{
    EntityInfo info;
    if (!entity.is_object())
    {
        return info;
    }
    info.id = Text(entity, "id");
    info.name = Text(entity, "name");
    if (const auto t = entity.find("transform"); t != entity.end() && t->is_object())
    {
        if (const auto p = t->find("position"); p != t->end() && p->is_array() && p->size() == 3)
        {
            info.x = Number((*p)[0]);
            info.y = Number((*p)[1]);
            info.z = Number((*p)[2]);
        }
        if (const auto y = t->find("yaw"); y != t->end())
        {
            info.yaw = Number(*y);
        }
    }
    for (const auto& [key, value] : entity.items())
    {
        if (key == "id" || key == "name" || key == "transform")
        {
            continue;
        }
        info.components.push_back(key);
        const std::string type = value.is_object() ? Text(value, "type") : std::string();
        if (key == "shape")
        {
            const std::string material = Text(value, "material");
            AddPart(info.summary, (type.empty() ? std::string("box") : type) +
                                      (material.empty() ? std::string() : " (" + material + ")"));
        }
        else if (key == "box")
        { // format 1
            AddPart(info.summary, "box");
        }
        else if (key == "prefab" || key == "model")
        {
            AddPart(info.summary, key + " " + Text(value, "name"));
        }
        else if ((key == "spawn" || key == "flag") && value.is_object() && value.contains("team"))
        {
            AddPart(info.summary, key + " team " + value["team"].dump());
        }
        else if (key == "pickup" && !type.empty())
        {
            AddPart(info.summary, type + " pickup");
        }
        else
        {
            AddPart(info.summary, key);
        }
    }
    if (info.summary.empty())
    {
        info.summary = "empty";
    }
    return info;
}

std::string FormatNumber(double value)
{
    if (value == 0.0)
    {
        return "0"; // not "-0"
    }
    return std::format("{}", value);
}

std::optional<double> ParseNumber(const std::string& textIn)
{
    std::string_view s = textIn;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
    {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
    {
        s.remove_suffix(1);
    }
    if (!s.empty() && s.front() == '+')
    {
        s.remove_prefix(1);
    }
    double value = 0.0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (s.empty() || ec != std::errc() || end != s.data() + s.size() || !std::isfinite(value))
    {
        return std::nullopt;
    }
    return value;
}

DocJson NumberJson(double value)
{
    if (value == std::floor(value) && std::abs(value) < 1e15)
    {
        return static_cast<std::int64_t>(value);
    }
    return value;
}

std::string FieldText(const EntityInfo& info, Field field)
{
    switch (field)
    {
    case Field::NAME:
        return info.name;
    case Field::X:
        return FormatNumber(info.x);
    case Field::Y:
        return FormatNumber(info.y);
    case Field::Z:
        return FormatNumber(info.z);
    case Field::YAW:
        return FormatNumber(info.yaw);
    }
    return {};
}

std::string FieldLabel(Field field)
{
    switch (field)
    {
    case Field::NAME:
        return "name";
    case Field::X:
        return "x";
    case Field::Y:
        return "y";
    case Field::Z:
        return "z";
    case Field::YAW:
        return "yaw";
    }
    return {};
}

std::optional<std::vector<DocEdit>> FieldEdits(const MapDocument& doc, std::size_t index, Field field,
                                               const std::string& value, std::string* error)
{
    const DocJson& list = doc.Entities();
    if (index >= list.size() || !list[index].is_object())
    {
        if (error)
        {
            *error = "no such entity";
        }
        return std::nullopt;
    }
    const DocJson& entity = list[index];
    const DocPointer path = MapDocument::EntityPath(index);
    std::vector<DocEdit> edits;

    if (field == Field::NAME)
    {
        if (value.size() > 256)
        {
            if (error)
            {
                *error = "names are at most 256 characters";
            }
            return std::nullopt;
        }
        if (value.empty())
        {
            if (entity.contains("name"))
            {
                edits.push_back(DocEdit::Remove(path / "name"));
            }
        }
        else if (Text(entity, "name") != value)
        {
            edits.push_back(DocEdit::Set(path / "name", value));
        }
        return edits;
    }

    const auto parsed = ParseNumber(value);
    if (!parsed)
    {
        if (error)
        {
            *error = "'" + value + "' is not a number";
        }
        return std::nullopt;
    }
    const EntityInfo info = DescribeEntity(entity);
    if (FieldText(info, field) == FormatNumber(*parsed))
    {
        return edits; // what it already has
    }

    const auto t = entity.find("transform");
    const bool hasTransform = t != entity.end() && t->is_object();
    if (field == Field::YAW)
    {
        if (hasTransform)
        {
            edits.push_back(DocEdit::Set(path / "transform" / "yaw", NumberJson(*parsed)));
        }
        else
        {
            edits.push_back(
                DocEdit::Set(path / "transform", DocJson{{"position", {0, 0, 0}}, {"yaw", NumberJson(*parsed)}}));
        }
        return edits;
    }
    DocJson position = DocJson::array({NumberJson(info.x), NumberJson(info.y), NumberJson(info.z)});
    // Keep the other two coordinates exactly as written.
    if (hasTransform)
    {
        if (const auto p = t->find("position"); p != t->end() && p->is_array() && p->size() == 3)
        {
            position = *p;
        }
    }
    const std::size_t axis = field == Field::X ? 0 : field == Field::Y ? 1 : 2;
    position[axis] = NumberJson(*parsed);
    if (hasTransform)
    {
        edits.push_back(DocEdit::Set(path / "transform" / "position", position));
    }
    else
    {
        edits.push_back(DocEdit::Set(path / "transform", DocJson{{"position", position}, {"yaw", 0}}));
    }
    return edits;
}

} // namespace tg::edit
