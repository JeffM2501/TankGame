#include "game/RoomManager.h"

#include "core/Json.h"
#include "core/Log.h"
#include "game/Content.h"
#include "game/Protocol.h"
#include "net/Net.h"
#include "net/Messages.h"
#include "script/Graph.h"
#include "script/Program.h"
#include "sim/RoomScripts.h"
#include "sim/SimConfig.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <limits>
#include <chrono>
#include <cmath>
#include <format>
#include <stdexcept>

namespace tg::game
{

namespace
{

// Each file's last write time (the earliest time for a missing one).
std::vector<std::filesystem::file_time_type> FileTimes(const std::vector<std::filesystem::path>& files)
{
    std::vector<std::filesystem::file_time_type> times;
    for (const auto& f : files)
    {
        std::error_code ec;
        const auto t = std::filesystem::last_write_time(f, ec);
        times.push_back(ec ? std::filesystem::file_time_type::min() : t);
    }
    return times;
}

constexpr const char* TOO_QUICKLY = "you're doing that too quickly: wait a moment";
constexpr int MAX_OVER_BUDGET = 600;        // messages over budget before a client is dropped
constexpr std::uint64_t HELLO_SECONDS = 10; // from connecting to its Hello
constexpr std::uint64_t SILENT_SECONDS =
    150; // a running game sends inputs all the time (longer than a room's loadTimeout)

std::string LimitText(int score, float seconds)
{
    const std::string scoreText = score == 0 ? std::string("none") : std::to_string(score);
    const std::string timeText =
        seconds == 0.0f ? std::string("none")
                        : std::format("{}:{:02}", static_cast<int>(seconds) / 60, static_cast<int>(seconds) % 60);
    return "score limit " + scoreText + ", time limit " + timeText;
}

RoomSpec ParseRoomSpec(const Json& j)
{
    RoomSpec spec;
    spec.name = JsonGetOr<std::string>(j, "name", "");
    spec.map = JsonGetOr<std::string>(j, "map", spec.map);
    if (const auto m = j.find("mode"); m != j.end())
    {
        const auto mode = sim::ParseMode(m->get<std::string>());
        if (!mode || *mode == sim::GameMode::LOBBY)
        {
            throw std::runtime_error("unknown mode '" + m->get<std::string>() + "' (ffa, tdm or ctf)");
        }
        spec.mode = *mode;
    }
    spec.teams = JsonGetOr(j, "teams", 0);
    spec.friendlyFire = JsonGetOr(j, "friendlyFire", false);
    if (j.contains("scoreLimit"))
    {
        spec.scoreLimit = std::max(0, j.at("scoreLimit").get<int>());
    }
    if (j.contains("timeLimit"))
    {
        spec.timeLimit = std::max(0.0f, j.at("timeLimit").get<float>()) * 60.0f;
    }
    spec.bots = std::clamp(JsonGetOr(j, "bots", 0), 0, sim::MAX_PLAYERS_PER_ROOM);
    // One place stays free, so a room that is only filled up never looks full.
    spec.minPlayers = std::clamp(JsonGetOr(j, "minPlayers", 0), 0, sim::MAX_PLAYERS_PER_ROOM - 1);
    spec.botLoadout = JsonGetOr<std::string>(j, "botLoadout", "");
    if (const auto s = j.find("botSkill"); s != j.end())
    {
        const auto skill = ParseBotSkill(s->get<std::string>());
        if (!skill)
        {
            throw std::runtime_error("unknown bot skill '" + s->get<std::string>() + "' (easy, normal or hard)");
        }
        spec.botSkill = *skill;
    }
    if (const auto s = j.find("scripts"); s != j.end())
    {
        spec.scripts = s->get<std::vector<std::string>>();
    }
    if (const auto w = j.find("weapons"); w != j.end())
    {
        spec.weapons = sim::ParseWeaponOverrides(*w);
    }
    return spec;
}

} // namespace

bool IsValidRoomName(std::string_view name)
{
    return !name.empty() && name.size() <= net::MAX_ROOM_NAME_LENGTH &&
           CleanText(name, net::MAX_ROOM_NAME_LENGTH, net::MAX_ROOM_NAME_LENGTH) == name;
}

std::optional<ServerConfig> LoadServerConfig(const std::filesystem::path& file, std::string* error)
{
    const auto json = LoadJsonFile(file, error);
    if (!json)
    {
        return std::nullopt;
    }
    ServerConfig config;
    std::string where = "server config";
    try
    {
        config.contentBytesPerSecond =
            static_cast<std::uint32_t>(std::max(1, JsonGetOr(*json, "contentRate", 256))) * 1024;
        if (const auto l = json->find("lobby"); l != json->end())
        {
            where = "lobby";
            config.lobby = ParseRoomSpec(*l);
        }
        config.landing = JsonGetOr<std::string>(*json, "landing", "");
        if (const auto rooms = json->find("rooms"); rooms != json->end())
        {
            for (std::size_t i = 0; i < rooms->size(); ++i)
            {
                where = "room " + std::to_string(i + 1);
                config.rooms.push_back(ParseRoomSpec(rooms->at(i)));
            }
        }
        if (const auto p = json->find("playerRooms"); p != json->end())
        {
            where = "playerRooms";
            PlayerRoomRules& rules = config.playerRooms;
            if (p->is_boolean())
            {
                rules.enabled = p->get<bool>();
            }
            else
            {
                rules.maps = JsonGetOr(*p, "maps", rules.maps);
                if (const auto m = p->find("modes"); m != p->end())
                {
                    rules.modes.clear();
                    for (const std::string& id : m->get<std::vector<std::string>>())
                    {
                        const auto mode = sim::ParseMode(id);
                        if (!mode || *mode == sim::GameMode::LOBBY)
                        {
                            throw std::runtime_error("unknown mode '" + id + "' (ffa, tdm or ctf)");
                        }
                        rules.modes.push_back(*mode);
                    }
                }
                rules.scripts = JsonGetOr(*p, "scripts", rules.scripts);
                rules.maxBots = std::clamp(JsonGetOr(*p, "maxBots", rules.maxBots), 0, sim::MAX_PLAYERS_PER_ROOM - 1);
                rules.maxScoreLimit = std::max(0, JsonGetOr(*p, "maxScoreLimit", rules.maxScoreLimit));
                rules.maxTimeLimit = std::max(0.0f, JsonGetOr(*p, "maxTimeLimit", rules.maxTimeLimit / 60.0f)) * 60.0f;
                rules.maxRooms = JsonGetOr(*p, "maxRooms", rules.maxRooms);
                rules.perPlayer = JsonGetOr(*p, "perPlayer", rules.perPlayer);
                rules.closeAfter = std::max(1.0f, JsonGetOr(*p, "closeAfter", rules.closeAfter));
            }
        }
    }
    catch (const std::exception& e)
    {
        if (error)
        {
            *error = file.generic_string() + ": " + where + ": " + e.what();
        }
        return std::nullopt;
    }
    return config;
}

// ---------------------------------------------------------------------------

std::unique_ptr<HostedRoom> HostedRoom::Build(const sim::Defs& defs, const std::filesystem::path& dataDir,
                                              const RoomSpec& spec, std::uint32_t contentBytesPerSecond,
                                              std::string* error)
{
    auto fail = [&](const std::string& why) -> std::unique_ptr<HostedRoom>
    {
        if (error)
        {
            *error = "room '" + spec.name + "': " + why;
        }
        return nullptr;
    };
    std::unique_ptr<HostedRoom> hosted(new HostedRoom);
    hosted->m_name = spec.name;
    auto& lines = hosted->m_description;

    // A JSON map is compiled here; a .tgmap file is already compiled.
    std::string why;
    const std::filesystem::path mapPath = sim::ResolveMapPath(dataDir, spec.map);
    auto compiled = sim::LoadMap(mapPath, &why);
    if (!compiled)
    {
        return fail(why);
    }
    // Changed weapons need Defs of the room's own; otherwise it shares the server's.
    if (!spec.weapons.empty())
    {
        hosted->m_defs = std::make_unique<sim::Defs>(defs);
        if (why = sim::ApplyWeaponOverrides(*hosted->m_defs, spec.weapons); !why.empty())
        {
            return fail(why);
        }
        std::string line = "weapons:";
        for (const sim::WeaponOverride& w : spec.weapons)
        {
            line += std::format("{} {} {} {}", &w == &spec.weapons.front() ? "" : ",", w.weapon, w.field, w.value);
        }
        lines.push_back(std::move(line));
    }
    const sim::Defs& roomDefs = hosted->m_defs ? *hosted->m_defs : defs;
    const auto contentHash = HashGameContent(dataDir, defs, *compiled);
    if (!contentHash)
    {
        return fail("cannot hash game content");
    }
    // What clients may download: the compiled map, the models it places and the tank kit.
    const auto modelDir =
        mapPath.extension() == sim::COMPILED_MAP_EXTENSION ? dataDir / "models" : sim::ModelDirForMap(mapPath);
    const std::vector<std::string> tankModels = defs.visuals.ModelNames();
    auto content =
        BuildContentPackage(*compiled, mapPath.stem().string(), modelDir, &why, tankModels, dataDir / "models");
    if (!content)
    {
        return fail(why);
    }
    hosted->m_compiled = std::move(*compiled);
    hosted->m_spec = spec;
    hosted->m_mapFile = mapPath;
    hosted->m_watched = {mapPath, script::ScriptPath(dataDir, "maps/" + mapPath.stem().string())};
    const sim::Map& map = hosted->m_compiled.map;
    lines.push_back(std::format("content: map {} bytes + {} model{}, {} KB in all, hash {}",
                                hosted->m_compiled.bytes.size(), map.assets.size(), map.assets.size() == 1 ? "" : "s",
                                (content->TotalBytes() + 1023) / 1024, hosted->m_compiled.hash.ToHex().substr(0, 16)));

    // Mode and teams: free-for-all and the lobby have one team, the team modes 2-4.
    const sim::GameMode mode =
        spec.mode.value_or(spec.teams == 1 ? sim::GameMode::FREE_FOR_ALL : sim::GameMode::TEAM_DEATHMATCH);
    const bool oneTeam = mode == sim::GameMode::FREE_FOR_ALL || mode == sim::GameMode::LOBBY;
    const int teams = oneTeam ? 1 : (spec.teams == 0 ? 2 : spec.teams);
    if (!oneTeam && (teams < 2 || teams > sim::MAX_TEAMS))
    {
        return fail(std::string(sim::ModeName(mode)) + " needs 2-4 teams");
    }
    if (const std::string bad = CheckMapForMode(map, mode, teams); !bad.empty())
    {
        return fail(bad);
    }
    const sim::ModeLimits& limits = defs.match.DefaultsFor(mode);

    RoomConfig config;
    config.name = spec.name;
    config.weapons = spec.weapons;
    config.mapName = mapPath.stem().string();
    config.contentHash = *contentHash;
    config.content = std::make_shared<const ContentPackage>(std::move(*content));
    config.contentBytesPerSecond = contentBytesPerSecond;
    config.teams = teams;
    config.friendlyFire = spec.friendlyFire;
    config.mode = mode;
    config.botSkill = spec.botSkill;
    config.scoreLimit = spec.scoreLimit.value_or(limits.scoreLimit);
    config.timeLimit = spec.timeLimit.value_or(limits.timeLimit);
    const auto scripts = sim::LoadRoomScripts(dataDir, map, mapPath.stem().string(), spec.scripts, &why);
    if (!scripts)
    {
        return fail(why);
    }
    lines.push_back(std::format("rules: '{}' script (mode)", defs.modeScripts[static_cast<std::size_t>(mode)]->name));
    for (const sim::RoomScript& s : *scripts)
    {
        lines.push_back(std::format("script '{}' ({}): {}", s.name, sim::LayerName(s.layer), s.file.generic_string()));
        for (const std::string& w : s.warnings)
        {
            lines.push_back("  warning: " + w);
        }
    }
    config.scripts = sim::ProgramsOf(*scripts);
    for (const sim::RoomScript& s : *scripts)
    {
        std::vector<std::filesystem::path> files = s.imports;
        files.insert(files.begin(), s.file);
        for (const auto& file : files)
        {
            if (std::find(hosted->m_watched.begin(), hosted->m_watched.end(), file) == hosted->m_watched.end())
            {
                hosted->m_watched.push_back(file);
            }
        }
    }
    // Bots cycle through the role presets and starter builds unless told otherwise.
    std::vector<std::string> builds;
    if (!spec.botLoadout.empty())
    {
        builds.push_back(spec.botLoadout);
    }
    else
    {
        for (const auto& [id, preset] : defs.presets)
        {
            builds.push_back(id);
        }
        for (const auto& [id, chassis] : defs.chassis)
        {
            builds.push_back(id);
        }
    }
    config.minPlayers = spec.minPlayers;
    config.fillBuilds = builds;
    hosted->m_stamp = hosted->m_seenStamp = FileTimes(hosted->m_watched);
    hosted->m_room = std::make_unique<ServerRoom>(roomDefs, map, std::move(config));
    ServerRoom& room = *hosted->m_room;
    if (room.GetConfig().mode == sim::GameMode::CAPTURE_THE_FLAG && room.GetWorld().Flags().size() < 2)
    {
        return fail("map '" + map.name + "' has no team flags for capture the flag");
    }

    if (spec.minPlayers > 0 && spec.bots == 0 && !defs.presets.contains(builds.front()) &&
        !defs.FindChassis(builds.front()))
    {
        return fail("could not add a bot with loadout '" + builds.front() + "'");
    }
    for (int i = 0; i < spec.bots && !builds.empty(); ++i)
    {
        const std::string& build = builds[static_cast<std::size_t>(i) % builds.size()];
        if (room.AddBot(build) == 0)
        {
            return fail("could not add a bot with loadout '" + build + "'");
        }
    }
    lines.push_back(std::format("map '{}' by {} ({}): {} solids, {} targets, {} pickups, {} flags, {} bot{}{}",
                                map.name, map.author, map.license, room.GetWorld().Solids().size(),
                                room.GetWorld().Targets().size(), room.GetWorld().Pickups().size(),
                                room.GetWorld().Flags().size(), spec.bots, spec.bots == 1 ? "" : "s",
                                spec.bots > 0 ? std::string(" (") + BotSkillName(spec.botSkill) + ")" : ""));
    lines.push_back(std::format("{}, {} team{}{}; {}", sim::ModeName(mode), teams, teams == 1 ? "" : "s",
                                spec.friendlyFire ? ", friendly fire" : "",
                                LimitText(room.GetConfig().scoreLimit, room.GetConfig().timeLimit)));
    if (spec.minPlayers > 0)
    {
        lines.push_back(std::format("bots fill it up to {} while anyone is playing", spec.minPlayers));
    }
    return hosted;
}

// ---------------------------------------------------------------------------

RoomManager::RoomManager(const sim::Defs& defs, std::filesystem::path dataDir, std::size_t workers)
    : m_defs(defs), m_dataDir(std::move(dataDir)), m_pool(workers)
{
}

RoomManager::~RoomManager()
{
    for (PendingRoom& p : m_pending)
    {
        if (p.result.valid())
        {
            p.result.wait();
        }
    }
}

bool RoomManager::Configure(const ServerConfig& config, std::string* error)
{
    m_contentBytesPerSecond = config.contentBytesPerSecond;
    m_playerRules = config.playerRooms;
    const auto filterFile = m_dataDir / "chat" / "filter.json";
    std::error_code exists;
    if (std::filesystem::exists(filterFile, exists))
    {
        if (!m_filter.Load(filterFile, error))
        {
            return false;
        }
    }
    else
    {
        TG_WARN("no {}: chat is not filtered", filterFile.generic_string());
    }
    if (m_playerRules.maps.empty())
    { // every map that ships
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(m_dataDir / "maps", ec))
        {
            if (entry.path().extension() == ".json")
            {
                m_playerRules.maps.push_back(entry.path().stem().string());
            }
        }
        std::sort(m_playerRules.maps.begin(), m_playerRules.maps.end());
    }
    RoomSpec lobby = config.lobby;
    lobby.name = LOBBY_NAME;
    lobby.mode = sim::GameMode::LOBBY;
    lobby.scoreLimit = 0;
    lobby.timeLimit = 0.0f;
    if (!AddRoom(lobby, error))
    {
        return false;
    }
    for (const RoomSpec& spec : config.rooms)
    {
        if (!AddRoom(spec, error))
        {
            return false;
        }
    }
    if (!config.landing.empty() && !SetLanding(config.landing))
    {
        if (error)
        {
            *error = "landing room '" + config.landing + "' is not one of the rooms";
        }
        return false;
    }
    return true;
}

