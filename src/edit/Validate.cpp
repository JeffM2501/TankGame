#include "edit/Validate.h"

#include "edit/EntityFields.h"
#include "sim/MapBinary.h"

#include <cctype>
#include <cmath>
#include <format>

namespace tg::edit
{

namespace
{

// The number after `marker` at `at`, if any.
std::optional<std::size_t> NumberAfter(const std::string& text, std::size_t at)
{
    std::size_t end = at;
    while (end < text.size() && std::isdigit(static_cast<unsigned char>(text[end])))
    {
        ++end;
    }
    if (end == at || end - at > 9)
    {
        return std::nullopt;
    }
    return static_cast<std::size_t>(std::stoul(text.substr(at, end - at)));
}

} // namespace

std::optional<std::size_t> ErrorSource(const MapDocument& doc, const Scene& failed, const std::string& error)
{
    // Loading: "entity #N (name): ..." names the file entity.
    if (error.rfind("entity #", 0) == 0)
    {
        if (const auto n = NumberAfter(error, 8); n && *n < doc.EntityCount())
        {
            return n;
        }
    }
    // Checking the loaded map: "map: entity #N" counts loaded entities; "map: entity 'name'" names one.
    const std::string marker = "map: entity ";
    if (error.rfind(marker, 0) != 0)
    {
        return std::nullopt;
    }
    const std::size_t at = marker.size();
    if (at < error.size() && error[at] == '#')
    {
        if (const auto n = NumberAfter(error, at + 1); n && *n < failed.FailedSources().size())
        {
            return failed.FailedSources()[*n];
        }
        return std::nullopt;
    }
    if (at < error.size() && error[at] == '\'')
    {
        const auto close = error.find('\'', at + 1);
        if (close == std::string::npos)
        {
            return std::nullopt;
        }
        std::string name = error.substr(at + 1, close - at - 1);
        // A prefab's piece is "instance/piece": the instance is in the file.
        if (const auto slash = name.find('/'); slash != std::string::npos)
        {
            name = name.substr(0, slash);
        }
        const DocJson& list = doc.Entities();
        for (std::size_t i = 0; i < list.size(); ++i)
        {
            if (DescribeEntity(list[i]).name == name)
            {
                return i;
            }
        }
    }
    return std::nullopt;
}

TeamCounts CountTeams(const sim::Map& map)
{
    TeamCounts counts;
    for (const sim::MapEntity& e : map.entities)
    {
        if (e.spawn && e.spawn->team >= 0 && e.spawn->team < 4)
        {
            ++counts.spawns[e.spawn->team];
        }
        if (e.flag && e.flag->team >= 0 && e.flag->team < 4)
        {
            ++counts.flags[e.flag->team];
        }
    }
    return counts;
}

std::vector<Problem> CheckDocument(const MapDocument& doc, const Scene& scene, const std::string& buildError,
                                   const std::filesystem::path& modelDir, bool prefab)
{
    std::vector<Problem> problems;
    if (!scene.Valid())
    {
        problems.push_back({true, buildError, ErrorSource(doc, scene, buildError)});
        return problems;
    }
    const sim::Map& map = scene.GetMap();

    // What mapc does after loading: the manifest of model files, then compiling and reading back.
    if (!prefab)
    {
        sim::Map copy = map;
        std::string error;
        if (!sim::BuildManifest(copy, modelDir, &error))
        {
            problems.push_back({true, error, std::nullopt});
        }
        else if (!sim::LoadCompiledMap(sim::EncodeMap(copy), &error))
        {
            problems.push_back({true, "does not compile: " + error, std::nullopt});
        }
    }

    // Warnings: things that load but play badly.
    const glm::vec2 half = map.size * 0.5f;
    const DocJson& list = doc.Entities();
    for (std::size_t i = 0; i < list.size() && !prefab; ++i)
    {
        const EntityInfo info = DescribeEntity(list[i]);
        if (std::abs(info.x) > half.x + 0.01 || std::abs(info.z) > half.y + 0.01)
        {
            problems.push_back(
                {false, (info.name.empty() ? "an entity" : "'" + info.name + "'") + " is outside the playable area",
                 i});
        }
    }
    if (!prefab)
    {
        const TeamCounts teams = CountTeams(map);
        int spawns = 0;
        for (const int n : teams.spawns)
        {
            spawns += n;
        }
        if (spawns == 0)
        {
            problems.push_back({false, "no spawn points: every tank starts at the centre", std::nullopt});
        }
        static const char* const TEAM_NAMES[] = {"red", "blue", "green", "yellow"};
        for (int t = 0; t < 4; ++t)
        {
            if (teams.flags[t] > 1)
            {
                problems.push_back({false,
                                    std::format("{} flags for team {} ({}): capture the flag uses one", teams.flags[t],
                                                t, TEAM_NAMES[t]),
                                    std::nullopt});
            }
            if (teams.flags[t] > 0 && teams.spawns[t] == 0)
            {
                problems.push_back({false, std::format("team {} ({}) has a flag but no spawn points", t, TEAM_NAMES[t]),
                                    std::nullopt});
            }
        }
    }
    return problems;
}

} // namespace tg::edit
