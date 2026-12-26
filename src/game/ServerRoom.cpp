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

namespace tg::game {

namespace {

constexpr std::uint32_t kRadarInterval = 6;      // 10 radar updates/s; a multiple of the snapshot interval
constexpr std::size_t kSnapshotHistory = 64;     // ~2 s of baselines at 30 Hz, per client
constexpr std::size_t kMaxPendingInputs = 8;     // beyond this the client is too far ahead
constexpr std::size_t kPendingAfterTrim = 3;
constexpr std::size_t kMaxDownloadQueue = 512 * 1024; // downloads wait while a slow client has this much coming

// Who m_respawnAt remembers: an account, or on no-auth servers a connection.
std::int64_t respawnKey(std::int64_t accountId, std::uint32_t clientId)
{
    return accountId != 0 ? accountId : -static_cast<std::int64_t>(clientId);
}

struct BotSkillParams {
    float reaction;   // seconds from first sight to first shot
    float turretRate; // rad/s
    float aimError;   // rad, the size of the wandering aim offset
    float fireCone;   // rad: only fire when the turret is this close to on target
    float burst;      // seconds of fire...
    float pause;      // ...then seconds of rest
    float range;      // metres
};

const BotSkillParams& skillParams(BotSkill skill)
{
    static const BotSkillParams kEasy{1.0f, 1.6f, 0.10f, 0.20f, 0.8f, 1.4f, 45.0f};
    static const BotSkillParams kNormal{0.6f, 2.6f, 0.06f, 0.14f, 1.2f, 0.9f, 55.0f};
    static const BotSkillParams kHard{0.3f, 4.5f, 0.03f, 0.10f, 2.0f, 0.4f, 70.0f};
    static const BotSkillParams kTraining{1.8f, 0.9f, 0.20f, 0.28f, 0.5f, 2.4f, 32.0f};
    switch (skill) {
    case BotSkill::Training:
        return kTraining;
    case BotSkill::Easy:
        return kEasy;
    case BotSkill::Hard:
        return kHard;
    default:
        return kNormal;
    }
}

float wrapAngle(float a)
{
    a = std::fmod(a + glm::pi<float>(), glm::two_pi<float>());
    if (a < 0.0f)
        a += glm::two_pi<float>();
    return a - glm::pi<float>();
}

float approachAngle(float from, float to, float maxStep)
{
    return wrapAngle(from + std::clamp(wrapAngle(to - from), -maxStep, maxStep));
}

sim::WorldRules rulesFor(const RoomConfig& c)
{
    sim::WorldRules r;
    r.teams = std::max(1, c.teams);
    r.friendlyFire = c.friendlyFire;
    r.mode = c.mode;
    r.scoreLimit = c.scoreLimit;
    r.timeLimit = c.timeLimit;
    return r;
}

float horizontalDistance(const glm::vec3& a, const glm::vec3& b)
{
    return glm::length(glm::vec2(a.x - b.x, a.z - b.z));
}

} // namespace

std::optional<BotSkill> parseBotSkill(std::string_view text)
{
    if (text == "training")
        return BotSkill::Training;
    if (text == "easy")
        return BotSkill::Easy;
    if (text == "normal")
        return BotSkill::Normal;
    if (text == "hard")
        return BotSkill::Hard;
    return std::nullopt;
}

const char* botSkillName(BotSkill skill)
{
    switch (skill) {
    case BotSkill::Training:
        return "training";
    case BotSkill::Easy:
        return "easy";
    case BotSkill::Hard:
        return "hard";
    default:
        return "normal";
    }
}

std::uint32_t allowedRewind(const LinkState& link)
{
    // The spare ticks cover the wait for the next snapshot and for the next
    // frame at each end.
    constexpr std::uint32_t kSpareTicks = kSnapshotInterval + 2;
    const std::uint32_t ms = std::min(link.pingMs, 1000u) + 2 * std::min(link.jitterMs, 50u);
    const auto ticks = static_cast<std::uint32_t>(std::ceil(static_cast<double>(ms) * sim::kTickRate / 1000.0));
    return std::min(kInterpolationDelayTicks + kSpareTicks + ticks, sim::kMaxRewindTicks);
}

std::string checkMapForMode(const sim::Map& map, sim::GameMode mode, int teams)
{
    if (mode != sim::GameMode::CaptureTheFlag)
        return {};
    for (int team = 0; team < teams; ++team) {
        const bool found = std::any_of(map.entities.begin(), map.entities.end(),
                                       [&](const sim::MapEntity& e) { return e.flag && e.flag->team == team; });
        if (!found)
            return "map '" + map.name + "' has no flag base for team " + std::to_string(team) + " (" +
                   sim::teamName(team) + ")";
    }
    return {};
}

ServerRoom::ServerRoom(const sim::Defs& defs, const sim::Map& map, RoomConfig config)
    : m_defs(defs), m_config(std::move(config)), m_world(defs, map, rulesFor(m_config))
{
    if (!m_config.name.empty())
        m_tag = "[" + m_config.name + "] ";
    // The world settles the rules (free-for-all has exactly one team).
    m_config.teams = m_world.rules().teams;
    m_config.mode = m_world.rules().mode;
    if (!m_config.scripts.empty())
        m_world.setScripts(m_config.scripts);
}

std::string ServerRoom::tankName(std::uint32_t tankId) const
{
    const sim::Tank* t = m_world.findTank(tankId);
    return t && !t->name.empty() ? t->name : "tank " + std::to_string(tankId);
}

std::size_t ServerRoom::playerCount() const
{
    // Loading clients count: their place is kept while they download.
    return static_cast<std::size_t>(std::count_if(m_clients.begin(), m_clients.end(),
                                                  [](const auto& kv) { return kv.second.joined || kv.second.welcomed; }));
}

bool ServerRoom::hasRoom() const
{
    return playerCount() + m_bots.size() < static_cast<std::size_t>(sim::kMaxPlayersPerRoom);
}

std::optional<sim::Loadout> ServerRoom::loadoutOf(std::uint32_t clientId) const
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end())
        return std::nullopt;
    if (const sim::Tank* t = m_world.findTank(it->second.tankId))
        return t->pendingLoadout.value_or(t->loadout);
    return it->second.loadout;
}