bool RoomManager::AddRoom(const RoomSpec& spec, std::string* error)
{
    if (!IsValidRoomName(spec.name))
    {
        if (error)
        {
            *error = "room name '" + spec.name + "': 1 to 32 printable characters, no space at either end or doubled";
        }
        return false;
    }
    if (FindRoom(spec.name))
    {
        if (error)
        {
            *error = "two rooms are named '" + spec.name + "'";
        }
        return false;
    }
    auto hosted = HostedRoom::Build(m_defs, m_dataDir, spec, m_contentBytesPerSecond, error);
    if (!hosted)
    {
        return false;
    }
    hosted->m_id = m_nextRoomId++;
    m_rooms.push_back(std::move(hosted));
    return true;
}

bool RoomManager::SetLanding(const std::string& name)
{
    for (std::size_t i = 0; i < m_rooms.size(); ++i)
    {
        if (m_rooms[i]->Name() == name)
        {
            m_landing = i;
            return true;
        }
    }
    return false;
}

HostedRoom* RoomManager::FindRoom(std::string_view name)
{
    for (auto& r : m_rooms)
    {
        if (r->Name() == name)
        {
            return r.get();
        }
    }
    return nullptr;
}

HostedRoom* RoomManager::FindRoom(std::uint32_t id)
{
    const std::size_t index = IndexOf(id);
    return index == NO_ROOM ? nullptr : m_rooms[index].get();
}

