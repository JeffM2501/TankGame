#include "game/ServerRoom.h"

#include "core/Log.h"
#include "game/Interest.h"
#include "game/Protocol.h"
#include "net/Net.h"
#include "sim/SimConfig.h"

#include <glm/geometric.hpp>
#include <nlohmann/json.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <optional>

namespace tg::game
{

namespace
{

constexpr std::uint32_t RADAR_INTERVAL = 6;   // 10 radar updates/s; a multiple of the snapshot interval
constexpr std::size_t SNAPSHOT_HISTORY = 64;  // ~2 s of baselines at 30 Hz, per client
constexpr std::size_t MAX_PENDING_INPUTS = 8; // beyond this the client is too far ahead
constexpr std::size_t PENDING_AFTER_TRIM = 3;
constexpr std::size_t MAX_DOWNLOAD_QUEUE = 512 * 1024; // downloads wait while a slow client has this much coming

// Who m_respawnAt remembers: an account, or on no-auth servers a connection.
std::int64_t RespawnKey(std::int64_t accountId, std::uint32_t clientId)
{
    return accountId != 0 ? accountId : -static_cast<std::int64_t>(clientId);
}

struct BotSkillParams
{
    float reaction;   // seconds from first sight to first shot
    float turretRate; // rad/s
    float aimError;   // rad, the size of the wandering aim offset
    float fireCone;   // rad: only fire when the turret is this close to on target
    float burst;      // seconds of fire...
    float pause;      // ...then seconds of rest
    float range;      // metres
};

const BotSkillParams& SkillParams(BotSkill skill)
{
    static const BotSkillParams EASY{1.0f, 1.6f, 0.10f, 0.20f, 0.8f, 1.4f, 45.0f};
    static const BotSkillParams NORMAL{0.6f, 2.6f, 0.06f, 0.14f, 1.2f, 0.9f, 55.0f};
    static const BotSkillParams HARD{0.3f, 4.5f, 0.03f, 0.10f, 2.0f, 0.4f, 70.0f};
    static const BotSkillParams TRAINING{1.8f, 0.9f, 0.20f, 0.28f, 0.5f, 2.4f, 32.0f};
    switch (skill)
    {
    case BotSkill::TRAINING:
        return TRAINING;
    case BotSkill::EASY:
        return EASY;
    case BotSkill::HARD:
        return HARD;
    default:
        return NORMAL;
    }
}

float WrapAngle(float a)
{
    a = std::fmod(a + glm::pi<float>(), glm::two_pi<float>());
    if (a < 0.0f)
    {
        a += glm::two_pi<float>();
    }
    return a - glm::pi<float>();
}

float ApproachAngle(float from, float to, float maxStep)
{
    return WrapAngle(from + std::clamp(WrapAngle(to - from), -maxStep, maxStep));
}

sim::WorldRules RulesFor(const RoomConfig& c)
{
    sim::WorldRules r;
    r.teams = std::max(1, c.teams);
    r.friendlyFire = c.friendlyFire;
    r.mode = c.mode;
    r.scoreLimit = c.scoreLimit;
    r.timeLimit = c.timeLimit;
    return r;
}

float HorizontalDistance(const glm::vec3& a, const glm::vec3& b)
{
    return glm::length(glm::vec2(a.x - b.x, a.z - b.z));
}

} // namespace

std::optional<BotSkill> ParseBotSkill(std::string_view text)
{
    if (text == "training")
    {
        return BotSkill::TRAINING;
    }
    if (text == "easy")
    {
        return BotSkill::EASY;
    }
    if (text == "normal")
    {
        return BotSkill::NORMAL;
    }
    if (text == "hard")
    {
        return BotSkill::HARD;
    }
    return std::nullopt;
}

const char* BotSkillName(BotSkill skill)
{
    switch (skill)
    {
    case BotSkill::TRAINING:
        return "training";
    case BotSkill::EASY:
        return "easy";
    case BotSkill::HARD:
        return "hard";
    default:
        return "normal";
    }
}

std::uint32_t AllowedRewind(const LinkState& link)
{
    // The spare ticks cover the wait for the next snapshot and for the next
    // frame at each end.
    constexpr std::uint32_t SPARE_TICKS = SNAPSHOT_INTERVAL + 2;
    const std::uint32_t ms = std::min(link.pingMs, 1000u) + 2 * std::min(link.jitterMs, 50u);
    const auto ticks = static_cast<std::uint32_t>(std::ceil(static_cast<double>(ms) * sim::TICK_RATE / 1000.0));
    return std::min(INTERPOLATION_DELAY_TICKS + SPARE_TICKS + ticks, sim::MAX_REWIND_TICKS);
}

std::string CheckMapForMode(const sim::Map& map, sim::GameMode mode, int teams)
{
    if (mode != sim::GameMode::CAPTURE_THE_FLAG)
    {
        return {};
    }
    for (int team = 0; team < teams; ++team)
    {
        const bool found = std::any_of(map.entities.begin(), map.entities.end(),
                                       [&](const sim::MapEntity& e)
                                       {
                                           return e.flag && e.flag->team == team;
                                       });
        if (!found)
        {
            return "map '" + map.name + "' has no flag base for team " + std::to_string(team) + " (" +
                   sim::TeamName(team) + ")";
        }
    }
    return {};
}

ServerRoom::ServerRoom(const sim::Defs& defs, const sim::Map& map, RoomConfig config)
    : m_defs(defs), m_config(std::move(config)), m_world(defs, map, RulesFor(m_config))
{
    if (!m_config.name.empty())
    {
        m_tag = "[" + m_config.name + "] ";
    }
    // The world settles the rules (free-for-all has exactly one team).
    m_config.teams = m_world.Rules().teams;
    m_config.mode = m_world.Rules().mode;
    if (!m_config.scripts.empty())
    {
        m_world.SetScripts(m_config.scripts);
    }
}

std::string ServerRoom::TankName(std::uint32_t tankId) const
{
    const sim::Tank* t = m_world.FindTank(tankId);
    return t && !t->name.empty() ? t->name : "tank " + std::to_string(tankId);
}

std::size_t ServerRoom::PlayerCount() const
{
    // Loading clients count: their place is kept while they download.
    return static_cast<std::size_t>(std::count_if(m_clients.begin(), m_clients.end(),
                                                  [](const auto& kv)
                                                  {
                                                      return kv.second.joined || kv.second.welcomed;
                                                  }));
}

bool ServerRoom::HasRoom() const
{
    return PlayerCount() + m_bots.size() - FillBotCount() < static_cast<std::size_t>(sim::MAX_PLAYERS_PER_ROOM);
}

std::optional<sim::Loadout> ServerRoom::LoadoutOf(std::uint32_t clientId) const
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end())
    {
        return std::nullopt;
    }
    if (const sim::Tank* t = m_world.FindTank(it->second.tankId))
    {
        return t->pendingLoadout.value_or(t->loadout);
    }
    return it->second.loadout;
}

