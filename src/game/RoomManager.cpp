#include "game/RoomManager.h"

#include "core/Json.h"
#include "core/Log.h"
#include "game/Content.h"
#include "game/Protocol.h"
#include "net/Messages.h"
#include "script/Program.h"
#include "sim/RoomScripts.h"
#include "sim/SimConfig.h"

#include <algorithm>
#include <format>
#include <stdexcept>

namespace tg::game {

namespace {

std::string limitText(int score, float seconds)
{
    const std::string scoreText = score == 0 ? std::string("none") : std::to_string(score);
    const std::string timeText =
        seconds == 0.0f ? std::string("none")
                        : std::format("{}:{:02}", static_cast<int>(seconds) / 60, static_cast<int>(seconds) % 60);
    return "score limit " + scoreText + ", time limit " + timeText;
}

RoomSpec parseRoomSpec(const Json& j)
{
    RoomSpec spec;
    spec.name = jsonGetOr<std::string>(j, "name", "");
    spec.map = jsonGetOr<std::string>(j, "map", spec.map);
    if (const auto m = j.find("mode"); m != j.end()) {
        const auto mode = sim::parseMode(m->get<std::string>());
        if (!mode || *mode == sim::GameMode::Lobby)
            throw std::runtime_error("unknown mode '" + m->get<std::string>() + "' (ffa, tdm or ctf)");
        spec.mode = *mode;
    }
    spec.teams = jsonGetOr(j, "teams", 0);
    spec.friendlyFire = jsonGetOr(j, "friendlyFire", false);
    if (j.contains("scoreLimit"))
        spec.scoreLimit = std::max(0, j.at("scoreLimit").get<int>());
    if (j.contains("timeLimit"))
        spec.timeLimit = std::max(0.0f, j.at("timeLimit").get<float>()) * 60.0f;
    spec.bots = std::clamp(jsonGetOr(j, "bots", 0), 0, sim::kMaxPlayersPerRoom);
    spec.botLoadout = jsonGetOr<std::string>(j, "botLoadout", "");
    if (const auto s = j.find("botSkill"); s != j.end()) {
        const auto skill = parseBotSkill(s->get<std::string>());
        if (!skill)
            throw std::runtime_error("unknown bot skill '" + s->get<std::string>() + "' (easy, normal or hard)");
        spec.botSkill = *skill;
    }
    if (const auto s = j.find("scripts"); s != j.end())
        spec.scripts = s->get<std::vector<std::string>>();
    return spec;
}

} // namespace

bool isValidRoomName(std::string_view name)
{
    if (name.empty() || name.size() > net::kMaxRoomNameLength || name.front() == ' ' || name.back() == ' ')
        return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return u >= 0x20 && u != 0x7f; // printable ASCII or UTF-8
    });
}

std::optional<ServerConfig> loadServerConfig(const std::filesystem::path& file, std::string* error)
{
    const auto json = loadJsonFile(file, error);
    if (!json)
        return std::nullopt;
    ServerConfig config;
    std::string where = "server config";
    try {
        config.contentBytesPerSecond =
            static_cast<std::uint32_t>(std::max(1, jsonGetOr(*json, "contentRate", 256))) * 1024;
        if (const auto l = json->find("lobby"); l != json->end()) {
            where = "lobby";
            config.lobby = parseRoomSpec(*l);
        }
        config.landing = jsonGetOr<std::string>(*json, "landing", "");
        if (const auto rooms = json->find("rooms"); rooms != json->end())
            for (std::size_t i = 0; i < rooms->size(); ++i) {
                where = "room " + std::to_string(i + 1);
                config.rooms.push_back(parseRoomSpec(rooms->at(i)));
            }
    } catch (const std::exception& e) {
        if (error)
            *error = file.generic_string() + ": " + where + ": " + e.what();
        return std::nullopt;
    }
    return config;
}

// ---------------------------------------------------------------------------