std::size_t RoomManager::IndexOf(std::uint32_t roomId) const
{
    for (std::size_t i = 0; i < m_rooms.size(); ++i)
    {
        if (m_rooms[i]->Id() == roomId)
        {
            return i;
        }
    }
    return NO_ROOM;
}

const HostedRoom* RoomManager::RoomOf(std::uint32_t clientId) const
{
    const auto it = m_clients.find(clientId);
    return it == m_clients.end() || it->second.room == NO_ROOM ? nullptr : m_rooms[it->second.room].get();
}

net::RoomList RoomManager::GetRoomList(std::uint32_t clientId) const
{
    net::RoomList list;
    if (m_playerRules.enabled)
    {
        net::PlayerRoomOffer& o = list.offer;
        o.enabled = true;
        o.maps = m_playerRules.maps;
        for (const sim::GameMode mode : m_playerRules.modes)
        {
            o.modes.push_back(static_cast<std::uint8_t>(mode));
        }
        o.scripts = m_playerRules.scripts;
        o.maxBots = static_cast<std::uint8_t>(std::clamp(m_playerRules.maxBots, 0, 255));
        o.maxScoreLimit = static_cast<std::uint16_t>(std::clamp(m_playerRules.maxScoreLimit, 0, 65535));
        o.maxTimeLimit = m_playerRules.maxTimeLimit;
    }
    if (const HostedRoom* mine = RoomOf(clientId))
    {
        list.yourRoom = mine->Id();
    }
    for (const auto& r : m_rooms)
    {
        const ServerRoom& room = r->GetRoom();
        const sim::World& world = room.GetWorld();
        net::RoomInfo info;
        info.id = r->Id();
        info.name = r->Name();
        info.mapName = room.GetConfig().mapName;
        info.mode = static_cast<std::uint8_t>(room.GetConfig().mode);
        info.teams = static_cast<std::uint8_t>(std::clamp(room.GetConfig().teams, 1, 255));
        info.players = static_cast<std::uint8_t>(std::min<std::size_t>(room.PlayerCount(), 255));
        info.bots = static_cast<std::uint8_t>(std::min<std::size_t>(room.BotCount(), 255));
        info.maxPlayers = static_cast<std::uint8_t>(sim::MAX_PLAYERS_PER_ROOM);
        info.scoreLimit = static_cast<std::uint16_t>(std::clamp(room.GetConfig().scoreLimit, 0, 65535));
        info.timeLimit = room.GetConfig().timeLimit;
        info.elapsed = std::floor(world.Match().elapsed); // whole seconds: the list changes at most once a second
        info.intermission = world.Match().phase == sim::MatchPhase::INTERMISSION;
        info.permanent = r->Permanent();
        if (room.GetConfig().mode == sim::GameMode::LOBBY)
        {
        }
        else if (room.GetConfig().teams > 1)
        {
            for (int t = 0; t < room.GetConfig().teams; ++t)
            {
                info.scores.push_back(world.Match().teamScores[static_cast<std::size_t>(t)]);
            }
        }
        else
        {
            int best = 0;
            for (const sim::Tank& t : world.Tanks())
            {
                best = std::max(best, t.score);
            }
            info.scores.push_back(best);
        }
        list.rooms.push_back(std::move(info));
    }
    return list;
}

std::size_t RoomManager::PlayerCount() const
{
    std::size_t n = 0;
    for (const auto& r : m_rooms)
    {
        n += r->GetRoom().PlayerCount();
    }
    return n;
}

void RoomManager::OnConnect(std::uint32_t clientId, const net::PublicKey& connectionKey, std::uint32_t address)
{
    Client client;
    client.connectionKey = connectionKey;
    client.address = address;
    client.lastHeard = m_ticks;
    m_clients[clientId] = std::move(client);
}

void RoomManager::SetLink(std::uint32_t clientId, const LinkState& link)
{
    const auto it = m_clients.find(clientId);
    if (it != m_clients.end() && it->second.room != NO_ROOM)
    {
        m_rooms[it->second.room]->GetRoom().SetLink(clientId, link);
    }
}

void RoomManager::LeaveRoomForGood(std::uint32_t clientId, Client& client)
{
    if (client.room == NO_ROOM)
    {
        return;
    }
    const std::size_t from = std::exchange(client.room, NO_ROOM);
    m_rooms[from]->GetRoom().OnDisconnect(clientId);
    if (std::exchange(client.announced, false))
    {
        Announce(from, client.hello.playerName + " left the server");
    }
}

void RoomManager::DropClient(std::uint32_t clientId, Client& client, const std::string& reason)
{
    if (client.leaving)
    {
        return;
    }
    m_outgoing.push_back({clientId, net::Encode(net::Reject{reason}), true, true});
    client.leaving = true;
    LeaveRoomForGood(clientId, client);
    client.accountId = 0;
    client.ticketId = {};
    client.subscribed = false;
}

bool RoomManager::WithinBudget(std::uint32_t clientId, Client& client, std::size_t bytes)
{
    if (client.messages.Take(m_ticks, 1.0) && client.bytes.Take(m_ticks, static_cast<double>(bytes)))
    {
        return true;
    }
    if (++client.overBudget > MAX_OVER_BUDGET)
    {
        TG_WARN("client {} dropped: flooding the server", clientId);
        DropClient(clientId, client, "sending too much to the server");
    }
    return false;
}

void RoomManager::CheckClients()
{
    constexpr auto SECOND = static_cast<std::uint64_t>(sim::TICK_RATE);
    for (auto& [id, client] : m_clients)
    {
        if (client.leaving)
        {
            continue;
        }
        client.overBudget = std::max(0, client.overBudget - MAX_OVER_BUDGET / 10);
        if (!client.nextBlockList.empty() && client.blockLists.Take(m_ticks))
        {
            if (const auto list = net::DecodeBlockList(client.nextBlockList))
            {
                client.blocked = std::set<std::int64_t>(list->accounts.begin(), list->accounts.end());
            }
            client.nextBlockList.clear();
        }
        const std::uint64_t silent = (m_ticks - client.lastHeard) / SECOND;
        if (client.room == NO_ROOM && silent >= HELLO_SECONDS)
        {
            TG_WARN("client {} dropped: no hello in {} s", id, silent);
            DropClient(id, client, "no hello in time");
        }
        else if (silent >= SILENT_SECONDS)
        {
            TG_WARN("client {} ({}) dropped: nothing heard for {} s", id, client.hello.playerName, silent);
            DropClient(id, client, "nothing heard from your game for a while");
        }
    }
}

void RoomManager::RequireTickets(net::TicketChecker* checker, std::function<std::int64_t()> now)
{
    m_tickets = checker;
    m_now = now ? std::move(now) : []
    {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    };
}

std::int64_t RoomManager::AccountOf(std::uint32_t clientId) const
{
    const auto it = m_clients.find(clientId);
    return it == m_clients.end() ? 0 : it->second.accountId;
}

void RoomManager::OnDisconnect(std::uint32_t clientId)
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end())
    {
        return;
    }
    LeaveRoomForGood(clientId, it->second);
    m_clients.erase(it);
}

void RoomManager::Refuse(std::uint32_t clientId, std::uint32_t roomId, const std::string& reason)
{
    net::RoomResult result;
    result.status = net::RoomResult::Status::REFUSED;
    result.roomId = roomId;
    result.reason = reason;
    m_outgoing.push_back({clientId, net::Encode(result), true, false});
}