std::uint32_t ServerRoom::tankOf(std::uint32_t clientId) const
{
    const auto it = m_clients.find(clientId);
    return it == m_clients.end() ? 0 : it->second.tankId;
}

std::vector<ServerRoom::Member> ServerRoom::members() const
{
    std::vector<Member> out;
    for (const auto& [id, client] : m_clients) {
        if (!client.welcomed && !client.joined)
            continue;
        Member m;
        m.clientId = id;
        m.name = client.name;
        if (client.joined)
            if (const sim::Tank* tank = m_world.findTank(client.tankId))
                m.team = tank->team;
        out.push_back(std::move(m));
    }
    return out;
}

void ServerRoom::send(std::uint32_t clientId, std::vector<std::uint8_t> bytes, bool reliable, bool disconnect)
{
    m_outgoing.push_back({clientId, std::move(bytes), reliable, disconnect});
}

std::vector<OutgoingPacket> ServerRoom::takeOutgoing()
{
    return std::exchange(m_outgoing, {});
}

void ServerRoom::onConnect(std::uint32_t clientId)
{
    m_clients[clientId].id = clientId;
}

void ServerRoom::onDisconnect(std::uint32_t clientId)
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end())
        return;
    if (it->second.joined) {
        TG_INFO("{}'{}' left (client {})", m_tag, it->second.name, clientId);
        removeClientTank(it->second);
    }
    m_clients.erase(it);
}

void ServerRoom::removeClientTank(const Client& client)
{
    // What this does to the match happens between ticks: its events are
    // handled here, since the next tick starts a new list.
    const std::size_t before = m_world.events().size();
    m_world.forfeitTank(client.tankId);
    if (const auto entry = m_matchPlayers.find(client.accountId);
        entry != m_matchPlayers.end() && entry->second.tankId == client.tankId)
        bankStats(entry->second); // their part of this match still counts
    const std::uint64_t now = m_world.tickCount();
    std::erase_if(m_respawnAt, [&](const auto& entry) { return entry.second <= now; });
    if (const sim::Tank* tank = m_world.findTank(client.tankId); tank && !tank->alive && tank->respawnTimer > 0.0f)
        m_respawnAt[respawnKey(client.accountId, client.id)] =
            now + static_cast<std::uint64_t>(std::ceil(tank->respawnTimer * static_cast<float>(sim::kTickRate)));
    m_world.removeTank(client.tankId);
    const auto& all = m_world.events();
    const std::vector<sim::SimEvent> events(all.begin() + static_cast<std::ptrdiff_t>(std::min(before, all.size())),
                                            all.end());
    logMatchEvents(events);
    for (const sim::SimEvent& e : events)
        if (e.type == sim::SimEvent::Type::MatchEnded)
            finishMatch(); // that was the deciding point
    m_pendingEvents.insert(m_pendingEvents.end(), events.begin(), events.end());
}

void ServerRoom::setLink(std::uint32_t clientId, const LinkState& link)
{
    if (const auto it = m_clients.find(clientId); it != m_clients.end())
        it->second.link = link;
}

void ServerRoom::onPacket(std::uint32_t clientId, std::span<const std::uint8_t> bytes)
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end())
        return;
    Client& client = it->second;
    switch (net::peekType(bytes).value_or(net::MessageType{})) {
    case net::MessageType::Hello:
        handleHello(client, bytes);
        break;
    case net::MessageType::Input:
        if (client.joined)
            handleInput(client, bytes);
        break;
    case net::MessageType::LoadoutRequest:
        if (client.joined)
            handleLoadoutRequest(client, bytes);
        break;
    case net::MessageType::ContentRequest:
        if (client.welcomed)
            handleContentRequest(client, bytes);
        break;
    case net::MessageType::Ready:
        if (client.welcomed)
            handleReady(client, bytes);
        break;
    default:
        TG_DEBUG("{}client {}: ignoring unexpected packet ({} bytes)", m_tag, clientId, bytes.size());
        break;
    }
}

int ServerRoom::pickTeam() const
{
    std::vector<int> counts(static_cast<std::size_t>(std::max(1, m_config.teams)), 0);
    for (const sim::Tank& t : m_world.tanks())
        if (t.team >= 0 && static_cast<std::size_t>(t.team) < counts.size())
            ++counts[static_cast<std::size_t>(t.team)];
    return static_cast<int>(std::min_element(counts.begin(), counts.end()) - counts.begin());
}

void ServerRoom::reject(Client& client, const std::string& reason)
{
    TG_WARN("{}client {} rejected: {}", m_tag, client.id, reason);
    send(client.id, net::encode(net::Reject{reason}), true, true);
    client.welcomed = false;
    client.rejected = true;
    client.downloads.clear();
}