std::unique_ptr<HostedRoom> HostedRoom::build(const sim::Defs& defs, const std::filesystem::path& dataDir,
                                              const RoomSpec& spec, std::uint32_t contentBytesPerSecond,
                                              std::string* error)
{
    auto fail = [&](const std::string& why) -> std::unique_ptr<HostedRoom> {
        if (error)
            *error = "room '" + spec.name + "': " + why;
        return nullptr;
    };
    std::unique_ptr<HostedRoom> hosted(new HostedRoom);
    hosted->m_name = spec.name;
    auto& lines = hosted->m_description;

    // A JSON map is compiled here; a .tgmap file is already compiled.
    std::string why;
    const std::filesystem::path mapPath = sim::resolveMapPath(dataDir, spec.map);
    auto compiled = sim::loadMap(mapPath, &why);
    if (!compiled)
        return fail(why);
    const auto contentHash = hashGameContent(dataDir, *compiled);
    if (!contentHash)
        return fail("cannot hash game content");
    // What clients may download: the compiled map and the models it places.
    const auto modelDir = mapPath.extension() == sim::kCompiledMapExtension ? dataDir / "models"
                                                                            : sim::modelDirForMap(mapPath);
    auto content = buildContentPackage(*compiled, mapPath.stem().string(), modelDir, &why);
    if (!content)
        return fail(why);
    hosted->m_compiled = std::move(*compiled);
    const sim::Map& map = hosted->m_compiled.map;
    lines.push_back(std::format("content: map {} bytes + {} model{}, {} KB in all, hash {}",
                                hosted->m_compiled.bytes.size(), map.assets.size(), map.assets.size() == 1 ? "" : "s",
                                (content->totalBytes() + 1023) / 1024, hosted->m_compiled.hash.toHex().substr(0, 16)));

    // Mode and teams: free-for-all and the lobby have one team, the team modes 2-4.
    const sim::GameMode mode =
        spec.mode.value_or(spec.teams == 1 ? sim::GameMode::FreeForAll : sim::GameMode::TeamDeathmatch);
    const bool oneTeam = mode == sim::GameMode::FreeForAll || mode == sim::GameMode::Lobby;
    const int teams = oneTeam ? 1 : (spec.teams == 0 ? 2 : spec.teams);
    if (!oneTeam && (teams < 2 || teams > sim::kMaxTeams))
        return fail(std::string(sim::modeName(mode)) + " needs 2-4 teams");
    if (const std::string bad = checkMapForMode(map, mode, teams); !bad.empty())
        return fail(bad);
    const sim::ModeLimits& limits = defs.match.defaultsFor(mode);

    RoomConfig config;
    config.name = spec.name;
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
    const auto scripts = sim::loadRoomScripts(dataDir, map, mapPath.stem().string(), spec.scripts, &why);
    if (!scripts)
        return fail(why);
    lines.push_back(std::format("rules: '{}' script (mode)", defs.modeScripts[static_cast<std::size_t>(mode)]->name));
    for (const sim::RoomScript& s : *scripts) {
        lines.push_back(std::format("script '{}' ({}): {}", s.name, sim::layerName(s.layer), s.file.generic_string()));
        for (const std::string& w : s.warnings)
            lines.push_back("  warning: " + w);
    }
    config.scripts = sim::programsOf(*scripts);
    hosted->m_room = std::make_unique<ServerRoom>(defs, map, std::move(config));
    ServerRoom& room = *hosted->m_room;

    // Bots cycle through the role presets and starter builds unless told otherwise.
    std::vector<std::string> builds;
    if (!spec.botLoadout.empty())
        builds.push_back(spec.botLoadout);
    else {
        for (const auto& [id, preset] : defs.presets)
            builds.push_back(id);
        for (const auto& [id, chassis] : defs.chassis)
            builds.push_back(id);
    }
    for (int i = 0; i < spec.bots && !builds.empty(); ++i) {
        const std::string& build = builds[static_cast<std::size_t>(i) % builds.size()];
        if (room.addBot(build) == 0)
            return fail("could not add a bot with loadout '" + build + "'");
    }
    lines.push_back(std::format("map '{}' by {} ({}): {} solids, {} targets, {} pickups, {} flags, {} bot{}{}",
                                map.name, map.author, map.license, room.world().solids().size(),
                                room.world().targets().size(), room.world().pickups().size(),
                                room.world().flags().size(), spec.bots, spec.bots == 1 ? "" : "s",
                                spec.bots > 0 ? std::string(" (") + botSkillName(spec.botSkill) + ")" : ""));
    lines.push_back(std::format("{}, {} team{}{}; {}", sim::modeName(mode), teams, teams == 1 ? "" : "s",
                                spec.friendlyFire ? ", friendly fire" : "",
                                limitText(room.config().scoreLimit, room.config().timeLimit)));
    return hosted;
}

// ---------------------------------------------------------------------------