std::uint32_t ServerRoom::TankOf(std::uint32_t clientId) const
{
    const auto it = m_clients.find(clientId);
    return it == m_clients.end() ? 0 : it->second.tankId;
}

std::vector<ServerRoom::Member> ServerRoom::Members() const
{
    std::vector<Member> out;
    for (const auto& [id, client] : m_clients)
    {
        if (!client.welcomed && !client.joined)
        {
            continue;
        }
        Member m;
        m.clientId = id;
        m.name = client.name;
        if (client.joined)
        {
            if (const sim::Tank* tank = m_world.FindTank(client.tankId))
            {
                m.team = tank->team;
            }
        }
        out.push_back(std::move(m));
    }
    return out;
}

void ServerRoom::Send(std::uint32_t clientId, std::vector<std::uint8_t> bytes, bool reliable, bool disconnect)
{
    m_outgoing.push_back({clientId, std::move(bytes), reliable, disconnect});
}

std::vector<OutgoingPacket> ServerRoom::TakeOutgoing()
{
    return std::exchange(m_outgoing, {});
}

void ServerRoom::OnConnect(std::uint32_t clientId)
{
    m_clients[clientId].id = clientId;
}

void ServerRoom::OnDisconnect(std::uint32_t clientId)
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end())
    {
        return;
    }
    if (it->second.joined)
    {
        TG_INFO("{}'{}' left (client {})", m_tag, it->second.name, clientId);
        RemoveClientTank(it->second);
    }
    m_clients.erase(it);
}

void ServerRoom::RemoveClientTank(const Client& client)
{
    const std::size_t before = m_world.Events().size();
    m_world.ForfeitTank(client.tankId);
    if (const auto entry = m_matchPlayers.find(client.accountId);
        entry != m_matchPlayers.end() && entry->second.tankId == client.tankId)
    {
        BankStats(entry->second); // their part of this match still counts
    }
    const std::uint64_t now = m_world.TickCount();
    std::erase_if(m_respawnAt,
                  [&](const auto& entry)
                  {
                      return entry.second <= now;
                  });
    if (const sim::Tank* tank = m_world.FindTank(client.tankId); tank && !tank->alive && tank->respawnTimer > 0.0f)
    {
        m_respawnAt[RespawnKey(client.accountId, client.id)] =
            now + static_cast<std::uint64_t>(std::ceil(tank->respawnTimer * static_cast<float>(sim::TICK_RATE)));
    }
    m_world.RemoveTank(client.tankId);
    HandleEventsSince(before);
}

void ServerRoom::HandleEventsSince(std::size_t first)
{
    // The next tick starts a new list, so these are handled now.
    const auto& all = m_world.Events();
    const std::vector<sim::SimEvent> events(all.begin() + static_cast<std::ptrdiff_t>(std::min(first, all.size())),
                                            all.end());
    LogMatchEvents(events);
    for (const sim::SimEvent& e : events)
    {
        if (e.type == sim::SimEvent::Type::MATCH_ENDED)
        {
            FinishMatch(); // that was the deciding point
        }
    }
    m_pendingEvents.insert(m_pendingEvents.end(), events.begin(), events.end());
}

std::size_t ServerRoom::FillBotCount() const
{
    return static_cast<std::size_t>(std::count_if(m_bots.begin(), m_bots.end(),
                                                  [](const Bot& b)
                                                  {
                                                      return b.fill;
                                                  }));
}

std::size_t ServerRoom::FillBotsWanted() const
{
    // Those still loading don't count: until they have a tank there is nobody to play against.
    const auto joined = static_cast<std::size_t>(std::count_if(m_clients.begin(), m_clients.end(),
                                                               [](const auto& kv)
                                                               {
                                                                   return kv.second.joined;
                                                               }));
    const std::size_t others = joined + m_bots.size() - FillBotCount();
    const auto least = static_cast<std::size_t>(std::max(0, m_config.minPlayers));
    return joined > 0 && least > others ? least - others : 0;
}

void ServerRoom::AddFillBots()
{
    if (m_config.fillBuilds.empty())
    {
        return;
    }
    const std::size_t wanted = FillBotsWanted();
    for (std::size_t n = FillBotCount(); n < wanted; ++n)
    {
        if (AddBot(m_config.fillBuilds[m_nextFillBuild++ % m_config.fillBuilds.size()]) == 0)
        {
            return;
        }
        m_bots.back().fill = true;
        TG_INFO("{}{} fills the room up", m_tag, TankName(m_bots.back().tankId));
    }
}

void ServerRoom::TrimFillBots()
{
    const std::size_t wanted = FillBotsWanted();
    for (std::size_t n = FillBotCount(); n > wanted; --n)
    {
        // From the biggest team, so the teams stay even; of those, the last to come.
        std::map<int, int> sizes;
        for (const sim::Tank& t : m_world.Tanks())
        {
            ++sizes[t.team];
        }
        auto leaving = m_bots.end();
        int most = 0;
        for (auto it = m_bots.begin(); it != m_bots.end(); ++it)
        {
            const sim::Tank* tank = m_world.FindTank(it->tankId);
            const int size = tank ? sizes[tank->team] : 0;
            if (it->fill && size >= most)
            {
                leaving = it;
                most = size;
            }
        }
        const std::uint32_t tankId = leaving->tankId;
        TG_INFO("{}{} makes way", m_tag, TankName(tankId));
        m_bots.erase(leaving);
        const std::size_t before = m_world.Events().size();
        m_world.ForfeitTank(tankId); // whoever was beating it gets the kill, as when a player leaves
        m_world.RemoveTank(tankId);
        HandleEventsSince(before);
    }
}

