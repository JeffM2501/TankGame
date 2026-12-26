#pragma once

// The seasonal DM list (Phase 9 milestone 5): on a server with accounts, a
// player may DM anyone on the server, in any room, who has messaged them this
// season. The server keeps who messaged whom, by account id, and starts over
// when the central service names a new season. Kept in a file across restarts.

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>

namespace tg::game
{

struct DmContacts
{
    std::string season;                                       // "2026-Q4"; empty until known
    std::map<std::int64_t, std::set<std::int64_t>> heardFrom; // account -> accounts that messaged it

    [[nodiscard]] bool MayMessage(std::int64_t from, std::int64_t to) const
    {
        const auto it = heardFrom.find(from);
        return it != heardFrom.end() && it->second.contains(to);
    }
    // `from` messaged `to`: `to` may now message `from` anywhere. True if new.
    bool Record(std::int64_t from, std::int64_t to)
    {
        return heardFrom[to].insert(from).second;
    }
    // A new season empties the list. True if anything changed.
    bool SetSeason(const std::string& id);

    bool operator==(const DmContacts&) const = default;
};

// {"season": "2026-Q4", "heard_from": {"12": [3, 7]}}. Missing file: empty.
[[nodiscard]] std::optional<DmContacts> LoadDmContacts(const std::filesystem::path& file, std::string* error);
bool SaveDmContacts(const std::filesystem::path& file, const DmContacts& contacts, std::string* error);

} // namespace tg::game