void ServerRoom::handleHello(Client& client, std::span<const std::uint8_t> bytes)
{
    if (client.joined || client.welcomed || client.rejected)
        return;
    const auto hello = net::decodeHello(bytes);
    if (!hello)
        return reject(client, "malformed hello");
    if (hello->protocolVersion != net::kProtocolVersion)
        return reject(client, "protocol " + std::to_string(hello->protocolVersion) + " != server protocol " +
                      std::to_string(net::kProtocolVersion));
    if (hello->playerName.empty())
        return reject(client, "empty player name");
    const sim::Loadout loadout = fromWire(hello->loadout);
    if (const std::string why = sim::validateLoadout(m_defs, loadout); !why.empty())
        return reject(client, "invalid loadout: " + why);
    if (!hasRoom())
        return reject(client, "room is full");

    client.welcomed = true;
    client.welcomedTick = m_world.tickCount();
    client.loadout = loadout;
    client.name = hello->playerName;

    net::Welcome welcome;
    welcome.clientId = client.id;
    welcome.tickRate = static_cast<std::uint16_t>(sim::kTickRate);
    welcome.snapshotInterval = kSnapshotInterval;
    welcome.mapName = m_config.mapName;
    welcome.contentHash = m_config.contentHash;
    if (m_config.content)
        welcome.manifest = m_config.content->manifest;
    welcome.teams = static_cast<std::uint8_t>(std::clamp(m_config.teams, 1, 255));
    welcome.friendlyFire = m_config.friendlyFire;
    welcome.mode = static_cast<std::uint8_t>(m_config.mode);
    welcome.scoreLimit = static_cast<std::uint16_t>(std::clamp(m_config.scoreLimit, 0, 65535));
    welcome.timeLimit = m_config.timeLimit;
    send(client.id, net::encode(welcome), true);
    TG_INFO("{}'{}' connected (client {}), loading", m_tag, client.name, client.id);
}

void ServerRoom::handleContentRequest(Client& client, std::span<const std::uint8_t> bytes)
{
    const auto request = net::decodeContentRequest(bytes);
    if (!request)
        return reject(client, "malformed content request");
    const std::size_t entries = m_config.content ? m_config.content->manifest.size() : 0;
    for (const std::uint16_t e : request->entries) {
        if (e >= entries)
            return reject(client, "requested content that isn't in the manifest");
        if (std::find(client.downloads.begin(), client.downloads.end(), e) == client.downloads.end())
            client.downloads.push_back(e);
    }
    // Asking for everything over and over is not loading, it's a bandwidth drain.
    std::uint64_t queued = 0;
    for (const std::uint16_t e : client.downloads)
        queued += m_config.content->manifest[e].size;
    if (client.bytesServed + queued > 2 * m_config.content->totalBytes() + net::kContentChunkBytes)
        return reject(client, "too many content requests");
    TG_INFO("{}client {} downloading {} file{} ({} bytes)", m_tag, client.id, request->entries.size(),
            request->entries.size() == 1 ? "" : "s", queued);
}

void ServerRoom::handleReady(Client& client, std::span<const std::uint8_t> bytes)
{
    if (!net::decodeReady(bytes))
        return reject(client, "malformed ready");
    client.welcomed = false;
    client.downloads.clear();
    client.joined = true;
    float spawnDelay = 0.0f;
    if (const auto left = m_respawnAt.find(respawnKey(client.accountId, client.id)); left != m_respawnAt.end()) {
        if (left->second > m_world.tickCount())
            spawnDelay = static_cast<float>(left->second - m_world.tickCount()) / static_cast<float>(sim::kTickRate);
        m_respawnAt.erase(left);
    }
    client.tankId = m_world.addTank(client.loadout, pickTeam(), spawnDelay);
    m_world.setTankName(client.tankId, client.name);
    m_world.setTankRankTier(client.tankId, client.rankTier);
    client.viewTick = static_cast<std::uint32_t>(m_world.tickCount());
    send(client.id, net::encode(net::Joined{client.tankId, static_cast<std::uint32_t>(m_world.tickCount())}), true);
    TG_INFO("{}'{}' joined as tank {} ({}: {} / {}), client {}", m_tag, client.name, client.tankId, client.loadout.chassis,
            client.loadout.main, client.loadout.alt.empty() ? "-" : client.loadout.alt, client.id);
}