void ServerRoom::SetLink(std::uint32_t clientId, const LinkState& link)
{
    if (const auto it = m_clients.find(clientId); it != m_clients.end())
    {
        it->second.link = link;
    }
}

void ServerRoom::OnPacket(std::uint32_t clientId, std::span<const std::uint8_t> bytes)
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end())
    {
        return;
    }
    Client& client = it->second;
    switch (net::PeekType(bytes).value_or(net::MessageType{}))
    {
    case net::MessageType::HELLO:
        HandleHello(client, bytes);
        break;
    case net::MessageType::INPUT:
        if (client.joined)
        {
            HandleInput(client, bytes);
        }
        break;
    case net::MessageType::LOADOUT_REQUEST:
        if (client.joined)
        {
            HandleLoadoutRequest(client, bytes);
        }
        break;
    case net::MessageType::CONTENT_REQUEST:
        if (client.welcomed)
        {
            HandleContentRequest(client, bytes);
        }
        break;
    case net::MessageType::READY:
        if (client.welcomed)
        {
            HandleReady(client, bytes);
        }
        break;
    default:
        TG_DEBUG("{}client {}: ignoring unexpected packet ({} bytes)", m_tag, clientId, bytes.size());
        break;
    }
}

int ServerRoom::PickTeam() const
{
    std::vector<int> counts(static_cast<std::size_t>(std::max(1, m_config.teams)), 0);
    for (const sim::Tank& t : m_world.Tanks())
    {
        if (t.team >= 0 && static_cast<std::size_t>(t.team) < counts.size())
        {
            ++counts[static_cast<std::size_t>(t.team)];
        }
    }
    return static_cast<int>(std::min_element(counts.begin(), counts.end()) - counts.begin());
}

void ServerRoom::Reject(Client& client, const std::string& reason)
{
    TG_WARN("{}client {} rejected: {}", m_tag, client.id, reason);
    Send(client.id, net::Encode(net::Reject{reason}), true, true);
    client.welcomed = false;
    client.rejected = true;
    client.downloads.clear();
}

void ServerRoom::HandleHello(Client& client, std::span<const std::uint8_t> bytes)
{
    if (client.joined || client.welcomed || client.rejected)
    {
        return;
    }
    const auto hello = net::DecodeHello(bytes);
    if (!hello)
    {
        return Reject(client, "malformed hello");
    }
    if (hello->protocolVersion != net::PROTOCOL_VERSION)
    {
        return Reject(client, "protocol " + std::to_string(hello->protocolVersion) + " != server protocol " +
                                  std::to_string(net::PROTOCOL_VERSION));
    }
    if (hello->playerName.empty())
    {
        return Reject(client, "empty player name");
    }
    const sim::Loadout loadout = FromWire(hello->loadout);
    if (const std::string why = sim::ValidateLoadout(m_defs, loadout); !why.empty())
    {
        return Reject(client, "invalid loadout: " + why);
    }
    if (!HasRoom())
    {
        return Reject(client, "room is full");
    }

    client.welcomed = true;
    client.welcomedTick = m_world.TickCount();
    client.loadout = loadout;
    client.name = hello->playerName;

    net::Welcome welcome;
    welcome.clientId = client.id;
    welcome.tickRate = static_cast<std::uint16_t>(sim::TICK_RATE);
    welcome.snapshotInterval = SNAPSHOT_INTERVAL;
    welcome.mapName = m_config.mapName;
    welcome.contentHash = m_config.contentHash;
    if (m_config.content)
    {
        welcome.manifest = m_config.content->manifest;
    }
    welcome.teams = static_cast<std::uint8_t>(std::clamp(m_config.teams, 1, 255));
    welcome.friendlyFire = m_config.friendlyFire;
    welcome.mode = static_cast<std::uint8_t>(m_config.mode);
    welcome.scoreLimit = static_cast<std::uint16_t>(std::clamp(m_config.scoreLimit, 0, 65535));
    welcome.timeLimit = m_config.timeLimit;
    for (const sim::WeaponOverride& w : m_config.weapons)
    {
        welcome.weapons.push_back({w.weapon, w.field, w.value});
    }
    Send(client.id, net::Encode(welcome), true);
    TG_INFO("{}'{}' connected (client {}), loading", m_tag, client.name, client.id);
}

void ServerRoom::HandleContentRequest(Client& client, std::span<const std::uint8_t> bytes)
{
    const auto request = net::DecodeContentRequest(bytes);
    if (!request)
    {
        return Reject(client, "malformed content request");
    }
    const std::size_t entries = m_config.content ? m_config.content->manifest.size() : 0;
    for (const std::uint16_t e : request->entries)
    {
        if (e >= entries)
        {
            return Reject(client, "requested content that isn't in the manifest");
        }
        if (std::find(client.downloads.begin(), client.downloads.end(), e) == client.downloads.end())
        {
            client.downloads.push_back(e);
        }
    }
    // Asking for everything over and over is not loading, it's a bandwidth drain.
    std::uint64_t queued = 0;
    for (const std::uint16_t e : client.downloads)
    {
        queued += m_config.content->manifest[e].size;
    }
    if (client.bytesServed + queued > 2 * m_config.content->TotalBytes() + net::CONTENT_CHUNK_BYTES)
    {
        return Reject(client, "too many content requests");
    }
    TG_INFO("{}client {} downloading {} file{} ({} bytes)", m_tag, client.id, request->entries.size(),
            request->entries.size() == 1 ? "" : "s", queued);
}

void ServerRoom::HandleReady(Client& client, std::span<const std::uint8_t> bytes)
{
    const auto ready = net::DecodeReady(bytes);
    if (!ready)
    {
        return Reject(client, "malformed ready");
    }
    client.welcomed = false;
    client.downloads.clear();
    client.joined = true;
    TrimFillBots(); // first, so the player takes the leaving bot's place in its team
    float spawnDelay = 0.0f;
    if (const auto left = m_respawnAt.find(RespawnKey(client.accountId, client.id)); left != m_respawnAt.end())
    {
        if (left->second > m_world.TickCount())
        {
            spawnDelay = static_cast<float>(left->second - m_world.TickCount()) / static_cast<float>(sim::TICK_RATE);
        }
        m_respawnAt.erase(left);
    }
    client.tankId = m_world.AddTank(client.loadout, PickTeam(), spawnDelay, ready->waitToSpawn);
    m_world.SetTankName(client.tankId, client.name);
    m_world.SetTankRankTier(client.tankId, client.rankTier);
    client.viewTick = static_cast<std::uint32_t>(m_world.TickCount());
    Send(client.id, net::Encode(net::Joined{client.tankId, static_cast<std::uint32_t>(m_world.TickCount())}), true);
    TG_INFO("{}'{}' joined as tank {} ({}: {} / {}), client {}", m_tag, client.name, client.tankId,
            client.loadout.chassis, client.loadout.main, client.loadout.alt.empty() ? "-" : client.loadout.alt,
            client.id);
}

