#include "core/Json.h"

#include <fstream>

namespace tg
{

std::optional<Json> LoadJsonFile(const std::filesystem::path& file, std::string* error)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
    {
        if (error)
        {
            *error = "cannot open " + file.string();
        }
        return std::nullopt;
    }
    try
    {
        return Json::parse(in, nullptr, /*allow_exceptions=*/true, /*ignore_comments=*/true);
    }
    catch (const Json::parse_error& e)
    {
        if (error)
        {
            *error = file.string() + ": " + e.what();
        }
        return std::nullopt;
    }
}

bool SaveJsonFile(const std::filesystem::path& file, const Json& json, int indent)
{
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        return false;
    }
    out << json.dump(indent) << '\n';
    return static_cast<bool>(out);
}

void to_json(Json& j, const Guid& g)
{
    j = g.ToString();
}

void from_json(const Json& j, Guid& g)
{
    const auto parsed = Guid::Parse(j.get<std::string>());
    if (!parsed)
    {
        throw Json::type_error::create(302, "invalid GUID string", &j);
    }
    g = *parsed;
}

} // namespace tg