void RoomManager::SendList(std::uint32_t clientId, Client& client, bool onlyIfChanged)
{
    net::RoomList list = GetRoomList(clientId);
    if (onlyIfChanged && client.lastList && *client.lastList == list)
    {
        return;
    }
    m_outgoing.push_back({clientId, net::Encode(list), true, false});
    client.lastList = std::move(list);
}

void RoomManager::HandleRoomPacket(std::uint32_t clientId, Client& client, std::span<const std::uint8_t> bytes)
{
    switch (net::PeekType(bytes).value_or(net::MessageType{}))
    {
    case net::MessageType::ROOM_LIST_REQUEST:
        if (const auto request = net::DecodeRoomListRequest(bytes))
        {
            client.subscribed = request->subscribe;
            if (client.lists.Take(m_ticks))
            {
                SendList(clientId, client, false);
            }
        }
        break;
    case net::MessageType::JOIN_ROOM:
        if (const auto join = net::DecodeJoinRoom(bytes))
        {
            const std::size_t to = IndexOf(join->roomId);
            if (!client.moves.Take(m_ticks))
            {
                Refuse(clientId, join->roomId, TOO_QUICKLY);
            }
            else if (to == NO_ROOM)
            {
                Refuse(clientId, join->roomId, "that room is gone");
            }
            else
            {
                MoveClient(clientId, client, to);
            }
        }
        break;
    case net::MessageType::LEAVE_ROOM:
        if (!net::DecodeLeaveRoom(bytes))
        {
            break;
        }
        if (client.moves.Take(m_ticks))
        {
            MoveClient(clientId, client, 0);
        }
        else
        {
            Refuse(clientId, m_rooms[0]->Id(), TOO_QUICKLY);
        }
        break;
    case net::MessageType::CREATE_ROOM:
        if (const auto request = net::DecodeCreateRoom(bytes))
        {
            if (client.moves.Take(m_ticks))
            {
                CreateRoom(clientId, client, *request);
            }
            else
            {
                Refuse(clientId, 0, TOO_QUICKLY);
            }
        }
        break;
    default:
        break;
    }
}

std::string RoomManager::CheckPlayerRoom(std::uint32_t clientId, const Client& client, const RoomSpec& spec) const
{
    const PlayerRoomRules& rules = m_playerRules;
    if (!rules.enabled)
    {
        return "this server doesn't let players open rooms";
    }
    if (!IsValidRoomName(spec.name))
    {
        return "a room name is 1 to 32 printable characters, no space at either end or doubled";
    }
    if (m_filter.Apply(spec.name).filtered)
    {
        return "that room name isn't allowed here";
    }
    for (const auto& r : m_rooms)
    {
        if (SameName(r->Name(), spec.name))
        {
            return "there is already a room named " + r->Name();
        }
    }
    for (const PendingRoom& p : m_pending)
    {
        if (SameName(p.name, spec.name))
        {
            return "there is already a room named " + p.name;
        }
    }
    // Whose room it is: the player's account, so that connecting again
    // doesn't get them more. Without accounts, this connection's, and those
    // left behind by connections from the same address that are gone.
    const auto theirs = [&](std::uint32_t owner, std::int64_t account, std::uint32_t address)
    {
        if (owner == clientId || (client.accountId != 0 && account == client.accountId))
        {
            return true;
        }
        const auto it = m_clients.find(owner);
        return account == 0 && client.address != 0 && address == client.address &&
               (it == m_clients.end() || it->second.leaving);
    };
    std::size_t open = 0, mine = 0;
    for (const auto& r : m_rooms)
    {
        if (!r->Permanent())
        {
            ++open;
            if (theirs(r->Owner(), r->m_ownerAccount, r->m_ownerAddress))
            {
                ++mine;
            }
        }
    }
    for (const PendingRoom& p : m_pending)
    {
        ++open;
        if (theirs(p.owner, p.account, p.address))
        {
            ++mine;
        }
    }
    if (open >= rules.maxRooms)
    {
        return "the server has as many player rooms as it allows";
    }
    if (mine >= rules.perPlayer)
    {
        return rules.perPlayer == 1 ? "you already have a room open" : "you have as many rooms open as you may";
    }
    if (std::find(rules.maps.begin(), rules.maps.end(), spec.map) == rules.maps.end())
    {
        return "map '" + spec.map + "' isn't offered here";
    }
    if (!spec.mode || std::find(rules.modes.begin(), rules.modes.end(), *spec.mode) == rules.modes.end())
    {
        return "that mode isn't offered here";
    }
    if (spec.teams < 0 || spec.teams > sim::MAX_TEAMS)
    {
        return std::format("teams: 0 to {}", sim::MAX_TEAMS);
    }
    if (spec.bots < 0 || spec.bots > rules.maxBots)
    {
        return std::format("at most {} bot{}", rules.maxBots, rules.maxBots == 1 ? "" : "s");
    }
    if (spec.scoreLimit && (*spec.scoreLimit < 0 || *spec.scoreLimit > rules.maxScoreLimit))
    {
        return std::format("score limit: 0 to {}", rules.maxScoreLimit);
    }
    if (spec.timeLimit && (*spec.timeLimit < 0.0f || *spec.timeLimit > rules.maxTimeLimit))
    {
        return std::format("time limit: up to {} minutes", static_cast<int>(rules.maxTimeLimit / 60.0f));
    }
    for (const std::string& s : spec.scripts)
    {
        if (std::find(rules.scripts.begin(), rules.scripts.end(), s) == rules.scripts.end())
        {
            return "script '" + s + "' isn't offered here";
        }
    }
    return {};
}

void RoomManager::CreateRoom(std::uint32_t clientId, Client& client, const net::CreateRoom& request)
{
    if (m_tickets && client.accountId == 0)
    {
        return Refuse(clientId, 0, "sign in to open a room");
    }
    RoomSpec spec;
    spec.name = request.name;
    spec.map = request.map;
    if (request.mode < sim::GAME_MODE_COUNT)
    {
        spec.mode = static_cast<sim::GameMode>(request.mode);
    }
    spec.teams = request.teams;
    spec.friendlyFire = request.friendlyFire;
    if (request.scoreLimit >= 0)
    {
        spec.scoreLimit = request.scoreLimit;
    }
    else if (request.scoreLimit < -1)
    {
        spec.scoreLimit = -1; // refused below
    }
    if (request.timeLimit >= 0.0f)
    {
        spec.timeLimit = request.timeLimit;
    }
    else if (!(request.timeLimit == -1.0f))
    {
        spec.timeLimit = -1.0f; // NaN and the like: refused below
    }
    spec.bots = request.bots;
    spec.botSkill = static_cast<BotSkill>(std::min<int>(request.botSkill, static_cast<int>(BotSkill::HARD)));
    spec.scripts = request.scripts;

    if (const std::string why = CheckPlayerRoom(clientId, client, spec); !why.empty())
    {
        return Refuse(clientId, 0, why);
    }
    if (!client.builds.Take(m_ticks))
    {
        return Refuse(clientId, 0, "you've just opened a room: wait a moment before the next");
    }
    // Loading the map and its content takes a while: off this thread. The
    // build reads only the (read-only) Defs and files, and the result is
    // picked up by OpenBuiltRooms().
    TG_INFO("'{}' is opening room '{}' (client {})", client.hello.playerName, spec.name, clientId);
    PendingRoom pending;
    pending.owner = clientId;
    pending.account = client.accountId;
    pending.address = client.address;
    pending.name = spec.name;
    // Without threads (in a browser), it is built where it is picked up.
#ifdef __EMSCRIPTEN__
    constexpr auto WHERE = std::launch::deferred;
#else
    constexpr auto WHERE = std::launch::async;
#endif
    pending.result = std::async(WHERE,
                                [&defs = m_defs, dataDir = m_dataDir, spec, rate = m_contentBytesPerSecond]
                                {
                                    std::string error;
                                    std::unique_ptr<HostedRoom> hosted;
                                    try
                                    {
                                        hosted = HostedRoom::Build(defs, dataDir, spec, rate, &error);
                                    }
                                    catch (const std::exception& e)
                                    { // it would be thrown at the tick that picks the room up
                                        TG_ERROR("building room '{}': {}", spec.name, e.what());
                                        hosted.reset();
                                        error = "the room could not be built";
                                    }
                                    return std::make_pair(std::move(hosted), std::move(error));
                                });
    m_pending.push_back(std::move(pending));
}