void ServerRoom::SendContent()
{
    const double perTick = static_cast<double>(m_config.contentBytesPerSecond) / sim::TICK_RATE;
    const auto timeoutTicks = static_cast<std::uint64_t>(std::max(0.0f, m_config.loadTimeout) * sim::TICK_RATE);
    for (auto& [id, client] : m_clients)
    {
        if (!client.welcomed)
        {
            continue;
        }
        if (m_world.TickCount() - client.welcomedTick > timeoutTicks)
        {
            Reject(client, "took too long to load");
            continue;
        }
        if (client.downloads.empty())
        {
            client.downloadBudget = 0.0;
            continue;
        }
        if (client.link && client.link->queuedBytes > MAX_DOWNLOAD_QUEUE)
        {
            continue; // its line is slower than our rate: let it catch up
        }
        // A token bucket: at most a few chunks' burst, then the configured rate.
        client.downloadBudget =
            std::min(client.downloadBudget + perTick, std::max(perTick, 4.0 * net::CONTENT_CHUNK_BYTES));
        while (!client.downloads.empty() && client.downloadBudget > 0.0)
        {
            const std::uint16_t entry = client.downloads.front();
            const std::vector<std::uint8_t>& file = m_config.content->files[entry];
            if (file.empty())
            { // nothing to send (clients don't ask for empty files)
                client.downloads.pop_front();
                continue;
            }
            const std::size_t n = static_cast<std::size_t>(
                std::min<std::uint64_t>(net::CONTENT_CHUNK_BYTES, file.size() - client.downloadOffset));
            net::ContentChunk chunk;
            chunk.entry = entry;
            chunk.offset = client.downloadOffset;
            chunk.data.assign(file.begin() + static_cast<std::ptrdiff_t>(client.downloadOffset),
                              file.begin() + static_cast<std::ptrdiff_t>(client.downloadOffset + n));
            Send(id, net::Encode(chunk), true);
            client.downloadOffset += n;
            client.bytesServed += n;
            client.downloadBudget -= static_cast<double>(n);
            if (client.downloadOffset >= file.size())
            {
                client.downloads.pop_front();
                client.downloadOffset = 0;
            }
        }
    }
}

void ServerRoom::HandleInput(Client& client, std::span<const std::uint8_t> bytes)
{
    const auto msg = net::DecodeInput(bytes);
    if (!msg)
    {
        return;
    }
    client.ackSnapshotTick = std::max(client.ackSnapshotTick, msg->ackSnapshotTick);
    client.viewTick = std::max(client.viewTick, msg->viewTick);
    for (std::size_t i = 0; i < msg->frames.size(); ++i)
    {
        const std::uint32_t seq = msg->firstSeq + static_cast<std::uint32_t>(i);
        if (seq > client.lastQueuedSeq)
        {
            client.pending.emplace_back(seq, msg->frames[i]);
            client.lastQueuedSeq = seq;
        }
    }
    // A client running ahead of the server would build up latency: drop the oldest.
    if (client.pending.size() > MAX_PENDING_INPUTS)
    {
        client.pending.erase(client.pending.begin(),
                             client.pending.begin() +
                                 static_cast<std::ptrdiff_t>(client.pending.size() - PENDING_AFTER_TRIM));
    }
}

sim::TankInput ServerRoom::NextInput(Client& client)
{
    if (!client.pending.empty())
    {
        const auto [seq, frame] = client.pending.front();
        client.pending.pop_front();
        client.lastAppliedSeq = seq;
        client.lastInput = ToTankInput(frame);
    }
    else
    {
        // Input late or lost: repeat the last one. (Edge-triggered actions such
        // as deploying a drone don't repeat: the key just stays "held".)
    }
    sim::TankInput input = client.lastInput;
    const auto now = static_cast<std::uint32_t>(m_world.TickCount());
    // The client says what it saw; its connection bounds how old that can be.
    const std::uint32_t most = client.link ? AllowedRewind(*client.link) : sim::MAX_REWIND_TICKS;
    input.rewindTicks = client.viewTick < now ? std::min(now - client.viewTick, most) : 0;
    return input;
}

void ServerRoom::HandleLoadoutRequest(Client& client, std::span<const std::uint8_t> bytes)
{
    const auto request = net::DecodeLoadoutRequest(bytes);
    if (!request)
    {
        return;
    }
    const sim::Loadout loadout = FromWire(request->loadout);
    net::LoadoutResult result;
    if (std::string why = sim::ValidateLoadout(m_defs, loadout); !why.empty())
    {
        result.status = net::LoadoutResult::Status::REFUSED;
        result.reason = std::move(why);
    }
    else
    {
        switch (m_world.RequestLoadout(client.tankId, loadout))
        {
        case sim::LoadoutChange::APPLIED:
            result.status = net::LoadoutResult::Status::APPLIED;
            break;
        case sim::LoadoutChange::PENDING:
            result.status = net::LoadoutResult::Status::PENDING_RESPAWN;
            break;
        case sim::LoadoutChange::INVALID:
            result.status = net::LoadoutResult::Status::REFUSED;
            result.reason = "unknown parts";
            break;
        case sim::LoadoutChange::REFUSED:
            result.status = net::LoadoutResult::Status::REFUSED;
            result.reason = "not allowed by this room's rules";
            break;
        }
    }
    Send(client.id, net::Encode(result), true);
}

