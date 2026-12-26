#pragma once

// JSON helpers for human-authored data (maps, loadouts, stats, node graphs).
// Comments are allowed in input files.

#include "core/Guid.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <optional>
#include <string>

namespace tg
{

using Json = nlohmann::json;

// On failure returns nullopt and, if `error` is given, a readable reason.
std::optional<Json> LoadJsonFile(const std::filesystem::path& file, std::string* error = nullptr);
bool SaveJsonFile(const std::filesystem::path& file, const Json& json, int indent = 2);

// Returns json[key] converted to T, or `fallback` if missing or the wrong type.
template <class T>
T JsonGetOr(const Json& json, const char* key, T fallback)
{
    if (!json.is_object())
    {
        return fallback;
    }
    const auto it = json.find(key);
    if (it == json.end())
    {
        return fallback;
    }
    try
    {
        return it->get<T>();
    }
    catch (const Json::exception&)
    {
        return fallback;
    }
}

void to_json(Json& j, const Guid& g);
void from_json(const Json& j, Guid& g);

} // namespace tg

// glm vectors serialize as arrays: [x, y, z].
template <glm::length_t L, class T, glm::qualifier Q>
struct nlohmann::adl_serializer<glm::vec<L, T, Q>>
{
    static void to_json(json& j, const glm::vec<L, T, Q>& v)
    {
        j = json::array();
        for (glm::length_t i = 0; i < L; ++i)
        {
            j.push_back(v[i]);
        }
    }
    static void from_json(const json& j, glm::vec<L, T, Q>& v)
    {
        if (!j.is_array() || j.size() != static_cast<std::size_t>(L))
        {
            throw json::type_error::create(302, "expected array of " + std::to_string(L) + " numbers", &j);
        }
        for (glm::length_t i = 0; i < L; ++i)
        {
            v[i] = j.at(static_cast<std::size_t>(i)).get<T>();
        }
    }
};