void ServerRoom::sendContent()
{
    const double perTick = static_cast<double>(m_config.contentBytesPerSecond) / sim::kTickRate;
    const auto timeoutTicks = static_cast<std::uint64_t>(std::max(0.0f, m_config.loadTimeout) * sim::kTickRate);
    for (auto& [id, client] : m_clients) {
        if (!client.welcomed)
            continue;
        if (m_world.tickCount() - client.welcomedTick > timeoutTicks) {
            reject(client, "took too long to load");
            continue;
        }
        if (client.downloads.empty()) {
            client.downloadBudget = 0.0;
            continue;
        }
        if (client.link && client.link->queuedBytes > kMaxDownloadQueue)
            continue; // its line is slower than our rate: let it catch up
        // A token bucket: at most a few chunks' burst, then the configured rate.
        client.downloadBudget = std::min(client.downloadBudget + perTick, std::max(perTick, 4.0 * net::kContentChunkBytes));
        while (!client.downloads.empty() && client.downloadBudget > 0.0) {
            const std::uint16_t entry = client.downloads.front();
            const std::vector<std::uint8_t>& file = m_config.content->files[entry];
            if (file.empty()) { // nothing to send (clients don't ask for empty files)
                client.downloads.pop_front();
                continue;
            }
            const std::size_t n = static_cast<std::size_t>(
                std::min<std::uint64_t>(net::kContentChunkBytes, file.size() - client.downloadOffset));
            net::ContentChunk chunk;
            chunk.entry = entry;
            chunk.offset = client.downloadOffset;
            chunk.data.assign(file.begin() + static_cast<std::ptrdiff_t>(client.downloadOffset),
                              file.begin() + static_cast<std::ptrdiff_t>(client.downloadOffset + n));
            send(id, net::encode(chunk), true);
            client.downloadOffset += n;
            client.bytesServed += n;
            client.downloadBudget -= static_cast<double>(n);
            if (client.downloadOffset >= file.size()) {
                client.downloads.pop_front();
                client.downloadOffset = 0;
            }
        }
    }
}

void ServerRoom::handleInput(Client& client, std::span<const std::uint8_t> bytes)
{
    const auto msg = net::decodeInput(bytes);
    if (!msg)
        return;
    client.ackSnapshotTick = std::max(client.ackSnapshotTick, msg->ackSnapshotTick);
    client.viewTick = std::max(client.viewTick, msg->viewTick);
    for (std::size_t i = 0; i < msg->frames.size(); ++i) {
        const std::uint32_t seq = msg->firstSeq + static_cast<std::uint32_t>(i);
        if (seq > client.lastQueuedSeq) {
            client.pending.emplace_back(seq, msg->frames[i]);
            client.lastQueuedSeq = seq;
        }
    }
    // A client running ahead of the server would build up latency: drop the oldest.
    if (client.pending.size() > kMaxPendingInputs)
        client.pending.erase(client.pending.begin(),
                             client.pending.begin() + static_cast<std::ptrdiff_t>(client.pending.size() - kPendingAfterTrim));
}

sim::TankInput ServerRoom::nextInput(Client& client)
{
    if (!client.pending.empty()) {
        const auto [seq, frame] = client.pending.front();
        client.pending.pop_front();
        client.lastAppliedSeq = seq;
        client.lastInput = toTankInput(frame);
    } else {
        // Input late or lost: repeat the last one. (Edge-triggered actions such
        // as deploying a drone don't repeat: the key just stays "held".)
    }
    sim::TankInput input = client.lastInput;
    const auto now = static_cast<std::uint32_t>(m_world.tickCount());
    // The client says what it saw; its connection bounds how old that can be.
    const std::uint32_t most = client.link ? allowedRewind(*client.link) : sim::kMaxRewindTicks;
    input.rewindTicks = client.viewTick < now ? std::min(now - client.viewTick, most) : 0;
    return input;
}

void ServerRoom::handleLoadoutRequest(Client& client, std::span<const std::uint8_t> bytes)
{
    const auto request = net::decodeLoadoutRequest(bytes);
    if (!request)
        return;
    const sim::Loadout loadout = fromWire(request->loadout);
    net::LoadoutResult result;
    if (std::string why = sim::validateLoadout(m_defs, loadout); !why.empty()) {
        result.status = net::LoadoutResult::Status::Refused;
        result.reason = std::move(why);
    } else {
        switch (m_world.requestLoadout(client.tankId, loadout)) {
        case sim::LoadoutChange::Applied:
            result.status = net::LoadoutResult::Status::Applied;
            break;
        case sim::LoadoutChange::Pending:
            result.status = net::LoadoutResult::Status::PendingRespawn;
            break;
        case sim::LoadoutChange::Invalid:
            result.status = net::LoadoutResult::Status::Refused;
            result.reason = "unknown parts";
            break;
        case sim::LoadoutChange::Refused:
            result.status = net::LoadoutResult::Status::Refused;
            result.reason = "not allowed by this room's rules";
            break;
        }
    }
    send(client.id, net::encode(result), true);
}

std::uint32_t ServerRoom::addBot(const std::string& presetOrChassis)
{
    sim::Loadout loadout;
    std::string role = presetOrChassis;
    if (const auto preset = m_defs.presets.find(presetOrChassis); preset != m_defs.presets.end()) {
        loadout = preset->second.loadout;
        role = preset->second.name;
    } else if (m_defs.findChassis(presetOrChassis)) {
        loadout = m_defs.defaultLoadout(presetOrChassis);
    } else {
        return 0;
    }
    const std::uint32_t id = m_world.addTank(loadout, pickTeam());
    if (id == 0)
        return 0;
    ++m_botCount;
    m_world.setTankName(id, "Bot " + std::to_string(m_botCount) + " (" + role + ")");
    m_world.setTankBot(id, true);
    // In each team, every third bot guards the base; the rest go for the flag.
    Bot bot{id};
    const sim::Tank* tank = m_world.findTank(id);
    const auto teammates = std::count_if(m_bots.begin(), m_bots.end(), [&](const Bot& b) {
        const sim::Tank* t = m_world.findTank(b.tankId);
        return t && tank && t->team == tank->team;
    });
    bot.defender = teammates % 3 == 1;
    m_bots.push_back(bot);
    return id;
}