std::uint32_t ServerRoom::AddBot(const std::string& presetOrChassis)
{
    sim::Loadout loadout;
    std::string role = presetOrChassis;
    if (const auto preset = m_defs.presets.find(presetOrChassis); preset != m_defs.presets.end())
    {
        loadout = preset->second.loadout;
        role = preset->second.name;
    }
    else if (m_defs.FindChassis(presetOrChassis))
    {
        loadout = m_defs.DefaultLoadout(presetOrChassis);
    }
    else
    {
        return 0;
    }
    const std::uint32_t id = m_world.AddTank(loadout, PickTeam());
    if (id == 0)
    {
        return 0;
    }
    // The first free number: bots that fill the room up come and go.
    int number = 1;
    while (std::any_of(m_bots.begin(), m_bots.end(),
                       [&](const Bot& b)
                       {
                           return b.number == number;
                       }))
    {
        ++number;
    }
    m_world.SetTankName(id, "Bot " + std::to_string(number) + " (" + role + ")");
    m_world.SetTankBot(id, true);
    // In each team, every third bot guards the base; the rest go for the flag.
    Bot bot{id, number};
    const sim::Tank* tank = m_world.FindTank(id);
    const auto teammates = std::count_if(m_bots.begin(), m_bots.end(),
                                         [&](const Bot& b)
                                         {
                                             const sim::Tank* t = m_world.FindTank(b.tankId);
                                             return t && tank && t->team == tank->team;
                                         });
    bot.defender = teammates % 3 == 1;
    m_bots.push_back(bot);
    return id;
}

