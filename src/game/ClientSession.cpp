#include "game/ClientSession.h"

#include "core/Log.h"
#include "game/Interest.h"
#include "game/Protocol.h"

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace tg::game
{

namespace
{

constexpr std::size_t SNAPSHOT_BUFFER = 64;
constexpr std::size_t MAX_PENDING_INPUTS = 128;
constexpr std::size_t INPUT_REDUNDANCY = 4; // frames per Input message
constexpr float SNAP_CORRECTION_DISTANCE = 5.0f;

float WrapAngle(float a)
{
    a = std::fmod(a + glm::pi<float>(), glm::two_pi<float>());
    if (a < 0.0f)
    {
        a += glm::two_pi<float>();
    }
    return a - glm::pi<float>();
}

float LerpAngle(float a, float b, float t)
{
    return a + WrapAngle(b - a) * t;
}

sim::Tank LerpTank(const sim::Tank& a, const sim::Tank& b, float t)
{
    sim::Tank r = b;
    r.position = glm::mix(a.position, b.position, t);
    r.hullYaw = LerpAngle(a.hullYaw, b.hullYaw, t);
    r.aimYaw = LerpAngle(a.aimYaw, b.aimYaw, t);
    r.aimPitch = glm::mix(a.aimPitch, b.aimPitch, t);
    // A respawn is a teleport, and a tank coming into or out of view has no
    // position on one side: don't slide across the map.
    if (a.alive != b.alive || a.hidden != b.hidden || glm::distance(a.position, b.position) > 10.0f)
    {
        r = t < 0.5f ? a : b;
    }
    return r;
}

} // namespace

ClientSession::ClientSession(const sim::Defs& defs, net::Hello hello) : m_defs(defs), m_hello(std::move(hello))
{
}

std::vector<std::uint8_t> ClientSession::HelloPacket() const
{
    return net::Encode(m_hello);
}

void ClientSession::OnPacket(std::span<const std::uint8_t> bytes)
{
    switch (net::PeekType(bytes).value_or(net::MessageType{}))
    {
    case net::MessageType::WELCOME:
        if (m_state != State::REJECTED)
        {
            if (const auto welcome = net::DecodeWelcome(bytes))
            {
                if (m_state != State::CONNECTING)
                { // a new room
                    ForgetRoom();
                    ++m_roomChanges;
                }
                m_welcome = *welcome;
                m_dt = 1.0f / static_cast<float>(std::max<std::uint16_t>(welcome->tickRate, 1));
                m_state = ApplyRoomWeapons() ? State::WELCOMED : State::REJECTED;
            }
        }
        break;
    case net::MessageType::ROOM_LIST:
        if (auto list = net::DecodeRoomList(bytes))
        {
            m_roomList = std::move(*list);
            ++m_roomListsReceived;
        }
        break;
    case net::MessageType::ROOM_RESULT:
        if (auto result = net::DecodeRoomResult(bytes))
        {
            m_roomResult = std::move(*result);
        }
        break;
    case net::MessageType::JOINED:
        if (m_state == State::JOINING)
        {
            if (const auto joined = net::DecodeJoined(bytes))
            {
                m_tankId = joined->tankId;
                m_state = State::PLAYING;
            }
        }
        break;
    case net::MessageType::REJECT:
        if (const auto reject = net::DecodeReject(bytes))
        {
            m_rejectReason = reject->reason;
            m_state = State::REJECTED;
        }
        break;
    case net::MessageType::SNAPSHOT:
        if (m_state == State::PLAYING)
        {
            HandleSnapshot(bytes);
        }
        break;
    case net::MessageType::RADAR_UPDATE:
        if (m_state == State::PLAYING)
        {
            HandleRadar(bytes);
        }
        break;
    case net::MessageType::LOADOUT_RESULT:
        if (auto result = net::DecodeLoadoutResult(bytes))
        {
            m_loadoutResult = std::move(*result);
        }
        break;
    case net::MessageType::HUD_MESSAGE:
        if (auto message = net::DecodeHudMessage(bytes); message && m_hudMessages.size() < 64)
        {
            m_hudMessages.push_back(std::move(message->text));
        }
        break;
    case net::MessageType::CHAT_MESSAGE:
        if (auto message = net::DecodeChatMessage(bytes); message && m_chat.size() < 256)
        {
            m_chat.push_back(std::move(*message));
        }
        break;
    default:
        break;
    }
}

std::vector<std::uint8_t> ClientSession::RoomListRequest(bool subscribe) const
{
    return net::Encode(net::RoomListRequest{subscribe});
}

std::vector<std::uint8_t> ClientSession::JoinRoom(std::uint32_t roomId) const
{
    return net::Encode(net::JoinRoom{roomId});
}

std::vector<std::uint8_t> ClientSession::ChatSend(net::ChatChannel channel, const std::string& text,
                                                  const std::string& to) const
{
    net::ChatSend msg;
    msg.channel = channel;
    msg.to = to;
    msg.text = text;
    return net::Encode(msg);
}

std::vector<std::uint8_t> ClientSession::LeaveRoom() const
{
    return net::Encode(net::LeaveRoom{});
}

std::vector<std::uint8_t> ClientSession::CreateRoom(const net::CreateRoom& room) const
{
    return net::Encode(room);
}

bool ClientSession::ApplyRoomWeapons()
{
    m_ownDefs = !m_welcome.weapons.empty();
    if (!m_ownDefs)
    {
        return true;
    }
    std::vector<sim::WeaponOverride> overrides;
    for (const net::WeaponOverride& w : m_welcome.weapons)
    {
        overrides.push_back({w.weapon, w.field, w.value});
    }
    m_roomDefs = m_defs;
    if (const std::string why = sim::ApplyWeaponOverrides(m_roomDefs, overrides); !why.empty())
    {
        m_rejectReason = "the room's weapon values don't fit our game rules (data/defs): " + why;
        return false;
    }
    return true;
}

void ClientSession::ForgetRoom()
{
    m_world.reset();
    m_tankId = 0;
    m_loadoutResult.reset();
    m_snapshots.clear();
    m_radar.clear();
    m_serverTime = 0.0;
    m_haveTime = false;
    m_pendingInputs.clear();
    m_predictTick = 0;
    m_predicted = {};
    m_prevPredicted = {};
    m_hasPredicted = false;
    m_correction = glm::vec3(0.0f);
    m_lastCorrection = 0.0f;
    m_eventQueue.clear();
    m_readyEvents.clear();
}

std::vector<std::uint8_t> ClientSession::Start(const sim::Map& map, bool waitToSpawn)
{
    sim::WorldRules rules;
    rules.teams = std::max(1, int{m_welcome.teams});
    rules.friendlyFire = m_welcome.friendlyFire;
    rules.mode = static_cast<sim::GameMode>(std::min<int>(m_welcome.mode, sim::GAME_MODE_COUNT - 1));
    rules.scoreLimit = m_welcome.scoreLimit;
    rules.timeLimit = m_welcome.timeLimit;
    rules.modeScript = false; // the server runs the rules; this World only predicts
    m_world = std::make_unique<sim::World>(GetDefs(), map, rules);
    m_state = State::JOINING;
    return net::Encode(net::Ready{waitToSpawn});
}

const WorldSnapshot* ClientSession::FindSnapshot(std::uint32_t tick) const
{
    for (const WorldSnapshot& s : m_snapshots)
    {
        if (s.tick == tick)
        {
            return &s;
        }
    }
    return nullptr;
}

void ClientSession::HandleSnapshot(std::span<const std::uint8_t> bytes)
{
    const auto header = PeekSnapshotHeader(bytes);
    if (!header)
    {
        return;
    }
    if (!m_snapshots.empty() && header->tick <= m_snapshots.back().tick)
    {
        ++m_snapshotsDropped; // late or duplicate
        return;
    }
    const WorldSnapshot* baseline = header->baselineTick ? FindSnapshot(header->baselineTick) : nullptr;
    auto snapshot = DecodeSnapshot(bytes, baseline, GetDefs());
    if (!snapshot)
    {
        ++m_snapshotsDropped;
        return;
    }
    ++m_snapshotsReceived;

    if (!m_haveTime)
    {
        m_serverTime = snapshot->tick;
        m_haveTime = true;
    }
    for (std::size_t i = 0; i < snapshot->targets.size(); ++i)
    {
        m_world->SetTargetState(i, snapshot->targets[i].alive, snapshot->targets[i].hitPoints);
    }
    for (std::size_t i = 0; i < snapshot->movers.size(); ++i)
    {
        m_world->SetMoverState(i, snapshot->movers[i]);
    }
    for (const sim::SimEvent& e : snapshot->events)
    {
        // Our own shots and beams were already shown when we predicted them.
        if ((e.type == sim::SimEvent::Type::SHOT_FIRED || e.type == sim::SimEvent::Type::BEAM) && e.a == LocalTankId())
        {
            continue;
        }
        m_eventQueue.emplace_back(snapshot->tick, e);
    }
    Reconcile(*snapshot, header->ackInputSeq);

    m_snapshots.push_back(std::move(*snapshot));
    while (m_snapshots.size() > SNAPSHOT_BUFFER)
    {
        m_snapshots.pop_front();
    }
}

void ClientSession::HandleRadar(std::span<const std::uint8_t> bytes)
{
    auto update = net::DecodeRadarUpdate(bytes);
    if (!update || (!m_radar.empty() && update->tick <= m_radar.back().tick))
    {
        return; // undecodable, late or duplicate
    }
    m_radar.push_back(std::move(*update));
    while (m_radar.size() > 4)
    {
        m_radar.pop_front();
    }
}

RadarView ToRadarView(const net::RadarUpdate& update)
{
    RadarView v;
    v.valid = true;
    v.jammed = update.jammed;
    for (const net::RadarContact& c : update.contacts)
    {
        v.blips.push_back({c.id, RadarPosition(c), RadarHeading(c), c.flags});
    }
    return v;
}

RadarView ClientSession::Radar() const
{
    if (m_radar.empty())
    {
        return {};
    }
    // The pair of updates around the render time; past the newest, hold it.
    const double rt = RenderTick();
    const net::RadarUpdate* a = &m_radar.back();
    const net::RadarUpdate* b = &m_radar.back();
    if (rt <= m_radar.front().tick)
    {
        a = b = &m_radar.front();
    }
    for (std::size_t i = 0; i + 1 < m_radar.size(); ++i)
    {
        if (m_radar[i].tick <= rt && m_radar[i + 1].tick >= rt)
        {
            a = &m_radar[i];
            b = &m_radar[i + 1];
        }
    }
    const float t =
        b->tick > a->tick ? std::clamp(static_cast<float>((rt - a->tick) / (b->tick - a->tick)), 0.0f, 1.0f) : 1.0f;
    RadarView v = ToRadarView(*b);
    for (RadarBlip& blip : v.blips)
    {
        for (const net::RadarContact& c : a->contacts)
        {
            if (c.id == blip.id)
            {
                const glm::vec3 from = RadarPosition(c);
                if (glm::distance(from, blip.position) < 10.0f)
                { // not a respawn
                    blip.position = glm::mix(from, blip.position, t);
                    blip.heading = LerpAngle(RadarHeading(c), blip.heading, t);
                }
                break;
            }
        }
    }
    return v;
}

void ClientSession::Reconcile(const WorldSnapshot& snapshot, std::uint32_t ackInputSeq)
{
    while (!m_pendingInputs.empty() && m_pendingInputs.front().first <= ackInputSeq)
    {
        m_pendingInputs.pop_front();
    }

    const sim::Tank* authoritative = snapshot.FindTank(LocalTankId());
    if (!authoritative)
    {
        m_hasPredicted = false;
        return;
    }

    const bool hadPrediction = m_hasPredicted && m_predicted.alive;
    const glm::vec3 before = m_predicted.position;

    // Replay inputs the server hasn't applied yet on top of its state. The
    // server applies them one a tick from the snapshot's, after moving the
    // movers, so the replay does the same.
    m_predicted = *authoritative;
    m_predictTick = snapshot.tick;
    for (const auto& [seq, frame] : m_pendingInputs)
    {
        m_world->PredictMovers(m_predicted, m_predictTick++);
        m_world->AdvanceTank(m_predicted, ToTankInput(frame), m_dt);
    }
    if (m_pendingInputs.empty())
    {
        m_world->PoseMovers(m_predictTick);
    }

    if (!m_hasPredicted || !hadPrediction || !m_predicted.alive)
    {
        m_prevPredicted = m_predicted;
        m_correction = glm::vec3(0.0f);
        m_lastCorrection = 0.0f;
    }
    else
    {
        const glm::vec3 delta = m_predicted.position - before;
        m_lastCorrection = glm::length(delta);
        if (m_lastCorrection > SNAP_CORRECTION_DISTANCE)
        {
            m_prevPredicted = m_predicted; // too far to smooth: snap
            m_correction = glm::vec3(0.0f);
        }
        else
        {
            // Keep the drawn position continuous and blend the error away.
            m_prevPredicted.position += delta;
            m_correction -= delta;
        }
    }
    m_hasPredicted = true;
}

std::vector<std::uint8_t> ClientSession::Tick(const sim::TankInput& input)
{
    const net::InputFrame frame = Quantize(input);
    const std::uint32_t seq = m_nextSeq++;
    m_pendingInputs.emplace_back(seq, frame);
    while (m_pendingInputs.size() > MAX_PENDING_INPUTS)
    {
        m_pendingInputs.pop_front();
    }

    if (m_hasPredicted)
    {
        m_prevPredicted = m_predicted;
        m_world->PredictMovers(m_predicted, m_predictTick++);
        const unsigned fired = m_world->AdvanceTank(m_predicted, ToTankInput(frame), m_dt);
        if (fired & sim::World::FIRED_MAIN)
        {
            PredictShot(0);
        }
        if (fired & sim::World::FIRED_ALT)
        {
            PredictShot(1);
        }
    }

    net::InputMessage msg;
    msg.ackSnapshotTick = m_snapshots.empty() ? 0 : m_snapshots.back().tick;
    msg.viewTick = static_cast<std::uint32_t>(std::max(0.0, std::floor(RenderTick())));
    const std::size_t count = std::min(INPUT_REDUNDANCY, m_pendingInputs.size());
    msg.firstSeq = seq - static_cast<std::uint32_t>(count) + 1;
    for (std::size_t i = m_pendingInputs.size() - count; i < m_pendingInputs.size(); ++i)
    {
        msg.frames.push_back(m_pendingInputs[i].second);
    }
    return net::Encode(msg);
}

std::vector<std::uint8_t> ClientSession::LoadoutRequest(const sim::Loadout& loadout) const
{
    return net::Encode(net::LoadoutRequest{ToWire(loadout)});
}

void ClientSession::PredictShot(int slot)
{
    const sim::WeaponDef* w = m_predicted.weapons[static_cast<std::size_t>(slot)];
    if (!w)
    {
        return;
    }
    const glm::vec3 muzzle = m_predicted.Muzzle();
    sim::SimEvent shot{sim::SimEvent::Type::SHOT_FIRED, LocalTankId(), 0, static_cast<std::size_t>(slot), 0.0f, muzzle};
    shot.weapon = w->index;
    m_readyEvents.push_back(shot);
    if (w->type != sim::WeaponType::HITSCAN)
    {
        return;
    }

    // Show the beam at once: against the map and the tanks as we currently draw them.
    const glm::vec3 dir = m_predicted.AimDirection();
    float distance = m_world->RaycastStatic(muzzle, dir, w->range);
    const glm::vec3 end = muzzle + dir * distance;
    for (const sim::Tank& t : View(1.0f).tanks)
    {
        if (t.id == LocalTankId() || !t.alive || t.hidden || !t.chassis)
        {
            continue;
        }
        if (const auto hit = sim::SweepSphereBox(muzzle, end, 0.0f, t.Hitbox()))
        {
            distance = std::min(distance, *hit * glm::distance(muzzle, end));
        }
    }
    sim::SimEvent beam{sim::SimEvent::Type::BEAM, LocalTankId(), 0, static_cast<std::size_t>(slot), 0.0f, muzzle};
    beam.end = muzzle + dir * distance;
    beam.weapon = w->index;
    m_readyEvents.push_back(beam);
}

void ClientSession::AdvanceTime(double seconds)
{
    if (m_haveTime && !m_snapshots.empty())
    {
        m_serverTime += seconds * static_cast<double>(m_welcome.tickRate);
        // Track the newest snapshot: jump if far off, otherwise drift gently.
        const double error = static_cast<double>(m_snapshots.back().tick) - m_serverTime;
        if (std::abs(error) > 30.0)
        {
            m_serverTime += error;
        }
        else
        {
            m_serverTime += error * std::min(1.0, seconds * 2.0);
        }
    }
    m_correction *= static_cast<float>(std::exp(-seconds * 12.0));

    const double now = RenderTick();
    while (!m_eventQueue.empty() && m_eventQueue.front().first <= now)
    {
        m_readyEvents.push_back(m_eventQueue.front().second);
        m_eventQueue.pop_front();
    }
}

double ClientSession::RenderTick() const
{
    return m_serverTime - static_cast<double>(INTERPOLATION_DELAY_TICKS);
}

std::vector<sim::SimEvent> ClientSession::TakeEvents()
{
    return std::exchange(m_readyEvents, {});
}

ClientView ClientSession::View(float alpha) const
{
    ClientView v;
    if (m_snapshots.empty())
    {
        return v;
    }

    // Bracketing snapshots around the render time.
    const double rt = RenderTick();
    const WorldSnapshot* a = &m_snapshots.front();
    const WorldSnapshot* b = &m_snapshots.front();
    for (const WorldSnapshot& s : m_snapshots)
    {
        if (s.tick <= rt)
        {
            a = &s;
        }
        if (s.tick >= rt)
        {
            b = &s;
            break;
        }
        b = &s; // render time is past the newest snapshot: hold the newest
    }
    const float t = b->tick > a->tick ? static_cast<float>((rt - a->tick) / (b->tick - a->tick)) : 1.0f;
    const float tickSeconds = m_dt;

    for (const sim::Tank& tb : b->tanks)
    {
        if (tb.id == LocalTankId())
        {
            continue;
        }
        const sim::Tank* ta = a->FindTank(tb.id);
        v.tanks.push_back(ta ? LerpTank(*ta, tb, std::clamp(t, 0.0f, 1.0f)) : tb);
    }
    if (m_hasPredicted)
    {
        sim::Tank local = m_predicted;
        local.position = glm::mix(m_prevPredicted.position, m_predicted.position, alpha) + m_correction;
        local.hullYaw = LerpAngle(m_prevPredicted.hullYaw, m_predicted.hullYaw, alpha);
        v.tanks.push_back(local);
    }

    // Where a projectile from snapshot tick `tick` is at time `at` (ticks): its flight
    // extrapolated, or nothing if it isn't fired yet, has expired, or would be past a wall.
    const float gravity = m_defs.movement.gravity;
    auto place = [&](const sim::Projectile& p, std::uint64_t tick, double at) -> std::optional<glm::vec3>
    {
        const float dt = static_cast<float>((at - static_cast<double>(tick)) * tickSeconds);
        const float age = p.weapon ? std::max(0.0f, p.weapon->lifetime - p.timeLeft) : 1e9f;
        if (dt < -age || dt > p.timeLeft)
        {
            return std::nullopt;
        }
        glm::vec3 position = p.position + p.velocity * dt;
        if (p.weapon && p.weapon->gravity > 0.0f)
        {
            position.y -= 0.5f * gravity * p.weapon->gravity * dt * dt;
        }
        if (dt > 0.0f)
        {
            const glm::vec3 step = position - p.position;
            const float length = glm::length(step);
            if (length > 1e-4f && m_world->RaycastStatic(p.position, step / length, length) < length)
            {
                return std::nullopt;
            }
        }
        return position;
    };
    // The same, with its velocity then (lobbed shots tip over as they fall), so
    // it can be drawn facing where it flies.
    auto placed = [&](const sim::Projectile& p, std::uint64_t tick, double at) -> std::optional<sim::Projectile>
    {
        const auto position = place(p, tick, at);
        if (!position)
        {
            return std::nullopt;
        }
        sim::Projectile q = p;
        q.position = *position;
        if (p.weapon && p.weapon->gravity > 0.0f)
        {
            q.velocity.y -=
                gravity * p.weapon->gravity * static_cast<float>((at - static_cast<double>(tick)) * tickSeconds);
        }
        return q;
    };

    // Our own projectiles live on the predicted timeline, like our tank, so they
    // leave the muzzle as drawn instead of trailing ~100 ms behind it. The
    // prediction is the newest snapshot plus the inputs the server hasn't applied.
    const std::uint32_t me = LocalTankId();
    const bool ownAhead = m_hasPredicted && me != 0;
    if (ownAhead)
    {
        const WorldSnapshot& newest = m_snapshots.back();
        const double predictedTick =
            static_cast<double>(newest.tick) + static_cast<double>(m_pendingInputs.size()) - 1.0 + alpha;
        for (const sim::Projectile& p : newest.projectiles)
        {
            if (p.owner != me)
            {
                continue;
            }
            if (const auto q = placed(p, newest.tick, predictedTick))
            {
                v.projectiles.push_back(*q);
            }
        }
    }

    // Everyone else's fly in straight lines (or arcs), so place them exactly at
    // render time; one first seen in `b` may not have been fired yet at `rt`.
    for (const sim::Projectile& pb : b->projectiles)
    {
        if (ownAhead && pb.owner == me)
        {
            continue;
        }
        sim::Projectile p = pb;
        if (const sim::Projectile* pa = a->FindProjectile(pb.id))
        {
            p.position = glm::mix(pa->position, pb.position, std::clamp(t, 0.0f, 1.0f));
            p.velocity = glm::mix(pa->velocity, pb.velocity, std::clamp(t, 0.0f, 1.0f));
        }
        else if (const auto q = placed(pb, b->tick, rt))
        {
            p = *q;
        }
        else
        {
            continue;
        }
        v.projectiles.push_back(p);
    }
    v.drones = b->drones;
    v.pickups = b->pickups;
    v.match = b->match;
    v.flags = b->flags;
    // A carried flag rides on its carrier as drawn (the local tank is predicted).
    for (sim::Flag& f : v.flags)
    {
        if (f.state == sim::Flag::State::CARRIED)
        {
            for (const sim::Tank& carrier : v.tanks)
            {
                if (carrier.id == f.carrier && !carrier.hidden)
                {
                    f.position = carrier.position;
                }
            }
        }
    }
    for (const sim::Projectile& pa : a->projectiles)
    {
        if (b->FindProjectile(pa.id) || a == b || (ownAhead && pa.owner == me))
        {
            continue;
        }
        // Gone by `b` (it hit something): keep it until it would have arrived.
        if (t < 0.5f)
        {
            sim::Projectile p = pa;
            p.position = pa.position + pa.velocity * static_cast<float>((rt - a->tick) * tickSeconds);
            v.projectiles.push_back(p);
        }
    }
    return v;
}

ClientStats ClientSession::Stats() const
{
    ClientStats s;
    s.newestSnapshotTick = m_snapshots.empty() ? 0 : m_snapshots.back().tick;
    s.renderTick = RenderTick();
    s.pendingInputs = m_pendingInputs.size();
    s.lastCorrection = m_lastCorrection;
    s.snapshotsReceived = m_snapshotsReceived;
    s.snapshotsDropped = m_snapshotsDropped;
    return s;
}

} // namespace tg::game