sim::TankInput ServerRoom::botInput(Bot& bot)
{
    auto random = [&] {
        m_rng = m_rng * 1664525u + 1013904223u;
        return static_cast<float>(m_rng >> 8) / static_cast<float>(1u << 24); // 0..1
    };

    sim::TankInput input;
    const sim::Tank* self = m_world.findTank(bot.tankId);
    if (!self || !self->alive) {
        bot.aimInitialized = false; // the turret starts from the new spawn's heading
        bot.targetId = 0;
        return input;
    }

    const float dt = 1.0f / static_cast<float>(sim::kTickRate);
    const BotSkillParams& skill = skillParams(m_config.botSkill);

    // Target: the nearest enemy the bot can see, by the same rules as a player
    // (with a single team, everyone is an enemy). It keeps its current target
    // while that stays in sight, unless another is much closer; a new target
    // takes a moment to react to.
    auto visible = [&](const sim::Tank& t) { return m_visibility.visible(self->id, t.id); };
    // Seen is not enough to shoot: the gun needs a clear line to the turret.
    auto clearShot = [&](const sim::Tank& t) {
        const glm::vec3 from = self->turretPivot();
        const glm::vec3 to = t.turretPivot() - from;
        const float d = glm::length(to);
        return d < 1e-3f || m_world.raycastStatic(from, to / d, d) >= d - 0.3f;
    };
    const sim::Tank* target = nullptr;
    float best = std::numeric_limits<float>::max();
    const sim::Tank* current = nullptr;
    for (const sim::Tank& t : m_world.tanks()) {
        if (!t.alive || !m_world.isEnemy(self->team, self->id, t.team, t.id))
            continue;
        float d = glm::distance(t.position, self->position);
        if (d > 150.0f || !visible(t))
            continue;
        if (!clearShot(t))
            d *= 2.0f; // seen over a wall: only worth it if nothing else is
        if (t.id == bot.targetId)
            current = &t;
        if (d < best) {
            best = d;
            target = &t;
        }
    }
    if (current && target != current && best > 0.6f * glm::distance(current->position, self->position))
        target = current;
    if (target)
        best = glm::distance(target->position, self->position);
    if (!target) {
        bot.targetId = 0;
    } else if (target->id != bot.targetId) {
        bot.targetId = target->id;
        bot.reaction = skill.reaction * (0.75f + 0.5f * random());
    }
    bot.reaction -= dt;

    // The turret turns at a limited rate from where it points now.
    if (!bot.aimInitialized) {
        bot.aimYaw = self->aimYaw;
        bot.aimPitch = self->aimPitch;
        bot.aimInitialized = true;
    }
    bot.wanderTimer -= dt;
    if (bot.wanderTimer <= 0.0f) {
        bot.wanderTimer = 1.5f + 2.0f * random();
        bot.wanderTurn = random() * 2.0f - 1.0f;
    }

    // Where to drive: capture-the-flag objectives first, else the nearest enemy.
    std::optional<glm::vec3> goal;
    if (m_world.rules().mode == sim::GameMode::CaptureTheFlag)
        goal = botObjective(bot, *self);
    if (goal) {
        const glm::vec3 to = *goal - self->position;
        const float distance = horizontalDistance(*goal, self->position);
        float desired = std::atan2(to.x, to.z);
        // Steer round walls: two feelers a tank's width apart.
        const float lookAhead = std::min(distance, 10.0f);
        auto clear = [&](float yaw) {
            const glm::vec3 dir = sim::forwardFromYaw(yaw);
            const glm::vec3 side{dir.z, 0.0f, -dir.x};
            const glm::vec3 eye = self->position + glm::vec3(0.0f, 1.0f, 0.0f);
            const float half = self->chassis->collisionRadius;
            // raycastDrive: a ramp the tank can climb is not in the way.
            return m_world.raycastDrive(eye + side * half, dir, lookAhead) >= lookAhead - 0.01f &&
                   m_world.raycastDrive(eye - side * half, dir, lookAhead) >= lookAhead - 0.01f;
        };
        if (!clear(desired)) {
            bool found = false;
            for (float offset : {0.4f, 0.8f, 1.2f, 1.6f}) {
                for (int sign : {bot.side, -bot.side}) {
                    if (clear(desired + offset * static_cast<float>(sign))) {
                        desired += offset * static_cast<float>(sign);
                        bot.side = sign;
                        found = true;
                        break;
                    }
                }
                if (found)
                    break;
            }
        }
        const float hullError = wrapAngle(desired - self->hullYaw);
        input.turn = std::clamp(hullError * 2.5f, -1.0f, 1.0f) * 0.9f + bot.wanderTurn * 0.1f;
        input.forward = distance > 2.0f ? (std::abs(hullError) > 1.2f ? 0.3f : 1.0f) : 0.2f;

        // No progress for a second: back off and turn the other way.
        bot.stuckCheck -= dt;
        if (bot.stuckCheck <= 0.0f) {
            bot.stuckCheck = 1.0f;
            if (input.forward > 0.5f && horizontalDistance(self->position, bot.lastPosition) < 1.5f) {
                bot.reverseTimer = 0.8f;
                bot.side = -bot.side;
            }
            bot.lastPosition = self->position;
        }
        if (bot.reverseTimer > 0.0f) {
            bot.reverseTimer -= dt;
            input.forward = -1.0f;
            input.turn = static_cast<float>(bot.side);
        }
    }

    const float turretStep = skill.turretRate * dt;
    if (!target) {
        if (!goal) {
            input.forward = 0.6f;
            input.turn = bot.wanderTurn;
        }
        bot.aimYaw = approachAngle(bot.aimYaw, self->hullYaw, turretStep);
        bot.aimPitch += std::clamp(-bot.aimPitch, -turretStep, turretStep);
        input.aimYaw = bot.aimYaw;
        input.aimPitch = bot.aimPitch;
        bot.burstTimer = 0.0f;
        return input;
    }

    const glm::vec3 to = target->turretPivot() - self->turretPivot();
    const float horizontal = std::sqrt(to.x * to.x + to.z * to.z);
    const float yawToTarget = std::atan2(to.x, to.z);
    float pitchToTarget = std::atan2(to.y, std::max(horizontal, 0.01f));
    const sim::WeaponDef* main = self->weapons[0];
    if (main && main->gravity > 0.0f) {
        // Lobbed shots: the low ballistic arc (pitch is clamped by the sim).
        const float g = m_defs.movement.gravity * main->gravity;
        const float s = std::clamp(g * horizontal / (main->speed * main->speed), 0.0f, 1.0f);
        pitchToTarget = 0.5f * std::asin(s);
    }
    // A wandering aim error, re-rolled a few times a second.
    bot.errorTimer -= dt;
    if (bot.errorTimer <= 0.0f) {
        bot.errorTimer = 0.25f + 0.35f * random();
        bot.errorYaw = (random() * 2.0f - 1.0f) * skill.aimError;
        bot.errorPitch = (random() * 2.0f - 1.0f) * skill.aimError * 0.4f;
    }
    const float wantYaw = yawToTarget + bot.errorYaw;
    const float wantPitch = pitchToTarget + bot.errorPitch;
    bot.aimYaw = approachAngle(bot.aimYaw, wantYaw, turretStep);
    bot.aimPitch += std::clamp(wantPitch - bot.aimPitch, -turretStep, turretStep);
    input.aimYaw = bot.aimYaw;
    input.aimPitch = bot.aimPitch;
    if (!goal) {
        const float hullError = wrapAngle(yawToTarget - self->hullYaw);
        input.turn = std::clamp(hullError * 2.0f, -1.0f, 1.0f) * 0.7f + bot.wanderTurn * 0.3f;
        input.forward = best > 25.0f ? 0.8f : 0.2f;
    }

    // Fire in bursts, once reacted, in range and roughly on target.
    bot.burstTimer -= dt;
    if (bot.burstTimer < -skill.pause)
        bot.burstTimer = skill.burst * (0.7f + 0.6f * random());
    const bool onTarget = std::abs(wrapAngle(bot.aimYaw - yawToTarget)) < skill.fireCone;
    const bool inRange = best < skill.range;
    const bool canShoot = inRange && onTarget && bot.reaction <= 0.0f && bot.burstTimer > 0.0f && clearShot(*target);
    input.fire = canShoot;

    // Alternate weapon: attack weapons at range, shields up close, heals when hurt.
    const float health = self->hitPoints / std::max(1.0f, self->stats.maxHitPoints);
    if (const sim::WeaponDef* alt = self->weapons[1]) {
        switch (alt->type) {
        case sim::WeaponType::Projectile:
            input.fireAlt = canShoot && alt->gravity == 0.0f && random() < 0.3f;
            break;
        case sim::WeaponType::Hitscan:
            input.fireAlt = canShoot && (alt->damage > 0.0f || alt->designate > 0.0f) && random() < 0.3f;
            break;
        case sim::WeaponType::Shield:
            input.fireAlt = best < 30.0f && health < 0.6f;
            break;
        case sim::WeaponType::Area:
            input.fireAlt = health < 0.5f;
            break;
        }
    }

    // Active accessory: hold it in short bursts when it helps.
    const bool carrying = m_world.carriedFlag(self->id) != nullptr;
    if (const sim::AccessoryDef* a = self->active) {
        bot.activeTimer -= dt;
        bool want = false;
        switch (a->effect) {
        case sim::AccessoryEffect::Turbo:
            want = best > 40.0f || carrying; // a flag carrier runs for home
            break;
        case sim::AccessoryEffect::Shield:
            want = (health < 0.5f || carrying) && inRange;
            break;
        case sim::AccessoryEffect::Drone:
            want = best < a->range;
            break;
        case sim::AccessoryEffect::JumpJets:
            want = random() < 0.01f;
            break;
        default:
            want = inRange;
            break;
        }
        if (want && bot.activeTimer <= -1.0f)
            bot.activeTimer = 1.0f + random();
        input.active = bot.activeTimer > 0.0f && (a->effect != sim::AccessoryEffect::Drone || bot.activeTimer > 0.9f);
    }
    return input;
}