sim::TankInput ServerRoom::BotInput(Bot& bot)
{
    auto random = [&]
    {
        m_rng = m_rng * 1664525u + 1013904223u;
        return static_cast<float>(m_rng >> 8) / static_cast<float>(1u << 24); // 0..1
    };

    sim::TankInput input;
    const sim::Tank* self = m_world.FindTank(bot.tankId);
    if (!self || !self->alive)
    {
        bot.aimInitialized = false; // the turret starts from the new spawn's heading
        bot.targetId = 0;
        return input;
    }

    const float dt = 1.0f / static_cast<float>(sim::TICK_RATE);
    const BotSkillParams& skill = SkillParams(m_config.botSkill);

    // Target: the nearest enemy the bot can see, by the same rules as a player
    // (with a single team, everyone is an enemy). It keeps its current target
    // while that stays in sight, unless another is much closer; a new target
    // takes a moment to react to.
    auto visible = [&](const sim::Tank& t)
    {
        return m_visibility.Visible(self->id, t.id);
    };
    // Seen is not enough to shoot: the gun needs a clear line to the turret.
    auto clearShot = [&](const sim::Tank& t)
    {
        const glm::vec3 from = self->TurretPivot();
        const glm::vec3 to = t.TurretPivot() - from;
        const float d = glm::length(to);
        return d < 1e-3f || m_world.RaycastStatic(from, to / d, d) >= d - 0.3f;
    };
    const sim::Tank* target = nullptr;
    float best = std::numeric_limits<float>::max();
    const sim::Tank* current = nullptr;
    for (const sim::Tank& t : m_world.Tanks())
    {
        if (!t.alive || !m_world.IsEnemy(self->team, self->id, t.team, t.id))
        {
            continue;
        }
        float d = glm::distance(t.position, self->position);
        if (d > 150.0f || !visible(t))
        {
            continue;
        }
        if (!clearShot(t))
        {
            d *= 2.0f; // seen over a wall: only worth it if nothing else is
        }
        if (t.id == bot.targetId)
        {
            current = &t;
        }
        if (d < best)
        {
            best = d;
            target = &t;
        }
    }
    if (current && target != current && best > 0.6f * glm::distance(current->position, self->position))
    {
        target = current;
    }
    if (target)
    {
        best = glm::distance(target->position, self->position);
    }
    if (!target)
    {
        bot.targetId = 0;
    }
    else if (target->id != bot.targetId)
    {
        bot.targetId = target->id;
        bot.reaction = skill.reaction * (0.75f + 0.5f * random());
    }
    bot.reaction -= dt;

    // The turret turns at a limited rate from where it points now.
    if (!bot.aimInitialized)
    {
        bot.aimYaw = self->aimYaw;
        bot.aimPitch = self->aimPitch;
        bot.aimInitialized = true;
    }
    bot.wanderTimer -= dt;
    if (bot.wanderTimer <= 0.0f)
    {
        bot.wanderTimer = 1.5f + 2.0f * random();
        bot.wanderTurn = random() * 2.0f - 1.0f;
    }

    // Where to drive: capture-the-flag objectives first, else the nearest enemy.
    std::optional<glm::vec3> goal;
    if (m_world.Rules().mode == sim::GameMode::CAPTURE_THE_FLAG)
    {
        goal = BotObjective(bot, *self);
    }
    if (goal)
    {
        const glm::vec3 to = *goal - self->position;
        const float distance = HorizontalDistance(*goal, self->position);
        float desired = std::atan2(to.x, to.z);
        // Steer round walls: two feelers a tank's width apart.
        const float lookAhead = std::min(distance, 10.0f);
        auto clear = [&](float yaw)
        {
            const glm::vec3 dir = sim::ForwardFromYaw(yaw);
            const glm::vec3 side{dir.z, 0.0f, -dir.x};
            const glm::vec3 eye = self->position + glm::vec3(0.0f, 1.0f, 0.0f);
            const float half = self->chassis->collisionRadius;
            // RaycastDrive: a ramp the tank can climb is not in the way.
            return m_world.RaycastDrive(eye + side * half, dir, lookAhead) >= lookAhead - 0.01f &&
                   m_world.RaycastDrive(eye - side * half, dir, lookAhead) >= lookAhead - 0.01f;
        };
        if (!clear(desired))
        {
            bool found = false;
            for (float offset : {0.4f, 0.8f, 1.2f, 1.6f})
            {
                for (int sign : {bot.side, -bot.side})
                {
                    if (clear(desired + offset * static_cast<float>(sign)))
                    {
                        desired += offset * static_cast<float>(sign);
                        bot.side = sign;
                        found = true;
                        break;
                    }
                }
                if (found)
                {
                    break;
                }
            }
        }
        const float hullError = WrapAngle(desired - self->hullYaw);
        input.turn = std::clamp(hullError * 2.5f, -1.0f, 1.0f) * 0.9f + bot.wanderTurn * 0.1f;
        input.forward = distance > 2.0f ? (std::abs(hullError) > 1.2f ? 0.3f : 1.0f) : 0.2f;

        // No progress for a second: back off and turn the other way.
        bot.stuckCheck -= dt;
        if (bot.stuckCheck <= 0.0f)
        {
            bot.stuckCheck = 1.0f;
            if (input.forward > 0.5f && HorizontalDistance(self->position, bot.lastPosition) < 1.5f)
            {
                bot.reverseTimer = 0.8f;
                bot.side = -bot.side;
            }
            bot.lastPosition = self->position;
        }
        if (bot.reverseTimer > 0.0f)
        {
            bot.reverseTimer -= dt;
            input.forward = -1.0f;
            input.turn = static_cast<float>(bot.side);
        }
    }

    const float turretStep = skill.turretRate * dt;
    if (!target)
    {
        if (!goal)
        {
            input.forward = 0.6f;
            input.turn = bot.wanderTurn;
        }
        bot.aimYaw = ApproachAngle(bot.aimYaw, self->hullYaw, turretStep);
        bot.aimPitch += std::clamp(-bot.aimPitch, -turretStep, turretStep);
        input.aimYaw = bot.aimYaw;
        input.aimPitch = bot.aimPitch;
        bot.burstTimer = 0.0f;
        return input;
    }

    const glm::vec3 to = target->TurretPivot() - self->TurretPivot();
    const float horizontal = std::sqrt(to.x * to.x + to.z * to.z);
    const float yawToTarget = std::atan2(to.x, to.z);
    float pitchToTarget = std::atan2(to.y, std::max(horizontal, 0.01f));
    const sim::WeaponDef* main = self->weapons[0];
    if (main && main->gravity > 0.0f)
    {
        // Lobbed shots: the low ballistic arc (pitch is clamped by the sim).
        const float g = m_defs.movement.gravity * main->gravity;
        const float s = std::clamp(g * horizontal / (main->speed * main->speed), 0.0f, 1.0f);
        pitchToTarget = 0.5f * std::asin(s);
    }
    // A wandering aim error, re-rolled a few times a second.
    bot.errorTimer -= dt;
    if (bot.errorTimer <= 0.0f)
    {
        bot.errorTimer = 0.25f + 0.35f * random();
        bot.errorYaw = (random() * 2.0f - 1.0f) * skill.aimError;
        bot.errorPitch = (random() * 2.0f - 1.0f) * skill.aimError * 0.4f;
    }
    const float wantYaw = yawToTarget + bot.errorYaw;
    const float wantPitch = pitchToTarget + bot.errorPitch;
    bot.aimYaw = ApproachAngle(bot.aimYaw, wantYaw, turretStep);
    bot.aimPitch += std::clamp(wantPitch - bot.aimPitch, -turretStep, turretStep);
    input.aimYaw = bot.aimYaw;
    input.aimPitch = bot.aimPitch;
    if (!goal)
    {
        const float hullError = WrapAngle(yawToTarget - self->hullYaw);
        input.turn = std::clamp(hullError * 2.0f, -1.0f, 1.0f) * 0.7f + bot.wanderTurn * 0.3f;
        input.forward = best > 25.0f ? 0.8f : 0.2f;
    }

    // Fire in bursts, once reacted, in range and roughly on target.
    bot.burstTimer -= dt;
    if (bot.burstTimer < -skill.pause)
    {
        bot.burstTimer = skill.burst * (0.7f + 0.6f * random());
    }
    const bool onTarget = std::abs(WrapAngle(bot.aimYaw - yawToTarget)) < skill.fireCone;
    const bool inRange = best < skill.range;
    const bool canShoot = inRange && onTarget && bot.reaction <= 0.0f && bot.burstTimer > 0.0f && clearShot(*target);
    input.fire = canShoot;

    // Alternate weapon: attack weapons at range, shields up close, heals when hurt.
    const float health = self->hitPoints / std::max(1.0f, self->stats.maxHitPoints);
    if (const sim::WeaponDef* alt = self->weapons[1])
    {
        switch (alt->type)
        {
        case sim::WeaponType::PROJECTILE:
            input.fireAlt = canShoot && alt->gravity == 0.0f && random() < 0.3f;
            break;
        case sim::WeaponType::HITSCAN:
            input.fireAlt = canShoot && (alt->damage > 0.0f || alt->designate > 0.0f) && random() < 0.3f;
            break;
        case sim::WeaponType::SHIELD:
            input.fireAlt = best < 30.0f && health < 0.6f;
            break;
        case sim::WeaponType::AREA:
            input.fireAlt = health < 0.5f;
            break;
        }
    }

    // Active accessory: hold it in short bursts when it helps.
    const bool carrying = m_world.CarriedFlag(self->id) != nullptr;
    if (const sim::AccessoryDef* a = self->active)
    {
        bot.activeTimer -= dt;
        bool want = false;
        switch (a->effect)
        {
        case sim::AccessoryEffect::TURBO:
            want = best > 40.0f || carrying; // a flag carrier runs for home
            break;
        case sim::AccessoryEffect::SHIELD:
            want = (health < 0.5f || carrying) && inRange;
            break;
        case sim::AccessoryEffect::DRONE:
            want = best < a->range;
            break;
        case sim::AccessoryEffect::JUMP_JETS:
            want = random() < 0.01f;
            break;
        default:
            want = inRange;
            break;
        }
        if (want && bot.activeTimer <= -1.0f)
        {
            bot.activeTimer = 1.0f + random();
        }
        input.active = bot.activeTimer > 0.0f && (a->effect != sim::AccessoryEffect::DRONE || bot.activeTimer > 0.9f);
    }
    return input;
}

