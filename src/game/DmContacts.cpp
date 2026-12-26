#include "game/DmContacts.h"

#include <nlohmann/json.hpp>

#include <charconv>
#include <fstream>
#include <system_error>

namespace tg::game
{

bool DmContacts::SetSeason(const std::string& id)
{
    if (id.empty() || id == season)
    {
        return false;
    }
    // The first season heard after starting with none keeps what was said meanwhile.
    if (!season.empty())
    {
        heardFrom.clear();
    }
    season = id;
    return true;
}

std::optional<DmContacts> LoadDmContacts(const std::filesystem::path& file, std::string* error)
{
    DmContacts contacts;
    std::error_code ec;
    if (!std::filesystem::exists(file, ec))
    {
        return contacts;
    }
    std::ifstream in(file, std::ios::binary);
    const auto json = nlohmann::json::parse(in, nullptr, false);
    try
    {
        if (json.is_discarded() || !json.is_object())
        {
            throw nlohmann::json::type_error::create(302, "not a JSON object", nullptr);
        }
        contacts.season = json.value("season", std::string());
        for (const auto& [key, senders] : json.at("heard_from").items())
        {
            std::int64_t to = 0;
            const auto [ptr, err] = std::from_chars(key.data(), key.data() + key.size(), to);
            if (err != std::errc{} || ptr != key.data() + key.size())
            {
                continue;
            }
            for (const auto& from : senders)
            {
                contacts.heardFrom[to].insert(from.get<std::int64_t>());
            }
        }
    }
    catch (const nlohmann::json::exception& e)
    {
        if (error)
        {
            *error = file.generic_string() + ": " + e.what();
        }
        return std::nullopt;
    }
    return contacts;
}

bool SaveDmContacts(const std::filesystem::path& file, const DmContacts& contacts, std::string* error)
{
    nlohmann::json heard = nlohmann::json::object();
    for (const auto& [to, senders] : contacts.heardFrom)
    {
        if (!senders.empty())
        {
            heard[std::to_string(to)] = senders;
        }
    }
    const nlohmann::json json = {{"season", contacts.season}, {"heard_from", heard}};
    const auto temp = std::filesystem::path(file).concat(".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << json.dump(1);
        if (!out)
        {
            if (error)
            {
                *error = "cannot write " + temp.generic_string();
            }
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, file, ec);
    if (ec)
    {
        if (error)
        {
            *error = "cannot replace " + file.generic_string() + ": " + ec.message();
        }
        return false;
    }
    return true;
}

} // namespace tg::game