void RoomManager::OpenBuiltRooms(bool wait)
{
    for (std::size_t i = 0; i < m_pending.size();)
    {
        PendingRoom& p = m_pending[i];
        if (!wait && p.result.wait_for(std::chrono::seconds(0)) == std::future_status::timeout)
        {
            ++i;
            continue;
        }
        auto [hosted, error] = p.result.get();
        const std::uint32_t owner = p.owner;
        const std::int64_t account = p.account;
        const std::uint32_t address = p.address;
        const std::string name = p.name;
        m_pending.erase(m_pending.begin() + static_cast<std::ptrdiff_t>(i));
        const auto client = m_clients.find(owner);
        if (client == m_clients.end() || client->second.room == NO_ROOM)
        {
            TG_INFO("room '{}' not opened: its player left first", name);
            continue;
        }
        if (!hosted)
        {
            TG_WARN("'{}' could not open room '{}': {}", client->second.hello.playerName, name, error);
            Refuse(owner, 0, error);
            continue;
        }
        hosted->m_id = m_nextRoomId++;
        hosted->m_owner = owner;
        hosted->m_ownerAccount = account;
        hosted->m_ownerAddress = address;
        TG_INFO("'{}' opened room '{}' (client {})", client->second.hello.playerName, name, owner);
        for (const std::string& line : hosted->Description())
        {
            TG_INFO("  {}", line);
        }
        m_rooms.push_back(std::move(hosted));
        MoveClient(owner, client->second, m_rooms.size() - 1);
    }
}

void RoomManager::FinishBuilds()
{
    OpenBuiltRooms(true);
}

void RoomManager::CloseEmptyRooms()
{
    const auto closeTicks = static_cast<std::uint64_t>(m_playerRules.closeAfter * sim::TICK_RATE);
    for (std::size_t i = m_rooms.size(); i-- > 0;)
    {
        HostedRoom& r = *m_rooms[i];
        if (r.Permanent())
        {
            continue;
        }
        bool occupied = false;
        for (const auto& [id, client] : m_clients)
        {
            occupied = occupied || client.room == i;
        }
        r.m_emptyTicks = occupied ? 0 : r.m_emptyTicks + 1;
        if (r.m_emptyTicks < closeTicks)
        {
            continue;
        }
        TG_INFO("[{}] closed: empty for {:.0f} s", r.Name(), m_playerRules.closeAfter);
        m_rooms.erase(m_rooms.begin() + static_cast<std::ptrdiff_t>(i));
        for (auto& [id, client] : m_clients)
        {
            if (client.room != NO_ROOM && client.room > i)
            {
                --client.room;
            }
        }
        if (m_landing > i)
        {
            --m_landing;
        }
    }
}

void RoomManager::SendIdentity(std::uint32_t clientId, const Client& client)
{
    if (client.room == NO_ROOM)
    {
        return;
    }
    ServerRoom& room = m_rooms[client.room]->GetRoom();
    room.SetAccount(clientId, client.accountId, client.ticketId);
    const auto tier = m_tiers.find(client.accountId);
    room.SetRankTier(clientId, client.accountId != 0 && tier != m_tiers.end() ? tier->second : 0);
}

void RoomManager::SetRankTiers(std::map<std::int64_t, std::uint8_t> tiers)
{
    m_tiers = std::move(tiers);
    for (const auto& [id, client] : m_clients)
    {
        SendIdentity(id, client);
    }
}

std::vector<std::int64_t> RoomManager::Accounts() const
{
    std::vector<std::int64_t> out;
    for (const auto& [id, client] : m_clients)
    {
        if (client.accountId != 0)
        {
            out.push_back(client.accountId);
        }
    }
    return out;
}

std::vector<MatchResult> RoomManager::TakeResults()
{
    std::vector<MatchResult> out;
    for (auto& r : m_rooms)
    {
        for (MatchResult& result : r->GetRoom().TakeResults())
        {
            out.push_back(std::move(result));
        }
    }
    return out;
}

void RoomManager::MoveClient(std::uint32_t clientId, Client& client, std::size_t to)
{
    HostedRoom& target = *m_rooms[to];
    if (to == client.room)
    {
        return Refuse(clientId, target.Id(), "you are already in " + target.Name());
    }
    if (!target.GetRoom().HasRoom())
    {
        return Refuse(clientId, target.Id(), target.Name() + " is full");
    }
    HostedRoom& from = *m_rooms[client.room];
    if (const auto loadout = from.GetRoom().LoadoutOf(clientId))
    {
        client.hello.loadout = ToWire(*loadout);
    }
    TG_INFO("[{}] '{}' moving to '{}' (client {})", from.Name(), client.hello.playerName, target.Name(), clientId);
    net::RoomResult result;
    result.status = net::RoomResult::Status::MOVING;
    result.roomId = target.Id();
    m_outgoing.push_back({clientId, net::Encode(result), true, false});
    from.GetRoom().OnDisconnect(clientId);
    Announce(client.room, client.hello.playerName + " left for " + target.Name());
    // From here on it is as if the client had just connected to the new room.
    client.room = to;
    target.GetRoom().OnConnect(clientId);
    SendIdentity(clientId, client);
    target.GetRoom().OnPacket(clientId, net::Encode(client.hello));
    Announce(to, client.hello.playerName + " joined", clientId);
    client.announced = true;
}

void RoomManager::OnPacket(std::uint32_t clientId, std::span<const std::uint8_t> bytes)
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end() || m_rooms.empty())
    {
        return;
    }
    Client& client = it->second;
    if (client.leaving || !WithinBudget(clientId, client, bytes.size()))
    {
        return;
    }
    if (client.room != NO_ROOM)
    {
        client.lastHeard = m_ticks;
        switch (net::PeekType(bytes).value_or(net::MessageType{}))
        {
        case net::MessageType::ROOM_LIST_REQUEST:
        case net::MessageType::JOIN_ROOM:
        case net::MessageType::LEAVE_ROOM:
        case net::MessageType::CREATE_ROOM:
            HandleRoomPacket(clientId, client, bytes);
            break;
        case net::MessageType::CHAT_SEND:
            HandleChat(clientId, client, bytes);
            break;
        case net::MessageType::BLOCK_LIST:
            if (client.blockLists.Take(m_ticks))
            {
                if (const auto list = net::DecodeBlockList(bytes))
                {
                    client.blocked = std::set<std::int64_t>(list->accounts.begin(), list->accounts.end());
                    client.nextBlockList.clear();
                }
            }
            else
            {
                client.nextBlockList.assign(bytes.begin(), bytes.end()); // the latest counts: read in a moment
            }
            break;
        case net::MessageType::LOADOUT_REQUEST:
            if (client.loadouts.Take(m_ticks))
            {
                m_rooms[client.room]->GetRoom().OnPacket(clientId, bytes);
            }
            else
            {
                net::LoadoutResult result;
                result.status = net::LoadoutResult::Status::REFUSED;
                result.reason = TOO_QUICKLY;
                m_outgoing.push_back({clientId, net::Encode(result), true, false});
            }
            break;
        case net::MessageType::CONTENT_REQUEST:
            if (client.downloads.Take(m_ticks))
            {
                m_rooms[client.room]->GetRoom().OnPacket(clientId, bytes);
            }
            else
            {
                DropClient(clientId, client, "too many content requests");
            }
            break;
        case net::MessageType::REPORT_PLAYER:
            HandleReport(clientId, client, bytes);
            break;
        default:
            m_rooms[client.room]->GetRoom().OnPacket(clientId, bytes);
            break;
        }
        return;
    }
    // Not in a room yet: the Hello says which. Anything else waits for it.
    if (net::PeekType(bytes) != net::MessageType::HELLO)
    {
        return;
    }
    std::size_t index = m_landing;
    auto hello = net::DecodeHello(bytes);
    if (!hello)
    {
        DropClient(clientId, client, "malformed hello");
        return;
    }
    if (hello->protocolVersion != net::PROTOCOL_VERSION)
    {
        DropClient(clientId, client,
                   "protocol " + std::to_string(hello->protocolVersion) + " != server protocol " +
                       std::to_string(net::PROTOCOL_VERSION));
        return;
    }

    // On a server that checks tickets, who the player is comes from the
    // ticket alone; one that fails ends the connection.
    std::optional<net::Ticket> ticket;
    if (m_tickets)
    {
        net::Ticket checked;
        const auto result = m_tickets->Check(hello->ticket, client.connectionKey, m_now(), &checked);
        if (result != net::TicketChecker::Result::OK)
        {
            if (result == net::TicketChecker::Result::UNKNOWN_KEY)
            {
                m_keysWanted = true;
            }
            TG_WARN("client {} rejected: {}", clientId, net::TicketChecker::Describe(result));
            const std::string why =
                hello->ticket.empty() ? "this server needs you to sign in (it checks join tickets)"
                : result == net::TicketChecker::Result::UNKNOWN_KEY
                    ? "the server is catching up with the account service's keys; try again in a moment"
                    : std::string("refused ") + net::TicketChecker::Describe(result) + "; try joining again";
            DropClient(clientId, client, why);
            return;
        }
        if (const Sanction* ban = FindSanction(checked.accountId, true))
        {
            TG_INFO("client {} rejected: account {} is banned", clientId, checked.accountId);
            DropClient(clientId, client, "You are banned " + DescribeUntil(*ban, UnixNow()) + ": " + ban->reason);
            return;
        }
        ticket = std::move(checked);
        // One connection per account: an older one (a dropped game coming back) goes.
        for (auto& [otherId, other] : m_clients)
        {
            if (otherId != clientId && other.accountId == ticket->accountId)
            {
                DropClient(otherId, other, "you joined this server again from somewhere else");
            }
        }
        client.accountId = ticket->accountId;
        client.ticketId = ticket->id;
        hello->playerName = ticket->name;
    }
    if (!hello->room.empty())
    {
        const auto found = std::find_if(m_rooms.begin(), m_rooms.end(),
                                        [&](const auto& r)
                                        {
                                            return r->Name() == hello->room;
                                        });
        if (found == m_rooms.end())
        {
            const std::string asked = CleanText(hello->room, net::MAX_ROOM_NAME_LENGTH, net::MAX_ROOM_NAME_LENGTH);
            TG_WARN("client {} rejected: no room named '{}'", clientId, asked);
            DropClient(clientId, client, "no room named '" + asked + "'");
            return;
        }
        index = static_cast<std::size_t>(found - m_rooms.begin());
    }
    client.room = index;
    ServerRoom& room = m_rooms[index]->GetRoom();
    room.OnConnect(clientId);
    SendIdentity(clientId, client);
    client.hello = *hello;
    client.hello.ticket.clear();
    // Account names were checked by the account service; they are unique
    // there, so here too (no-auth players can't be on this server).
    client.hello.playerName = ticket ? CleanText(ticket->name, net::MAX_PLAYER_NAME_LENGTH, net::MAX_PLAYER_NAME_LENGTH)
                                     : ChooseName(clientId, hello->playerName);
    room.OnPacket(clientId, net::Encode(client.hello));
    const auto members = room.Members();
    if (std::any_of(members.begin(), members.end(),
                    [&](const auto& m)
                    {
                        return m.clientId == clientId;
                    }))
    {
        Announce(index, client.hello.playerName + " joined", clientId);
        client.announced = true;
    }
}