std::optional<glm::vec3> ServerRoom::BotObjective(const Bot& bot, const sim::Tank& self) const
{
    const auto& flags = m_world.Flags();
    const sim::Flag* own = nullptr;
    for (const sim::Flag& f : flags)
    {
        if (f.team == self.team)
        {
            own = &f;
        }
    }

    // Approach a base through its opening (it faces the middle of the map),
    // not through its walls.
    auto approach = [&](const glm::vec3& home)
    {
        const glm::vec2 out = glm::length(glm::vec2(home.x, home.z)) > 1.0f ? -glm::normalize(glm::vec2(home.x, home.z))
                                                                            : glm::vec2(0.0f, 1.0f);
        const glm::vec2 from{self.position.x - home.x, self.position.z - home.z};
        const float distance = glm::length(from);
        if (distance < 9.0f || glm::dot(from / std::max(distance, 1e-3f), out) > 0.75f)
        {
            return home;
        }
        return home + glm::vec3(out.x, 0.0f, out.y) * 12.0f;
    };

    // Carrying a flag: take it home.
    if (m_world.CarriedFlag(self.id))
    {
        return own ? std::optional(approach(own->home)) : std::nullopt;
    }

    // Our flag is out: recover it (chase the carrier, or touch it where it fell).
    if (own && own->state != sim::Flag::State::HOME &&
        (bot.defender || HorizontalDistance(own->position, self.position) < 40.0f))
    {
        return own->position;
    }

    if (bot.defender)
    {
        if (own && HorizontalDistance(own->home, self.position) > 15.0f)
        {
            return approach(own->home);
        }
        return std::nullopt; // on guard: fight whatever comes
    }

    // Raid the nearest enemy flag that a teammate isn't already carrying.
    const sim::Flag* best = nullptr;
    for (const sim::Flag& f : flags)
    {
        if (f.team == self.team)
        {
            continue;
        }
        if (f.state == sim::Flag::State::CARRIED)
        {
            const sim::Tank* carrier = m_world.FindTank(f.carrier);
            if (carrier && carrier->team == self.team)
            {
                continue;
            }
        }
        if (!best || HorizontalDistance(f.position, self.position) < HorizontalDistance(best->position, self.position))
        {
            best = &f;
        }
    }
    if (!best)
    {
        return std::nullopt;
    }
    return best->state == sim::Flag::State::HOME ? approach(best->home) : best->position;
}

void ServerRoom::LogMatchEvents(const std::vector<sim::SimEvent>& events)
{
    using Type = sim::SimEvent::Type;
    for (const sim::SimEvent& e : events)
    {
        switch (e.type)
        {
        case Type::FLAG_CAPTURED:
            TG_INFO("{}{} captured the {} flag for {}", m_tag, TankName(e.a), sim::TeamName(static_cast<int>(e.index)),
                    sim::TeamName(static_cast<int>(e.b)));
            break;
        case Type::MATCH_STARTED:
            TG_INFO("{}match {} started ({})", m_tag, e.index, sim::ModeName(m_world.Rules().mode));
            break;
        case Type::MATCH_ENDED:
        {
            const sim::MatchState& m = m_world.Match();
            std::string result;
            if (m_world.Rules().teams > 1)
            {
                result = e.index == 0 ? "draw" : std::string(sim::TeamName(static_cast<int>(e.index) - 1)) + " wins";
                for (int team = 0; team < m_world.Rules().teams; ++team)
                {
                    result += std::format(", {} {}", sim::TeamName(team), m.teamScores[static_cast<std::size_t>(team)]);
                }
            }
            else
            {
                result = e.a == 0 ? "draw" : TankName(e.a) + " wins";
            }
            TG_INFO("{}match {} over after {:.0f} s: {}", m_tag, m.number, m.elapsed, result);
            std::vector<const sim::Tank*> board;
            for (const sim::Tank& t : m_world.Tanks())
            {
                board.push_back(&t);
            }
            std::sort(board.begin(), board.end(),
                      [](const auto* a, const auto* b)
                      {
                          return a->score > b->score;
                      });
            for (const sim::Tank* t : board)
            {
                TG_INFO("{}  {:<24} {:<6} score {:>3}  kills {:>3}  deaths {:>3}  captures {}", m_tag, TankName(t->id),
                        m_world.Rules().teams > 1 ? sim::TeamName(t->team) : "", t->score, t->kills, t->deaths,
                        t->captures);
            }
            break;
        }
        default:
            break;
        }
    }
}

void ServerRoom::Tick()
{
    if (!m_world.ScriptsPaused())
    {
        TrimFillBots();
        AddFillBots();
    }
    for (auto& [id, client] : m_clients)
    {
        if (client.joined)
        {
            m_world.SetInput(client.tankId, NextInput(client));
        }
    }
    for (Bot& bot : m_bots)
    {
        m_world.SetInput(bot.tankId, BotInput(bot));
    }

    const bool wasPlaying = m_world.Match().phase == sim::MatchPhase::PLAYING;
    const bool wasHeld = m_world.ScriptsPaused();
    m_world.Step(static_cast<float>(1.0 / sim::TICK_RATE));
    if (wasHeld && m_world.ScriptsPaused())
    {
        // A debugger holds the scripts: the world waits. Players see it frozen.
        if (++m_heldTicks % SNAPSHOT_INTERVAL == 0)
        {
            SendSnapshots();
        }
        return;
    }
    SendHudMessages();
    SendContent();
    const auto& events = m_world.Events();
    LogMatchEvents(events);
    for (const sim::SimEvent& e : events)
    {
        if (e.type == sim::SimEvent::Type::MATCH_STARTED)
        {
            m_matchPlayers.clear(); // everyone starts the new match from nothing
        }
    }
    TrackMatch(wasPlaying, static_cast<float>(1.0 / sim::TICK_RATE));
    for (const sim::SimEvent& e : events)
    {
        if (e.type == sim::SimEvent::Type::MATCH_ENDED)
        {
            FinishMatch();
        }
    }
    m_pendingEvents.insert(m_pendingEvents.end(), events.begin(), events.end());

    if (m_world.TickCount() % SNAPSHOT_INTERVAL == 0)
    {
        m_visibility.Update(m_world, m_pendingEvents, static_cast<float>(SNAPSHOT_INTERVAL / sim::TICK_RATE));
        SendSnapshots();
        if (m_world.TickCount() % RADAR_INTERVAL == 0)
        {
            SendRadar();
        }
    }
}

namespace
{

std::string Hex(std::span<const std::uint8_t> bytes)
{
    static constexpr char DIGITS[] = "0123456789abcdef";
    std::string out;
    for (const std::uint8_t b : bytes)
    {
        out += DIGITS[b >> 4];
        out += DIGITS[b & 15];
    }
    return out;
}

} // namespace