std::optional<glm::vec3> ServerRoom::botObjective(const Bot& bot, const sim::Tank& self) const
{
    const auto& flags = m_world.flags();
    const sim::Flag* own = nullptr;
    for (const sim::Flag& f : flags)
        if (f.team == self.team)
            own = &f;

    // Approach a base through its opening (it faces the middle of the map),
    // not through its walls.
    auto approach = [&](const glm::vec3& home) {
        const glm::vec2 out = glm::length(glm::vec2(home.x, home.z)) > 1.0f
                                  ? -glm::normalize(glm::vec2(home.x, home.z))
                                  : glm::vec2(0.0f, 1.0f);
        const glm::vec2 from{self.position.x - home.x, self.position.z - home.z};
        const float distance = glm::length(from);
        if (distance < 9.0f || glm::dot(from / std::max(distance, 1e-3f), out) > 0.75f)
            return home;
        return home + glm::vec3(out.x, 0.0f, out.y) * 12.0f;
    };

    // Carrying a flag: take it home.
    if (m_world.carriedFlag(self.id))
        return own ? std::optional(approach(own->home)) : std::nullopt;

    // Our flag is out: recover it (chase the carrier, or touch it where it fell).
    if (own && own->state != sim::Flag::State::Home && (bot.defender || horizontalDistance(own->position, self.position) < 40.0f))
        return own->position;

    if (bot.defender) {
        if (own && horizontalDistance(own->home, self.position) > 15.0f)
            return approach(own->home);
        return std::nullopt; // on guard: fight whatever comes
    }

    // Raid the nearest enemy flag that a teammate isn't already carrying.
    const sim::Flag* best = nullptr;
    for (const sim::Flag& f : flags) {
        if (f.team == self.team)
            continue;
        if (f.state == sim::Flag::State::Carried) {
            const sim::Tank* carrier = m_world.findTank(f.carrier);
            if (carrier && carrier->team == self.team)
                continue;
        }
        if (!best || horizontalDistance(f.position, self.position) < horizontalDistance(best->position, self.position))
            best = &f;
    }
    if (!best)
        return std::nullopt;
    return best->state == sim::Flag::State::Home ? approach(best->home) : best->position;
}