void RoomManager::SetSeason(const std::string& season)
{
    const auto before = m_contacts.season;
    if (m_contacts.SetSeason(season))
    {
        m_contactsChanged = true;
        if (!before.empty())
        {
            TG_INFO("season {} began: the DM contact lists start over", season);
        }
    }
}

std::string RoomManager::NameOf(std::uint32_t clientId) const
{
    const auto it = m_clients.find(clientId);
    return it == m_clients.end() || it->second.room == NO_ROOM ? std::string() : it->second.hello.playerName;
}

std::string RoomManager::ChooseName(std::uint32_t clientId, const std::string& asked) const
{
    std::string name = CleanText(asked, net::MAX_PLAYER_NAME_LENGTH, net::MAX_PLAYER_NAME_LENGTH);
    if (name.empty())
    {
        return name; // the room refuses it
    }
    if (m_filter.Apply(name).filtered)
    {
        name = std::format("Player {}", clientId);
    }
    const auto taken = [&](const std::string& candidate)
    {
        for (const auto& [id, c] : m_clients)
        {
            if (id != clientId && c.room != NO_ROOM && SameName(c.hello.playerName, candidate))
            {
                return true;
            }
        }
        return false;
    };
    const std::string base = name;
    for (int n = 2; taken(name); ++n)
    {
        const std::string suffix = std::format(" {}", n);
        std::string stem = base.substr(0, net::MAX_PLAYER_NAME_LENGTH - suffix.size());
        while (!stem.empty() && (static_cast<unsigned char>(stem.back()) & 0xC0) == 0x80)
        {
            stem.pop_back(); // not half a character
        }
        if (!stem.empty() && static_cast<unsigned char>(stem.back()) >= 0xC0)
        {
            stem.pop_back();
        }
        name = CleanText(stem, net::MAX_PLAYER_NAME_LENGTH, net::MAX_PLAYER_NAME_LENGTH) + suffix;
    }
    return name;
}

void RoomManager::SendChat(std::uint32_t clientId, const net::ChatMessage& message, std::string_view said)
{
    m_outgoing.push_back({clientId, net::Encode(message), true, false});
    if (said.empty() || message.fromClient == clientId)
    {
        return;
    }
    const auto receiver = m_clients.find(clientId);
    const auto sender = m_clients.find(message.fromClient);
    if (receiver == m_clients.end() || sender == m_clients.end() || sender->second.accountId == 0)
    {
        return;
    }
    auto& seen = receiver->second.seen;
    const std::int64_t now = UnixNow();
    seen.push_back({now, sender->second.accountId, message.from,
                    message.channel == net::ChatChannel::TEAM     ? "team"
                    : message.channel == net::ChatChannel::DIRECT ? "dm"
                                                                  : "room",
                    std::string(said)});
    while (seen.size() > MAX_SEEN_LINES || (!seen.empty() && seen.front().at < now - SEEN_SECONDS))
    {
        seen.pop_front();
    }
}