std::string MatchReportJson(const MatchResult& r, const std::array<std::uint8_t, 16>& reportId, std::int64_t endedUnix)
{
    nlohmann::json players = nlohmann::json::array();
    for (const MatchResult::Player& p : r.players)
    {
        players.push_back({{"account_id", p.accountId},
                           {"ticket_id", Hex(p.ticketId)},
                           {"team", p.team},
                           {"score", p.score},
                           {"kills", p.kills},
                           {"deaths", p.deaths},
                           {"captures", p.captures},
                           {"seconds", std::round(p.seconds * 10.0) / 10.0}});
    }
    const nlohmann::json body = {{"report_id", Hex(reportId)},
                                 {"room", r.room},
                                 {"map", r.map},
                                 {"mode", r.mode},
                                 {"teams", r.teams},
                                 {"duration", std::round(r.duration * 10.0) / 10.0},
                                 {"ended", endedUnix},
                                 {"team_scores", r.teamScores},
                                 {"players", std::move(players)}};
    return body.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

void ServerRoom::SetAccount(std::uint32_t clientId, std::int64_t accountId,
                            const std::array<std::uint8_t, 16>& ticketId)
{
    if (const auto it = m_clients.find(clientId); it != m_clients.end())
    {
        it->second.accountId = accountId;
        it->second.ticketId = ticketId;
    }
}

void ServerRoom::SetRankTier(std::uint32_t clientId, std::uint8_t tier)
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end() || it->second.rankTier == tier)
    {
        return;
    }
    it->second.rankTier = tier;
    if (it->second.joined)
    {
        m_world.SetTankRankTier(it->second.tankId, tier);
    }
}

void ServerRoom::TrackMatch(bool wasPlaying, float dt)
{
    if (!wasPlaying)
    {
        return; // between matches nothing counts
    }
    for (const auto& [id, client] : m_clients)
    {
        if (!client.joined || client.accountId == 0)
        {
            continue;
        }
        const sim::Tank* tank = m_world.FindTank(client.tankId);
        if (!tank)
        {
            continue;
        }
        MatchEntry& entry = m_matchPlayers[client.accountId];
        if (entry.tankId != client.tankId && entry.tankId != 0)
        {
            BankStats(entry); // another connection of theirs replaced the old one
        }
        entry.tankId = client.tankId;
        entry.ticketId = client.ticketId;
        entry.name = client.name;
        entry.team = tank->team;
        entry.seconds += dt;
    }
}

void ServerRoom::BankStats(MatchEntry& entry)
{
    if (const sim::Tank* tank = m_world.FindTank(entry.tankId))
    {
        entry.score += tank->score;
        entry.kills += tank->kills;
        entry.deaths += tank->deaths;
        entry.captures += tank->captures;
    }
    entry.tankId = 0;
}

void ServerRoom::FinishMatch()
{
    const sim::MatchState& m = m_world.Match();
    const std::string mode = sim::ModeId(m_world.Rules().mode);
    if (mode != "ffa" && mode != "tdm" && mode != "ctf")
    {
        return; // the lobby isn't a match
    }
    MatchResult result;
    result.room = m_config.name;
    result.map = m_config.mapName;
    result.mode = mode;
    result.teams = std::max(1, m_world.Rules().teams);
    result.duration = m.elapsed;
    for (int t = 0; t < result.teams; ++t)
    {
        result.teamScores.push_back(m.teamScores[static_cast<std::size_t>(t)]);
    }
    for (auto& [account, entry] : m_matchPlayers)
    {
        MatchResult::Player p;
        p.accountId = account;
        p.ticketId = entry.ticketId;
        p.name = entry.name;
        p.team = entry.team;
        p.seconds = entry.seconds;
        p.score = entry.score;
        p.kills = entry.kills;
        p.deaths = entry.deaths;
        p.captures = entry.captures;
        if (const sim::Tank* tank = m_world.FindTank(entry.tankId))
        {
            p.score += tank->score;
            p.kills += tank->kills;
            p.deaths += tank->deaths;
            p.captures += tank->captures;
        }
        result.players.push_back(std::move(p));
    }
    m_matchPlayers.clear();
    if (result.players.size() >= 2)
    {
        m_results.push_back(std::move(result));
    }
}

void ServerRoom::SendHudMessages()
{
    // Script messages, to the players they are for (bots have no screen).
    for (const sim::ScriptMessage& m : m_world.TakeScriptMessages())
    {
        const auto bytes = net::Encode(net::HudMessage{m.text});
        for (const auto& [id, client] : m_clients)
        {
            if (!client.joined)
            {
                continue;
            }
            const sim::Tank* t = m_world.FindTank(client.tankId);
            const bool forThem = m.to == sim::ScriptMessage::To::ALL ||
                                 (m.to == sim::ScriptMessage::To::TANK && m.tank == client.tankId) ||
                                 (m.to == sim::ScriptMessage::To::TEAM && t && t->team == m.team);
            if (forThem)
            {
                Send(id, bytes, true);
            }
        }
    }
}

void ServerRoom::SendRadar()
{
    for (const auto& [id, client] : m_clients)
    {
        if (client.joined)
        {
            Send(id, net::Encode(BuildRadar(m_world, m_visibility, client.tankId)), false);
        }
    }
}

void ServerRoom::SendSnapshots()
{
    // One snapshot per client, cut down to what that client may know.
    const WorldSnapshot full = CaptureSnapshot(m_world, std::exchange(m_pendingEvents, {}));
    for (auto& [id, client] : m_clients)
    {
        if (!client.joined)
        {
            continue;
        }
        WorldSnapshot snapshot = FilterSnapshot(full, m_world, m_visibility, client.tankId);
        const WorldSnapshot* baseline = nullptr;
        for (const WorldSnapshot& past : client.history)
        {
            if (past.tick == client.ackSnapshotTick)
            {
                baseline = &past;
            }
        }
        SnapshotHeader header;
        header.tick = snapshot.tick;
        header.baselineTick = baseline ? baseline->tick : 0;
        header.ackInputSeq = client.lastAppliedSeq;
        header.compact = true;
        header.exactTank = client.tankId;
        Send(id, EncodeSnapshot(header, snapshot, baseline), false);

        snapshot.events.clear(); // baselines never need events
        client.history.push_back(std::move(snapshot));
        while (client.history.size() > SNAPSHOT_HISTORY)
        {
            client.history.pop_front();
        }
    }
}

} // namespace tg::game