void ServerRoom::logMatchEvents(const std::vector<sim::SimEvent>& events)
{
    using Type = sim::SimEvent::Type;
    for (const sim::SimEvent& e : events) {
        switch (e.type) {
        case Type::FlagCaptured:
            TG_INFO("{}{} captured the {} flag for {}", m_tag, tankName(e.a), sim::teamName(static_cast<int>(e.index)),
                    sim::teamName(static_cast<int>(e.b)));
            break;
        case Type::MatchStarted:
            TG_INFO("{}match {} started ({})", m_tag, e.index, sim::modeName(m_world.rules().mode));
            break;
        case Type::MatchEnded: {
            const sim::MatchState& m = m_world.match();
            std::string result;
            if (m_world.rules().teams > 1) {
                result = e.index == 0 ? "draw" : std::string(sim::teamName(static_cast<int>(e.index) - 1)) + " wins";
                for (int team = 0; team < m_world.rules().teams; ++team)
                    result += std::format(", {} {}", sim::teamName(team), m.teamScores[static_cast<std::size_t>(team)]);
            } else {
                result = e.a == 0 ? "draw" : tankName(e.a) + " wins";
            }
            TG_INFO("{}match {} over after {:.0f} s: {}", m_tag, m.number, m.elapsed, result);
            std::vector<const sim::Tank*> board;
            for (const sim::Tank& t : m_world.tanks())
                board.push_back(&t);
            std::sort(board.begin(), board.end(), [](const auto* a, const auto* b) { return a->score > b->score; });
            for (const sim::Tank* t : board)
                TG_INFO("{}  {:<24} {:<6} score {:>3}  kills {:>3}  deaths {:>3}  captures {}", m_tag, tankName(t->id),
                        m_world.rules().teams > 1 ? sim::teamName(t->team) : "", t->score, t->kills, t->deaths,
                        t->captures);
            break;
        }
        default:
            break;
        }
    }
}

void ServerRoom::tick()
{
    for (auto& [id, client] : m_clients)
        if (client.joined)
            m_world.setInput(client.tankId, nextInput(client));
    for (Bot& bot : m_bots)
        m_world.setInput(bot.tankId, botInput(bot));

    const bool wasPlaying = m_world.match().phase == sim::MatchPhase::Playing;
    const bool wasHeld = m_world.scriptsPaused();
    m_world.step(static_cast<float>(1.0 / sim::kTickRate));
    if (wasHeld && m_world.scriptsPaused()) {
        // A debugger holds the scripts: the world waits. Players see it frozen.
        if (++m_heldTicks % kSnapshotInterval == 0)
            sendSnapshots();
        return;
    }
    sendHudMessages();
    sendContent();
    const auto& events = m_world.events();
    logMatchEvents(events);
    for (const sim::SimEvent& e : events)
        if (e.type == sim::SimEvent::Type::MatchStarted)
            m_matchPlayers.clear(); // everyone starts the new match from nothing
    trackMatch(wasPlaying, static_cast<float>(1.0 / sim::kTickRate));
    for (const sim::SimEvent& e : events)
        if (e.type == sim::SimEvent::Type::MatchEnded)
            finishMatch();
    m_pendingEvents.insert(m_pendingEvents.end(), events.begin(), events.end());

    if (m_world.tickCount() % kSnapshotInterval == 0) {
        m_visibility.update(m_world, m_pendingEvents, static_cast<float>(kSnapshotInterval / sim::kTickRate));
        sendSnapshots();
        if (m_world.tickCount() % kRadarInterval == 0)
            sendRadar();
    }
}

namespace {

std::string hex(std::span<const std::uint8_t> bytes)
{
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    for (const std::uint8_t b : bytes) {
        out += kDigits[b >> 4];
        out += kDigits[b & 15];
    }
    return out;
}

} // namespace