std::int64_t RoomManager::UnixNow() const
{
    if (m_now)
    {
        return m_now();
    }
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

const Sanction* RoomManager::FindSanction(std::int64_t account, bool ban) const
{
    if (account == 0)
    {
        return nullptr;
    }
    const auto it = m_sanctions.find(account);
    if (it == m_sanctions.end())
    {
        return nullptr;
    }
    const auto& s = ban ? it->second.ban : it->second.mute;
    return s && s->Live(UnixNow()) ? &*s : nullptr;
}

void RoomManager::SetSanctions(SanctionMap sanctions)
{
    for (const auto& [account, s] : sanctions)
    {
        const auto before = m_sanctions.find(account);
        const bool wasMuted = before != m_sanctions.end() && before->second.mute;
        if (s.mute && s.mute->Live(UnixNow()) && !wasMuted)
        {
            TG_INFO("account {} is muted by the moderators", account);
        }
    }
    m_sanctions = std::move(sanctions);
    for (auto& [id, client] : m_clients)
    {
        if (client.accountId == 0)
        {
            continue;
        }
        if (const Sanction* ban = FindSanction(client.accountId, true))
        {
            TG_INFO("client {} ({}) dropped: account {} is banned", id, client.hello.playerName, client.accountId);
            DropClient(id, client, "You are banned " + DescribeUntil(*ban, UnixNow()) + ": " + ban->reason);
        }
    }
}

void RoomManager::HandleReport(std::uint32_t clientId, Client& client, std::span<const std::uint8_t> bytes)
{
    const auto request = net::DecodeReportPlayer(bytes);
    if (!request)
    {
        return;
    }
    if (client.accountId == 0)
    {
        return TellClient(clientId, "This server has no accounts, so reports can't reach the moderators: "
                                    "tell its operator instead");
    }
    if (m_ticks < client.nextReport)
    {
        return TellClient(clientId, "You've just sent a report: wait a moment before the next");
    }
    const std::string name = CleanText(request->name, net::MAX_PLAYER_NAME_LENGTH, net::MAX_PLAYER_NAME_LENGTH);
    const auto target = std::find_if(m_clients.begin(), m_clients.end(),
                                     [&](const auto& c)
                                     {
                                         return c.second.room != NO_ROOM && SameName(c.second.hello.playerName, name);
                                     });
    if (target == m_clients.end() || target->second.accountId == 0)
    {
        return TellClient(clientId, "No one named '" + name + "' is on this server");
    }
    if (target->first == clientId)
    {
        return TellClient(clientId, "That's you");
    }
    client.nextReport = m_ticks + 15 * static_cast<std::uint64_t>(sim::TICK_RATE);

    PlayerReport report;
    report.reporter = client.accountId;
    report.reported = target->second.accountId;
    report.category = request->category;
    report.details = CleanText(request->details, net::MAX_REPORT_DETAILS, net::MAX_REPORT_DETAILS);
    for (const SeenLine& line : client.seen)
    {
        if (line.fromAccount == report.reported && line.at >= UnixNow() - SEEN_SECONDS)
        {
            report.chat.push_back(line);
        }
    }
    TG_INFO("{} reported {} ({}, {} chat line{})", client.hello.playerName, target->second.hello.playerName,
            net::ReportCategoryId(report.category), report.chat.size(), report.chat.size() == 1 ? "" : "s");
    m_reports.push_back(std::move(report));
    TellClient(clientId, "Thanks: your report about " + target->second.hello.playerName +
                             " went to the moderators, with their recent chat that you saw");
}

void RoomManager::TellClient(std::uint32_t clientId, const std::string& text)
{
    net::ChatMessage line;
    line.channel = net::ChatChannel::SYSTEM;
    line.text = text;
    SendChat(clientId, line);
}

void RoomManager::Announce(std::size_t room, const std::string& text, std::uint32_t except)
{
    if (room >= m_rooms.size())
    {
        return;
    }
    for (const ServerRoom::Member& m : m_rooms[room]->GetRoom().Members())
    {
        if (m.clientId != except)
        {
            TellClient(m.clientId, text);
        }
    }
}

void RoomManager::HandleChat(std::uint32_t clientId, Client& client, std::span<const std::uint8_t> bytes)
{
    const auto request = net::DecodeChatSend(bytes);
    if (!request)
    {
        return;
    }
    const std::string text = CleanText(request->text, net::MAX_CHAT_LENGTH, net::MAX_CHAT_BYTES);
    if (text.empty())
    {
        return;
    }
    if (const Sanction* mute = FindSanction(client.accountId, false))
    {
        return TellClient(clientId, "You are muted " + DescribeUntil(*mute, UnixNow()) + ": " + mute->reason);
    }
    if (client.mutedUntil > m_ticks)
    {
        if (client.mutedUntil == std::numeric_limits<std::uint64_t>::max())
        {
            return TellClient(clientId, "You are muted on this server");
        }
        const std::uint64_t perMinute = 60 * static_cast<std::uint64_t>(sim::TICK_RATE);
        const auto minutes = (client.mutedUntil - m_ticks + perMinute - 1) / perMinute;
        return TellClient(clientId,
                          std::format("You are muted for {} more minute{}", minutes, minutes == 1 ? "" : "s"));
    }
    if (!client.chat.Take(m_ticks))
    {
        return TellClient(clientId, "You're sending messages too quickly: wait a moment");
    }

    HostedRoom& hosted = *m_rooms[client.room];
    const auto members = hosted.GetRoom().Members();
    const auto self = std::find_if(members.begin(), members.end(),
                                   [&](const auto& m)
                                   {
                                       return m.clientId == clientId;
                                   });
    if (self == members.end())
    {
        return; // not in the room yet (refused)
    }
    // Whether a player blocks this one (by account, on servers with accounts).
    const auto blocksSender = [&](std::uint32_t receiver)
    {
        if (client.accountId == 0 || receiver == clientId)
        {
            return false;
        }
        const auto it = m_clients.find(receiver);
        return it != m_clients.end() && it->second.blocked.contains(client.accountId);
    };
    const ChatFilter::Result filtered = m_filter.Apply(text);
    net::ChatMessage line;
    line.channel = request->channel;
    line.fromClient = clientId;
    line.from = self->name;
    line.team = self->team >= 0 ? static_cast<std::uint8_t>(self->team) : std::uint8_t{255};
    line.text = filtered.text;
    line.filtered = filtered.filtered;

    switch (request->channel)
    {
    case net::ChatChannel::ROOM:
        for (const auto& m : members)
        {
            if (!blocksSender(m.clientId))
            {
                SendChat(m.clientId, line, text);
            }
        }
        TG_CONSOLE("[{}] {}: {}", hosted.Name(), line.from, line.text);
        break;
    case net::ChatChannel::TEAM:
        if (hosted.GetRoom().GetConfig().teams <= 1)
        {
            return TellClient(clientId, "This room has no teams: your message went nowhere");
        }
        if (self->team < 0)
        {
            return TellClient(clientId, "You're not on a team yet");
        }
        for (const auto& m : members)
        {
            if (m.team == self->team && !blocksSender(m.clientId))
            {
                SendChat(m.clientId, line, text);
            }
        }
        TG_CONSOLE("[{}] ({}) {}: {}", hosted.Name(), sim::TeamName(self->team), line.from, line.text);
        break;
    case net::ChatChannel::DIRECT:
    {
        const std::string to = CleanText(request->to, net::MAX_PLAYER_NAME_LENGTH, net::MAX_PLAYER_NAME_LENGTH);
        std::uint32_t targetId = 0;
        std::string targetName;
        if (const auto inRoom = std::find_if(members.begin(), members.end(),
                                             [&](const auto& m)
                                             {
                                                 return SameName(m.name, to);
                                             });
            inRoom != members.end())
        {
            targetId = inRoom->clientId;
            targetName = inRoom->name;
        }
        else if (client.accountId != 0)
        {
            // Elsewhere on the server: someone who has messaged this player this season.
            for (const auto& [id, c] : m_clients)
            {
                if (id != clientId && c.room != NO_ROOM && c.accountId != 0 && SameName(c.hello.playerName, to) &&
                    m_contacts.MayMessage(client.accountId, c.accountId))
                {
                    targetId = id;
                    targetName = c.hello.playerName;
                    break;
                }
            }
        }
        if (targetId == 0)
        {
            return TellClient(clientId, "No one named '" + to + "' in this room" +
                                            (client.accountId != 0
                                                 ? std::string(" (in other rooms you can message those who have "
                                                               "messaged you this season)")
                                                 : std::string()));
        }
        if (targetId == clientId)
        {
            return TellClient(clientId, "That's you");
        }
        const Client& target = m_clients.at(targetId);
        if (client.accountId != 0 && client.blocked.contains(target.accountId))
        {
            return TellClient(clientId, "You've blocked " + targetName + ": unblock them to message them");
        }
        line.to = targetName;
        SendChat(clientId, line);
        if (blocksSender(targetId))
        {
            break; // looks sent; a block isn't revealed
        }
        SendChat(targetId, line, text);
        if (client.accountId != 0 && target.accountId != 0 && m_contacts.Record(client.accountId, target.accountId))
        {
            m_contactsChanged = true;
        }
        TG_CONSOLE("[{}] {} -> {}: {}", hosted.Name(), line.from, line.to, line.text);
        break;
    }
    case net::ChatChannel::SYSTEM:
        break; // DecodeChatSend refuses these
    }
}

std::uint32_t RoomManager::FindClient(std::string_view nameOrId) const
{
    if (nameOrId.size() > 1 && nameOrId.front() == '#')
    {
        std::uint32_t id = 0;
        const auto [ptr, ec] = std::from_chars(nameOrId.data() + 1, nameOrId.data() + nameOrId.size(), id);
        if (ec == std::errc{} && ptr == nameOrId.data() + nameOrId.size() && m_clients.contains(id))
        {
            return id;
        }
        return 0;
    }
    for (const auto& [id, c] : m_clients)
    {
        if (c.room != NO_ROOM && SameName(c.hello.playerName, nameOrId))
        {
            return id;
        }
    }
    return 0;
}

std::vector<std::string> RoomManager::RunCommand(std::string_view line)
{
    // Words, with "quoted names" kept whole.
    std::vector<std::string> words;
    for (std::size_t i = 0; i < line.size();)
    {
        while (i < line.size() && line[i] == ' ')
        {
            ++i;
        }
        if (i >= line.size())
        {
            break;
        }
        std::string word;
        if (line[i] == '"')
        {
            const auto close = line.find('"', i + 1);
            word = std::string(
                line.substr(i + 1, close == std::string_view::npos ? std::string_view::npos : close - i - 1));
            i = close == std::string_view::npos ? line.size() : close + 1;
        }
        else
        {
            const auto space = line.find(' ', i);
            word = std::string(line.substr(i, space == std::string_view::npos ? std::string_view::npos : space - i));
            i = space == std::string_view::npos ? line.size() : space;
        }
        words.push_back(std::move(word));
    }
    if (words.empty())
    {
        return {};
    }
    std::string verb = words[0];
    std::transform(verb.begin(), verb.end(), verb.begin(),
                   [](unsigned char c)
                   {
                       return static_cast<char>(std::tolower(c));
                   });
    const auto rest = [&](std::size_t from)
    {
        std::string out;
        for (std::size_t k = from; k < words.size(); ++k)
        {
            out += (k > from ? " " : "") + words[k];
        }
        return out;
    };

    if (verb == "help" || verb == "?")
    {
        return {"commands: players | say TEXT | kick NAME|#ID [REASON] | mute NAME|#ID [MINUTES] | unmute NAME|#ID | "
                "reload [ROOM] | quit",
                "names with spaces go in quotes: kick \"Some One\""};
    }
    if (verb == "players" || verb == "list")
    {
        std::vector<std::string> out;
        for (const auto& [id, c] : m_clients)
        {
            if (c.room != NO_ROOM)
            {
                out.push_back(std::format("#{} {} in '{}'{}", id, c.hello.playerName, m_rooms[c.room]->Name(),
                                          c.mutedUntil > m_ticks ? " (muted)" : ""));
            }
        }
        if (out.empty())
        {
            out.push_back("no players");
        }
        return out;
    }
    if (verb == "say")
    {
        // The text as typed, not re-joined words.
        const auto at = line.find_first_not_of(' ');
        const std::string text =
            CleanText(line.substr(line.find(' ', at) == std::string_view::npos ? line.size() : line.find(' ', at) + 1),
                      net::MAX_CHAT_LENGTH, net::MAX_CHAT_BYTES);
        if (text.empty())
        {
            return {"say what?"};
        }
        net::ChatMessage msg;
        msg.channel = net::ChatChannel::SYSTEM;
        msg.from = "Server";
        msg.text = text;
        for (const auto& [id, c] : m_clients)
        {
            if (c.room != NO_ROOM)
            {
                SendChat(id, msg);
            }
        }
        return {"[Server] " + text};
    }
    if (verb == "reload")
    {
        // A room built again from its map file; with no name, where newcomers go.
        std::size_t index = m_landing;
        if (words.size() > 1)
        {
            const HostedRoom* named = FindRoom(rest(1));
            if (!named)
            {
                return {"no room called '" + rest(1) + "'"};
            }
            for (std::size_t i = 0; i < m_rooms.size(); ++i)
            {
                if (m_rooms[i].get() == named)
                {
                    index = i;
                }
            }
        }
        if (index >= m_rooms.size())
        {
            return {"no room to reload"};
        }
        const std::string name = m_rooms[index]->Name();
        std::string error;
        if (!ReloadRoom(index, &error))
        {
            return {"'" + name + "' not reloaded: " + error};
        }
        return {"reloaded '" + name + "'"};
    }
    if (verb == "kick" || verb == "mute" || verb == "unmute")
    {
        if (words.size() < 2)
        {
            return {verb + " whom?"};
        }
        const std::uint32_t id = FindClient(words[1]);
        if (id == 0)
        {
            return {"no player '" + words[1] + "' (players lists them)"};
        }
        Client& c = m_clients.at(id);
        const std::string name = c.hello.playerName;
        if (verb == "kick")
        {
            const std::string reason = words.size() > 2 ? "kicked: " + rest(2) : "kicked by the server operator";
            DropClient(id, c, reason);
            return {"kicked " + name};
        }
        if (verb == "unmute")
        {
            c.mutedUntil = 0;
            TellClient(id, "You can chat again");
            return {"unmuted " + name};
        }
        if (words.size() > 2)
        {
            int minutes = 0;
            const auto [ptr, ec] = std::from_chars(words[2].data(), words[2].data() + words[2].size(), minutes);
            if (ec != std::errc{} || minutes <= 0)
            {
                return {"mute NAME [MINUTES]: minutes is a whole number"};
            }
            c.mutedUntil =
                m_ticks + static_cast<std::uint64_t>(minutes) * 60 * static_cast<std::uint64_t>(sim::TICK_RATE);
            TellClient(id, std::format("You've been muted for {} minute{}", minutes, minutes == 1 ? "" : "s"));
            return {std::format("muted {} for {} minute{}", name, minutes, minutes == 1 ? "" : "s")};
        }
        c.mutedUntil = std::numeric_limits<std::uint64_t>::max();
        TellClient(id, "You've been muted on this server");
        return {"muted " + name};
    }
    return {"unknown command '" + words[0] + "' (help lists them)"};
}

bool RoomManager::ReloadRoom(std::size_t index, std::string* error)
{
    if (index >= m_rooms.size())
    {
        if (error)
        {
            *error = "no such room";
        }
        return false;
    }
    HostedRoom& old = *m_rooms[index];
    old.m_stamp = old.m_seenStamp = FileTimes(old.m_watched); // a failed build is tried again on the next save
    auto hosted = HostedRoom::Build(m_defs, m_dataDir, old.m_spec, m_contentBytesPerSecond, error);
    if (!hosted)
    {
        return false;
    }
    hosted->m_id = m_nextRoomId++;
    hosted->m_owner = old.m_owner;
    hosted->m_ownerAccount = old.m_ownerAccount;
    hosted->m_ownerAddress = old.m_ownerAddress;

    // Everyone in the old room leaves it (loadouts kept), the new one takes its
    // place, and they join that as if they had moved rooms.
    std::vector<std::uint32_t> moving;
    for (auto& [id, client] : m_clients)
    {
        if (client.room != index)
        {
            continue;
        }
        if (const auto loadout = old.GetRoom().LoadoutOf(id))
        {
            client.hello.loadout = ToWire(*loadout);
        }
        net::RoomResult result;
        result.status = net::RoomResult::Status::MOVING;
        result.roomId = hosted->Id();
        m_outgoing.push_back({id, net::Encode(result), true, false});
        old.GetRoom().OnDisconnect(id);
        moving.push_back(id);
    }
    // What the old room still had to send goes first (it is about to go).
    for (OutgoingPacket& p : old.GetRoom().TakeOutgoing())
    {
        m_outgoing.push_back(std::move(p));
    }
    TG_INFO("[{}] reloaded from {} ({} player{} moved)", old.Name(), old.m_mapFile.generic_string(), moving.size(),
            moving.size() == 1 ? "" : "s");
    for (const std::string& line : hosted->Description())
    {
        TG_INFO("  {}", line);
    }
    m_rooms[index] = std::move(hosted);
    for (const std::uint32_t id : moving)
    {
        Client& client = m_clients.at(id);
        m_rooms[index]->GetRoom().OnConnect(id);
        SendIdentity(id, client);
        m_rooms[index]->GetRoom().OnPacket(id, net::Encode(client.hello));
    }
    Announce(index, "the map was reloaded");
    return true;
}

void RoomManager::ReloadChangedMaps()
{
    for (std::size_t i = 0; i < m_rooms.size(); ++i)
    {
        HostedRoom& r = *m_rooms[i];
        if (!r.Permanent() || r.m_mapFile.extension() != ".json")
        {
            continue;
        }
        const auto stamp = FileTimes(r.m_watched);
        if (stamp == r.m_stamp)
        {
            continue;
        }
        if (stamp != r.m_seenStamp)
        { // still being written, perhaps: look again next time
            r.m_seenStamp = stamp;
            continue;
        }
        std::string error;
        if (!ReloadRoom(i, &error))
        {
            TG_WARN("[{}] its map or a script changed but does not load; the room carries on as it was: {}", r.Name(),
                    error);
        }
    }
}

void RoomManager::Tick()
{
    OpenBuiltRooms(false);
    if (m_watchMaps && m_ticks % static_cast<std::uint64_t>(sim::TICK_RATE / 2) == 0)
    {
        ReloadChangedMaps();
    }
    m_pool.Run(m_rooms.size(),
               [this](std::size_t i)
               {
                   HostedRoom& r = *m_rooms[i];
                   const auto start = std::chrono::steady_clock::now();
                   r.GetRoom().Tick();
                   r.m_lastTickSeconds =
                       std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
               });
    CloseEmptyRooms();
    ++m_ticks;
    if (m_ticks % static_cast<std::uint64_t>(sim::TICK_RATE) == 0)
    {
        CheckClients();
        for (auto& [id, client] : m_clients)
        {
            if (client.subscribed)
            {
                SendList(id, client, true);
            }
        }
    }
}

std::vector<OutgoingPacket> RoomManager::TakeOutgoing()
{
    std::vector<OutgoingPacket> out = std::exchange(m_outgoing, {});
    for (auto& r : m_rooms)
    {
        for (OutgoingPacket& p : r->GetRoom().TakeOutgoing())
        {
            out.push_back(std::move(p));
        }
    }
    // Clients a room rejected are out of it from here on.
    for (const OutgoingPacket& p : out)
    {
        if (!p.disconnectAfter)
        {
            continue;
        }
        const auto it = m_clients.find(p.clientId);
        if (it == m_clients.end() || it->second.leaving)
        {
            continue;
        }
        it->second.leaving = true;
        LeaveRoomForGood(p.clientId, it->second);
        it->second.accountId = 0;
        it->second.subscribed = false;
    }
    return out;
}

} // namespace tg::game
