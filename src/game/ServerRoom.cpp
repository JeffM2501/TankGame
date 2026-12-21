#include "game/ServerRoom.h"

#include "core/Log.h"
#include "game/Protocol.h"
#include "net/Net.h"
#include "sim/SimConfig.h"

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace tg::game {

namespace {

constexpr std::size_t kSnapshotHistory = 64;     // ~2 s of baselines at 30 Hz
constexpr std::size_t kMaxPendingInputs = 8;     // beyond this the client is too far ahead
constexpr std::size_t kPendingAfterTrim = 3;
constexpr float kBotFireRange = 60.0f;

float wrapAngle(float a)
{
    a = std::fmod(a + glm::pi<float>(), glm::two_pi<float>());
    if (a < 0.0f)
        a += glm::two_pi<float>();
    return a - glm::pi<float>();
}

} // namespace

ServerRoom::ServerRoom(const sim::Defs& defs, const sim::Map& map, RoomConfig config)
    : m_defs(defs), m_config(std::move(config)), m_world(defs, map)
{
}

std::size_t ServerRoom::playerCount() const
{
    return static_cast<std::size_t>(
        std::count_if(m_clients.begin(), m_clients.end(), [](const auto& kv) { return kv.second.joined; }));
}

std::uint32_t ServerRoom::tankOf(std::uint32_t clientId) const
{
    const auto it = m_clients.find(clientId);
    return it == m_clients.end() ? 0 : it->second.tankId;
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
        TG_INFO("'{}' left (client {})", it->second.name, clientId);
        m_world.removeTank(it->second.tankId);
    }
    m_clients.erase(it);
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
    default:
        TG_DEBUG("client {}: ignoring unexpected packet ({} bytes)", clientId, bytes.size());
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

void ServerRoom::handleHello(Client& client, std::span<const std::uint8_t> bytes)
{
    if (client.joined)
        return;
    const auto hello = net::decodeHello(bytes);
    auto reject = [&](const std::string& reason) {
        TG_WARN("client {} rejected: {}", client.id, reason);
        send(client.id, net::encode(net::Reject{reason}), true, true);
    };
    if (!hello)
        return reject("malformed hello");
    if (hello->protocolVersion != net::kProtocolVersion)
        return reject("protocol " + std::to_string(hello->protocolVersion) + " != server protocol " +
                      std::to_string(net::kProtocolVersion));
    if (hello->playerName.empty())
        return reject("empty player name");
    if (!m_defs.findChassis(hello->chassis) || !m_defs.findWeapon(hello->weapon))
        return reject("unknown chassis or weapon");
    if (playerCount() + m_bots.size() >= static_cast<std::size_t>(sim::kMaxPlayersPerRoom))
        return reject("room is full");

    client.tankId = m_world.addTank(hello->chassis, hello->weapon, pickTeam());
    client.joined = true;
    client.name = hello->playerName;
    client.viewTick = static_cast<std::uint32_t>(m_world.tickCount());

    net::Welcome welcome;
    welcome.clientId = client.id;
    welcome.tankId = client.tankId;
    welcome.tickRate = static_cast<std::uint16_t>(sim::kTickRate);
    welcome.snapshotInterval = kSnapshotInterval;
    welcome.serverTick = static_cast<std::uint32_t>(m_world.tickCount());
    welcome.mapName = m_config.mapName;
    welcome.contentHash = m_config.contentHash;
    send(client.id, net::encode(welcome), true);
    TG_INFO("'{}' joined as tank {} ({} / {}), client {}", client.name, client.tankId, hello->chassis, hello->weapon,
            client.id);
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
        // Input late or lost: repeat the last one (but don't repeat a jump).
        client.lastInput.jump = false;
    }
    sim::TankInput input = client.lastInput;
    const auto now = static_cast<std::uint32_t>(m_world.tickCount());
    input.rewindTicks = client.viewTick < now ? std::min(now - client.viewTick, sim::kMaxRewindTicks) : 0;
    return input;
}

std::uint32_t ServerRoom::addBot(const std::string& chassis, const std::string& weapon)
{
    const std::uint32_t id = m_world.addTank(chassis, weapon, pickTeam());
    if (id != 0)
        m_bots.push_back(Bot{id});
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
    if (!self || !self->alive)
        return input;

    // Nearest live enemy (with a single team, everyone is an enemy).
    const sim::Tank* target = nullptr;
    float best = std::numeric_limits<float>::max();
    for (const sim::Tank& t : m_world.tanks()) {
        if (t.id == self->id || !t.alive || (m_config.teams > 1 && t.team == self->team))
            continue;
        const float d = glm::distance(t.position, self->position);
        if (d < best) {
            best = d;
            target = &t;
        }
    }

    const float dt = 1.0f / static_cast<float>(sim::kTickRate);
    bot.wanderTimer -= dt;
    if (bot.wanderTimer <= 0.0f) {
        bot.wanderTimer = 1.5f + 2.0f * random();
        bot.wanderTurn = random() * 2.0f - 1.0f;
    }

    if (!target) {
        input.forward = 0.6f;
        input.turn = bot.wanderTurn;
        input.aimYaw = self->hullYaw;
        return input;
    }

    const glm::vec3 to = target->turretPivot() - self->turretPivot();
    const float horizontal = std::sqrt(to.x * to.x + to.z * to.z);
    const float yawToTarget = std::atan2(to.x, to.z);
    input.aimYaw = yawToTarget + (random() - 0.5f) * 0.08f;
    input.aimPitch = std::atan2(to.y, std::max(horizontal, 0.01f));
    const float hullError = wrapAngle(yawToTarget - self->hullYaw);
    input.turn = std::clamp(hullError * 2.0f, -1.0f, 1.0f) * 0.7f + bot.wanderTurn * 0.3f;
    input.forward = best > 25.0f ? 0.8f : 0.2f;
    input.fire = best < kBotFireRange && random() < 0.5f;
    return input;
}

void ServerRoom::tick()
{
    for (auto& [id, client] : m_clients)
        if (client.joined)
            m_world.setInput(client.tankId, nextInput(client));
    for (Bot& bot : m_bots)
        m_world.setInput(bot.tankId, botInput(bot));

    m_world.step(static_cast<float>(1.0 / sim::kTickRate));
    const auto& events = m_world.events();
    m_pendingEvents.insert(m_pendingEvents.end(), events.begin(), events.end());

    if (m_world.tickCount() % kSnapshotInterval == 0)
        sendSnapshots();
}

void ServerRoom::sendSnapshots()
{
    auto snapshot = std::make_shared<const WorldSnapshot>(captureSnapshot(m_world, std::exchange(m_pendingEvents, {})));

    for (const auto& [id, client] : m_clients) {
        if (!client.joined)
            continue;
        const WorldSnapshot* baseline = nullptr;
        for (const auto& past : m_history)
            if (past->tick == client.ackSnapshotTick)
                baseline = past.get();
        SnapshotHeader header;
        header.tick = snapshot->tick;
        header.baselineTick = baseline ? baseline->tick : 0;
        header.ackInputSeq = client.lastAppliedSeq;
        send(id, encodeSnapshot(header, *snapshot, baseline), false);
    }

    m_history.push_back(std::move(snapshot));
    while (m_history.size() > kSnapshotHistory)
        m_history.pop_front();
}

} // namespace tg::game