RoomManager::RoomManager(const sim::Defs& defs, std::filesystem::path dataDir)
    : m_defs(defs), m_dataDir(std::move(dataDir))
{
}

bool RoomManager::configure(const ServerConfig& config, std::string* error)
{
    m_contentBytesPerSecond = config.contentBytesPerSecond;
    RoomSpec lobby = config.lobby;
    lobby.name = kLobbyName;
    lobby.mode = sim::GameMode::Lobby;
    lobby.scoreLimit = 0;
    lobby.timeLimit = 0.0f;
    if (!addRoom(lobby, error))
        return false;
    for (const RoomSpec& spec : config.rooms)
        if (!addRoom(spec, error))
            return false;
    if (!config.landing.empty() && !setLanding(config.landing)) {
        if (error)
            *error = "landing room '" + config.landing + "' is not one of the rooms";
        return false;
    }
    return true;
}

bool RoomManager::addRoom(const RoomSpec& spec, std::string* error)
{
    if (!isValidRoomName(spec.name)) {
        if (error)
            *error = "room name '" + spec.name + "': 1 to 32 printable characters, no space at either end";
        return false;
    }
    if (findRoom(spec.name)) {
        if (error)
            *error = "two rooms are named '" + spec.name + "'";
        return false;
    }
    auto hosted = HostedRoom::build(m_defs, m_dataDir, spec, m_contentBytesPerSecond, error);
    if (!hosted)
        return false;
    m_rooms.push_back(std::move(hosted));
    return true;
}

bool RoomManager::setLanding(const std::string& name)
{
    for (std::size_t i = 0; i < m_rooms.size(); ++i)
        if (m_rooms[i]->name() == name) {
            m_landing = i;
            return true;
        }
    return false;
}

HostedRoom* RoomManager::findRoom(std::string_view name)
{
    for (auto& r : m_rooms)
        if (r->name() == name)
            return r.get();
    return nullptr;
}

const HostedRoom* RoomManager::roomOf(std::uint32_t clientId) const
{
    const auto it = m_clients.find(clientId);
    return it == m_clients.end() || it->second == kNoRoom ? nullptr : m_rooms[it->second].get();
}

std::size_t RoomManager::playerCount() const
{
    std::size_t n = 0;
    for (const auto& r : m_rooms)
        n += r->room().playerCount();
    return n;
}

void RoomManager::onConnect(std::uint32_t clientId)
{
    m_clients[clientId] = kNoRoom;
}

void RoomManager::onDisconnect(std::uint32_t clientId)
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end())
        return;
    if (it->second != kNoRoom)
        m_rooms[it->second]->room().onDisconnect(clientId);
    m_clients.erase(it);
}

void RoomManager::onPacket(std::uint32_t clientId, std::span<const std::uint8_t> bytes)
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end() || m_rooms.empty())
        return;
    if (it->second != kNoRoom) {
        m_rooms[it->second]->room().onPacket(clientId, bytes);
        return;
    }
    // Not in a room yet: the Hello says which. Anything else waits for it.
    if (net::peekType(bytes) != net::MessageType::Hello)
        return;
    std::size_t index = m_landing;
    if (const auto hello = net::decodeHello(bytes); hello && !hello->room.empty()) {
        const auto found = std::find_if(m_rooms.begin(), m_rooms.end(),
                                        [&](const auto& r) { return r->name() == hello->room; });
        if (found == m_rooms.end()) {
            TG_WARN("client {} rejected: no room named '{}'", clientId, hello->room);
            m_outgoing.push_back({clientId, net::encode(net::Reject{"no room named '" + hello->room + "'"}), true, true});
            return;
        }
        index = static_cast<std::size_t>(found - m_rooms.begin());
    }
    // A malformed Hello goes to the landing room too, which refuses it.
    it->second = index;
    ServerRoom& room = m_rooms[index]->room();
    room.onConnect(clientId);
    room.onPacket(clientId, bytes);
}

void RoomManager::tick()
{
    for (auto& r : m_rooms)
        r->room().tick();
    ++m_ticks;
}

std::vector<OutgoingPacket> RoomManager::takeOutgoing()
{
    std::vector<OutgoingPacket> out = std::exchange(m_outgoing, {});
    for (auto& r : m_rooms)
        for (OutgoingPacket& p : r->room().takeOutgoing())
            out.push_back(std::move(p));
    return out;
}

} // namespace tg::game