std::string matchReportJson(const MatchResult& r, const std::array<std::uint8_t, 16>& reportId,
                            std::int64_t endedUnix)
{
    nlohmann::json players = nlohmann::json::array();
    for (const MatchResult::Player& p : r.players)
        players.push_back({{"account_id", p.accountId},
                           {"ticket_id", hex(p.ticketId)},
                           {"team", p.team},
                           {"score", p.score},
                           {"kills", p.kills},
                           {"deaths", p.deaths},
                           {"captures", p.captures},
                           {"seconds", std::round(p.seconds * 10.0) / 10.0}});
    const nlohmann::json body = {{"report_id", hex(reportId)},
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

void ServerRoom::setAccount(std::uint32_t clientId, std::int64_t accountId,
                            const std::array<std::uint8_t, 16>& ticketId)
{
    if (const auto it = m_clients.find(clientId); it != m_clients.end()) {
        it->second.accountId = accountId;
        it->second.ticketId = ticketId;
    }
}

void ServerRoom::setRankTier(std::uint32_t clientId, std::uint8_t tier)
{
    const auto it = m_clients.find(clientId);
    if (it == m_clients.end() || it->second.rankTier == tier)
        return;
    it->second.rankTier = tier;
    if (it->second.joined)
        m_world.setTankRankTier(it->second.tankId, tier);
}

void ServerRoom::trackMatch(bool wasPlaying, float dt)
{
    if (!wasPlaying)
        return; // between matches nothing counts
    for (const auto& [id, client] : m_clients) {
        if (!client.joined || client.accountId == 0)
            continue;
        const sim::Tank* tank = m_world.findTank(client.tankId);
        if (!tank)
            continue;
        MatchEntry& entry = m_matchPlayers[client.accountId];
        if (entry.tankId != client.tankId && entry.tankId != 0)
            bankStats(entry); // another connection of theirs replaced the old one
        entry.tankId = client.tankId;
        entry.ticketId = client.ticketId;
        entry.name = client.name;
        entry.team = tank->team;
        entry.seconds += dt;
    }
}

void ServerRoom::bankStats(MatchEntry& entry)
{
    if (const sim::Tank* tank = m_world.findTank(entry.tankId)) {
        entry.score += tank->score;
        entry.kills += tank->kills;
        entry.deaths += tank->deaths;
        entry.captures += tank->captures;
    }
    entry.tankId = 0;
}

void ServerRoom::finishMatch()
{
    const sim::MatchState& m = m_world.match();
    const std::string mode = sim::modeId(m_world.rules().mode);
    if (mode != "ffa" && mode != "tdm" && mode != "ctf")
        return; // the lobby isn't a match
    MatchResult result;
    result.room = m_config.name;
    result.map = m_config.mapName;
    result.mode = mode;
    result.teams = std::max(1, m_world.rules().teams);
    result.duration = m.elapsed;
    for (int t = 0; t < result.teams; ++t)
        result.teamScores.push_back(m.teamScores[static_cast<std::size_t>(t)]);
    for (auto& [account, entry] : m_matchPlayers) {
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
        if (const sim::Tank* tank = m_world.findTank(entry.tankId)) {
            p.score += tank->score;
            p.kills += tank->kills;
            p.deaths += tank->deaths;
            p.captures += tank->captures;
        }
        result.players.push_back(std::move(p));
    }
    m_matchPlayers.clear();
    if (result.players.size() >= 2)
        m_results.push_back(std::move(result));
}

void ServerRoom::sendHudMessages()
{
    // Script messages, to the players they are for (bots have no screen).
    for (const sim::ScriptMessage& m : m_world.takeScriptMessages()) {
        const auto bytes = net::encode(net::HudMessage{m.text});
        for (const auto& [id, client] : m_clients) {
            if (!client.joined)
                continue;
            const sim::Tank* t = m_world.findTank(client.tankId);
            const bool forThem = m.to == sim::ScriptMessage::To::All ||
                                 (m.to == sim::ScriptMessage::To::Tank && m.tank == client.tankId) ||
                                 (m.to == sim::ScriptMessage::To::Team && t && t->team == m.team);
            if (forThem)
                send(id, bytes, true);
        }
    }
}

void ServerRoom::sendRadar()
{
    for (const auto& [id, client] : m_clients)
        if (client.joined)
            send(id, net::encode(buildRadar(m_world, m_visibility, client.tankId)), false);
}

void ServerRoom::sendSnapshots()
{
    // One snapshot per client, cut down to what that client may know.
    const WorldSnapshot full = captureSnapshot(m_world, std::exchange(m_pendingEvents, {}));
    for (auto& [id, client] : m_clients) {
        if (!client.joined)
            continue;
        WorldSnapshot snapshot = filterSnapshot(full, m_world, m_visibility, client.tankId);
        const WorldSnapshot* baseline = nullptr;
        for (const WorldSnapshot& past : client.history)
            if (past.tick == client.ackSnapshotTick)
                baseline = &past;
        SnapshotHeader header;
        header.tick = snapshot.tick;
        header.baselineTick = baseline ? baseline->tick : 0;
        header.ackInputSeq = client.lastAppliedSeq;
        header.compact = true;
        header.exactTank = client.tankId;
        send(id, encodeSnapshot(header, snapshot, baseline), false);

        snapshot.events.clear(); // baselines never need events
        client.history.push_back(std::move(snapshot));
        while (client.history.size() > kSnapshotHistory)
            client.history.pop_front();
    }
}

} // namespace tg::game
