#include "sim/World.h"

#include "sim/SimConfig.h"
#include "sim/WorldScripts.h"

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace tg::sim
{

namespace
{

constexpr float MIN_PITCH = glm::radians(-10.0f);
constexpr float MAX_PITCH = glm::radians(30.0f);
constexpr int COLLISION_ITERATIONS = 4;
constexpr glm::vec3 DRONE_SIZE{1.2f, 1.2f, 1.2f};
constexpr float DRONE_MUZZLE_HEIGHT = 1.0f;

float WrapAngle(float a)
{
    a = std::fmod(a + glm::pi<float>(), glm::two_pi<float>());
    if (a < 0.0f)
    {
        a += glm::two_pi<float>();
    }
    return a - glm::pi<float>();
}

// Closest point of a (yaw-rotated) box to p.
glm::vec3 ClosestPointOnBox(const CollisionBox& box, const glm::vec3& p)
{
    const glm::vec3 c = box.Center();
    const glm::vec3 local = glm::clamp(RotateY(p - c, -box.yaw), -box.half, box.half);
    return c + RotateY(local, box.yaw);
}

// Rotates unit vector `from` towards unit vector `to` by at most maxAngle radians.
glm::vec3 TurnTowards(const glm::vec3& from, const glm::vec3& to, float maxAngle)
{
    const float cosAngle = std::clamp(glm::dot(from, to), -1.0f, 1.0f);
    const float angle = std::acos(cosAngle);
    if (angle <= maxAngle)
    {
        return to;
    }
    glm::vec3 axis = glm::cross(from, to);
    if (glm::dot(axis, axis) < 1e-8f)
    {
        axis = std::abs(from.y) < 0.9f ? glm::cross(from, glm::vec3(0, 1, 0)) : glm::cross(from, glm::vec3(1, 0, 0));
    }
    axis = glm::normalize(axis);
    return glm::normalize(from * std::cos(maxAngle) + glm::cross(axis, from) * std::sin(maxAngle));
}

} // namespace

// ---------------------------------------------------------------------------
// Tank, drone helpers
// ---------------------------------------------------------------------------

glm::vec3 Tank::TurretPivot() const
{
    return position + RotateY(chassis->turretPivot, hullYaw);
}

glm::vec3 Tank::AimDirection() const
{
    return DirectionFromYawPitch(aimYaw, aimPitch);
}

glm::vec3 Tank::Muzzle() const
{
    return TurretPivot() + AimDirection() * chassis->muzzleLength;
}

CollisionBox Tank::Hitbox() const
{
    return CollisionBox::FromSize(position, chassis->hitbox, hullYaw);
}

CollisionBox Drone::Hitbox() const
{
    return CollisionBox::FromSize(position, DRONE_SIZE, 0.0f);
}

glm::vec3 Drone::Muzzle() const
{
    return position + glm::vec3(0.0f, DRONE_MUZZLE_HEIGHT, 0.0f) + ForwardFromYaw(aimYaw) * 0.9f;
}

bool ApplyLoadout(const Defs& defs, const Loadout& loadout, Tank& tank)
{
    const ChassisDef* chassis = defs.FindChassis(loadout.chassis);
    const WeaponDef* main = defs.FindWeapon(loadout.main);
    const WeaponDef* alt = loadout.alt.empty() ? nullptr : defs.FindWeapon(loadout.alt);
    const AccessoryDef* active = loadout.active.empty() ? nullptr : defs.FindAccessory(loadout.active);
    if (!chassis || !main || (!loadout.alt.empty() && !alt) || (!loadout.active.empty() && !active))
    {
        return false;
    }
    std::vector<const AccessoryDef*> passives;
    for (const std::string& id : loadout.passives)
    {
        const AccessoryDef* a = defs.FindAccessory(id);
        if (!a)
        {
            return false;
        }
        passives.push_back(a);
    }

    tank.loadout = loadout;
    tank.chassis = chassis;
    tank.weapons = {main, alt};
    tank.active = active;
    tank.passives = std::move(passives);

    TankStats s;
    s.maxHitPoints = chassis->hitPoints;
    s.capacitor = chassis->capacitor;
    s.recharge = chassis->recharge;
    float ammoMultiplier = 1.0f;
    float pickupMultiplier = 1.0f;
    for (const AccessoryDef* p : tank.passives)
    {
        s.maxHitPoints *= p->hitPointsMultiplier;
        s.capacitor *= p->capacitorMultiplier;
        s.recharge *= p->rechargeMultiplier;
        s.speedMultiplier *= p->speedMultiplier;
        ammoMultiplier *= p->ammoMultiplier;
        pickupMultiplier *= p->pickupRadiusMultiplier;
    }
    s.pickupRadius = defs.pickups.radius * pickupMultiplier;
    for (int slot = 0; slot < WEAPON_SLOTS; ++slot)
    {
        const WeaponDef* w = tank.weapons[slot];
        s.maxAmmo[slot] = w && w->UsesAmmo() ? static_cast<int>(std::lround(w->specialAmmo * ammoMultiplier)) : 0;
    }
    tank.stats = s;
    return true;
}

// ---------------------------------------------------------------------------
// World setup and tank management
// ---------------------------------------------------------------------------

World::World(const Defs& defs, const Map& map, WorldRules rules) : m_defs(defs), m_map(map), m_rules(rules)
{
    m_rules.teams = std::clamp(m_rules.teams, 1, MAX_TEAMS);
    if (m_rules.mode == GameMode::LOBBY)
    {
        m_rules.teams = 1; // everyone together
    }
    else if (m_rules.mode == GameMode::FREE_FOR_ALL || m_rules.teams == 1)
    {
        m_rules.mode = GameMode::FREE_FOR_ALL;
        m_rules.teams = 1;
    }
    auto shapeKind = [](ShapeType type)
    {
        return type == ShapeType::RAMP       ? ShapeKind::RAMP
               : type == ShapeType::CYLINDER ? ShapeKind::CYLINDER
                                             : ShapeKind::BOX;
    };
    for (std::size_t i = 0; i < m_map.entities.size(); ++i)
    {
        const MapEntity& e = m_map.entities[i];
        const float yaw = glm::radians(e.transform.yawDegrees);
        if (e.model)
        {
            for (const PlacedShape& c : e.model->colliders)
            {
                m_solids.push_back(Solid{e.id,
                                         CollisionShape::Make(shapeKind(c.shape.type), c.transform.position,
                                                              c.shape.size, glm::radians(c.transform.yawDegrees)),
                                         c.shape.material, false});
            }
        }
        if (e.shape)
        {
            const auto box = CollisionBox::FromSize(e.transform.position, e.shape->size, yaw);
            if (e.target)
            { // targets are boxes (the map parser checks)
                Target t;
                t.entity = e.id;
                t.box = box;
                t.maxHitPoints = t.hitPoints = e.target->hitPoints;
                t.respawnTime = e.target->respawnTime;
                m_targets.push_back(t);
            }
            else
            {
                m_solids.push_back(Solid{
                    e.id, CollisionShape::Make(shapeKind(e.shape->type), e.transform.position, e.shape->size, yaw),
                    e.shape->material});
            }
        }
        if (e.spawn)
        {
            m_spawns.push_back(SpawnPoint{e.transform.position, yaw, e.spawn->team, e.spawn->radius});
        }
        if (e.pickup)
        {
            PickupSpawner s;
            s.position = e.transform.position;
            s.type = e.pickup->type;
            s.respawnTime = e.pickup->respawnTime;
            m_spawners.push_back(s);
            AddPickup(s.type, s.position, -1.0f, static_cast<int>(m_spawners.size() - 1));
        }
        // Flags only exist in capture the flag, and only for teams in play.
        if (e.flag && m_rules.mode == GameMode::CAPTURE_THE_FLAG && e.flag->team < m_rules.teams)
        {
            Flag f;
            f.team = e.flag->team;
            f.home = f.position = e.transform.position;
            m_flags.push_back(f);
        }
    }
    if (m_spawns.empty())
    {
        m_spawns.push_back(SpawnPoint{});
    }

    // Movers take every solid of their entity (its shape and its model's colliders).
    for (std::size_t i = 0; i < m_map.entities.size(); ++i)
    {
        const MapEntity& e = m_map.entities[i];
        if (!e.mover)
        {
            continue;
        }
        Mover m;
        m.entity = e.id;
        m.entityIndex = i;
        m.mode = e.mover->mode;
        m.path = e.mover->path;
        m.pathTicks = static_cast<std::uint32_t>(std::max(1.0, std::round(m.path.back().time * TICK_RATE)));
        m.holdTicks = static_cast<std::uint32_t>(std::max(0.0, std::round(e.mover->hold * TICK_RATE)));
        m.pivot = e.transform.position;
        m.restYaw = glm::radians(e.transform.yawDegrees);
        m.state.running = m.mode != MoverMode::TRIGGERED;
        for (std::size_t s = 0; s < m_solids.size(); ++s)
        {
            if (m_solids[s].entity == e.id)
            {
                m_solids[s].mover = static_cast<int>(m_movers.size());
                m.parts.push_back({static_cast<std::uint32_t>(s), m_solids[s].shape});
            }
        }
        m_movers.push_back(std::move(m));
    }
    for (std::size_t i = 0; i < m_map.entities.size(); ++i)
    {
        const MapEntity& e = m_map.entities[i];
        if (!e.trigger)
        {
            continue;
        }
        TriggerZone z;
        z.entity = e.id;
        z.entityIndex = i;
        z.zone = CollisionShape::Make(ShapeKind::BOX, e.transform.position, e.trigger->size,
                                      glm::radians(e.transform.yawDegrees));
        z.team = e.trigger->team;
        for (const Guid& id : e.trigger->movers)
        {
            for (std::size_t m = 0; m < m_movers.size(); ++m)
            {
                if (m_movers[m].entity == id)
                {
                    z.movers.push_back(static_cast<std::uint32_t>(m));
                }
            }
        }
        m_triggers.push_back(std::move(z));
    }

    // The grid holds the solids that never move.
    std::vector<CollisionShape> shapes;
    shapes.reserve(m_solids.size());
    for (std::size_t s = 0; s < m_solids.size(); ++s)
    {
        if (m_solids[s].mover >= 0)
        {
            m_moverSolids.push_back(static_cast<std::uint32_t>(s));
        }
        else
        {
            m_gridSolids.push_back(static_cast<std::uint32_t>(s));
            shapes.push_back(m_solids[s].shape);
        }
    }
    m_grid.Build(shapes);
    m_flagDroppedFor.assign(m_flags.size(), 0.0f);
    if (m_rules.modeScript)
    {
        SetScripts({});
    }
}

World::~World() = default;

// ---------------------------------------------------------------------------
// Scripts
// ---------------------------------------------------------------------------

void World::SetScripts(std::vector<std::shared_ptr<const script::Program>> layers)
{
    std::function<void(bool, const std::string&)> sink;
    if (m_scripts)
    {
        sink = m_scripts->sink;
    }
    m_scripts.reset();
    const auto& stock = m_defs.modeScripts[static_cast<std::size_t>(m_rules.mode)];
    if (m_rules.modeScript && stock)
    {
        layers.insert(layers.begin(), stock);
    }
    if (layers.empty())
    {
        return;
    }
    m_scripts = std::make_unique<WorldScripts>(*this, std::move(layers));
    m_scripts->sink = std::move(sink);
    if (m_scripts->Wants(ScriptEvent::MATCH_STARTED))
    {
        m_scripts->Queue(ScriptEvent::MATCH_STARTED, {});
    }
    for (const Tank& t : m_tanks) // tanks already in the room
    {
        if (m_scripts->Wants(ScriptEvent::PLAYER_JOINED))
        {
            m_scripts->Queue(ScriptEvent::PLAYER_JOINED, {script::Value::Tank(t.id)});
        }
    }
}

std::vector<ScriptMessage> World::TakeScriptMessages()
{
    return std::exchange(m_scriptMessages, {});
}

void World::SetScriptLog(std::function<void(bool error, const std::string& line)> sink)
{
    if (m_scripts)
    {
        m_scripts->sink = std::move(sink);
    }
}

std::size_t World::ScriptErrorCount() const
{
    return m_scripts ? m_scripts->ErrorCount() : 0;
}

const script::Runtime* World::ScriptRuntime() const
{
    return m_scripts ? &m_scripts->GetRuntime() : nullptr;
}

script::Runtime* World::ScriptRuntime()
{
    return m_scripts ? &m_scripts->GetRuntime() : nullptr;
}

bool World::ScriptsPaused() const
{
    return m_scripts && m_scripts->GetRuntime().IsPaused();
}

void World::FlushScripts()
{
    if (m_scripts)
    {
        m_scripts->Flush();
    }
}

std::uint32_t World::NextRandom()
{
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return m_rng;
}

void World::SetTankBot(std::uint32_t id, bool bot)
{
    if (Tank* t = FindTankMutable(id))
    {
        t->bot = bot;
    }
}

// ---------------------------------------------------------------------------
// Movers and triggers
// ---------------------------------------------------------------------------

namespace
{

// Ticks from a mover's start tick to `tick`. The start is a 32-bit tick count
// that can lie "before 0" (a run reversed early in a room's life), so the
// difference wraps like the counter does.
std::int64_t TicksSinceStart(std::uint64_t tick, std::uint32_t start)
{
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(tick) - start);
}

double TicksSinceStart(double tick, std::uint32_t start)
{
    const double whole = std::floor(std::max(0.0, tick));
    return static_cast<double>(TicksSinceStart(static_cast<std::uint64_t>(whole), start)) +
           (std::max(0.0, tick) - whole);
}

} // namespace

MoverPose Mover::PoseAt(double tick) const
{
    const double tau = std::max(0.0, TicksSinceStart(tick, state.startTick));
    const double d = pathTicks;
    const double h = holdTicks;
    double t = 0.0; // ticks along the path
    switch (mode)
    {
    case MoverMode::LOOP:
        t = std::fmod(tau, d);
        break;
    case MoverMode::PING_PONG:
    {
        const double p = std::fmod(tau, 2.0 * d);
        t = p <= d ? p : 2.0 * d - p;
        break;
    }
    case MoverMode::TRIGGERED:
        if (!state.running)
        {
            t = 0.0;
        }
        else if (tau < d)
        {
            t = tau;
        }
        else if (tau < d + h)
        {
            t = d;
        }
        else if (tau < 2.0 * d + h)
        {
            t = 2.0 * d + h - tau;
        }
        break;
    }
    const float seconds = static_cast<float>(t / d * static_cast<double>(path.back().time));
    std::size_t k = 0;
    while (k + 2 < path.size() && path[k + 1].time <= seconds)
    {
        ++k;
    }
    const MoverKey& a = path[k];
    const MoverKey& b = path[k + 1];
    const float f = std::clamp((seconds - a.time) / (b.time - a.time), 0.0f, 1.0f);
    MoverPose pose;
    pose.offset = RotateY(a.position + (b.position - a.position) * f, restYaw);
    pose.yaw = glm::radians(a.yawDegrees + (b.yawDegrees - a.yawDegrees) * f);
    return pose;
}

glm::vec3 Mover::Apply(const MoverPose& pose, const glm::vec3& restPoint) const
{
    return pivot + pose.offset + RotateY(restPoint - pivot, pose.yaw);
}

glm::vec3 Mover::Unapply(const MoverPose& pose, const glm::vec3& point) const
{
    return pivot + RotateY(point - pivot - pose.offset, -pose.yaw);
}

CollisionShape Mover::PartAt(const Part& part, const MoverPose& pose) const
{
    CollisionShape s = part.rest;
    s.base = Apply(pose, part.rest.base);
    s.yaw = part.rest.yaw + pose.yaw;
    return s;
}

void World::SetMoverState(std::size_t index, const MoverState& state)
{
    if (index < m_movers.size())
    {
        m_movers[index].state = state;
    }
}

void World::PoseMovers(std::uint64_t tick)
{
    for (const Mover& m : m_movers)
    {
        const MoverPose pose = m.PoseAt(static_cast<double>(tick));
        for (const Mover::Part& part : m.parts)
        {
            m_solids[part.solid].shape = m.PartAt(part, pose);
        }
    }
}

CollisionShape World::SolidShapeAt(std::size_t solid, double tick) const
{
    const Solid& s = m_solids[solid];
    if (s.mover < 0)
    {
        return s.shape;
    }
    const Mover& m = m_movers[static_cast<std::size_t>(s.mover)];
    for (const Mover::Part& part : m.parts)
    {
        if (part.solid == solid)
        {
            return m.PartAt(part, m.PoseAt(tick));
        }
    }
    return s.shape;
}

int World::MoverOfEntity(std::size_t entityIndex) const
{
    for (std::size_t m = 0; m < m_movers.size(); ++m)
    {
        if (m_movers[m].entityIndex == entityIndex)
        {
            return static_cast<int>(m);
        }
    }
    return -1;
}

std::optional<World::MoverPush> World::GetMoverPush(const Tank& tank, const Mover& mover, const MoverPose& from,
                                                    const MoverPose& to) const
{
    const float radius = tank.chassis->collisionRadius;
    const float height = tank.chassis->hitbox.y;
    const float step = m_defs.movement.stepHeight;
    const glm::vec2 xz{tank.position.x, tank.position.z};

    // Standing on it: carried along, turning with it.
    if (tank.grounded)
    {
        for (const Mover::Part& part : mover.parts)
        {
            const CollisionShape f = mover.PartAt(part, from);
            if (CircleOverlapsShape(xz, radius, f) && std::abs(TopFor(f, xz) - tank.position.y) < 0.05f)
            {
                return MoverPush{mover.Apply(to, mover.Unapply(from, tank.position)), to.yaw - from.yaw};
            }
        }
    }

    // In its way: lifted onto it if it comes up from below, else pushed aside.
    glm::vec3 p = tank.position;
    bool moved = false;
    for (int iter = 0; iter < COLLISION_ITERATIONS; ++iter)
    {
        bool pushed = false;
        for (const Mover::Part& part : mover.parts)
        {
            const CollisionShape t = mover.PartAt(part, to);
            const glm::vec2 pxz{p.x, p.z};
            if (!CircleOverlapsShape(pxz, radius, t) || t.Bottom() >= p.y + height - 1e-4f)
            {
                continue;
            }
            const float top = TopFor(t, pxz);
            if (top <= p.y + 1e-4f)
            {
                continue;
            }
            if (top <= p.y + step)
            {
                p.y = top;
                pushed = true;
            }
            else if (const auto push = CircleShapePushOut(pxz, radius, t))
            {
                p.x += push->x;
                p.z += push->y;
                pushed = true;
            }
        }
        if (!pushed)
        {
            break;
        }
        moved = true;
    }
    if (!moved)
    {
        return std::nullopt;
    }
    return MoverPush{p, 0.0f};
}

bool World::TankFits(const Tank& tank, const glm::vec3& position, std::size_t ignore) const
{
    const float radius = tank.chassis->collisionRadius;
    const float height = tank.chassis->hitbox.y;
    const float step = m_defs.movement.stepHeight;
    const glm::vec2 xz{position.x, position.z};
    const glm::vec2 half = m_map.size * 0.5f - glm::vec2(radius) + glm::vec2(0.01f);
    if (std::abs(xz.x) > half.x || std::abs(xz.y) > half.y)
    {
        return false;
    }
    bool fits = true;
    const auto test = [&](const CollisionShape& s)
    {
        if (fits && CircleOverlapsShape(xz, radius, s, 0.05f) && TopFor(s, xz) > position.y + step &&
            s.Bottom() < position.y + height - 1e-3f)
        {
            fits = false;
        }
    };
    std::vector<std::uint32_t>& ids = GetScratch();
    m_grid.QueryRect(xz - glm::vec2(radius), xz + glm::vec2(radius), ids);
    ++m_scratchDepth;
    for (const std::uint32_t i : ids)
    {
        test(m_solids[m_gridSolids[i]].shape);
    }
    --m_scratchDepth;
    for (const std::uint32_t s : m_moverSolids)
    {
        if (static_cast<std::size_t>(m_solids[s].mover) != ignore)
        {
            test(m_solids[s].shape);
        }
    }
    for (const Target& t : m_targets)
    {
        if (t.alive)
        {
            test(CollisionShape::FromBox(t.box));
        }
    }
    return fits;
}

void World::StartMover(Mover& m)
{
    const auto now = static_cast<std::int64_t>(m_tick);
    if (!m.state.running)
    {
        m.state = {static_cast<std::uint32_t>(now), true};
        return;
    }
    const std::int64_t tau = TicksSinceStart(static_cast<std::uint64_t>(now), m.state.startTick);
    const std::int64_t d = m.pathTicks, h = m.holdTicks;
    if (tau + 1 < d + h)
    {
        return; // opening, or holding with time to spare
    }
    if (tau < d + h)
    {
        m.state.startTick = static_cast<std::uint32_t>(now - d); // about to close: hold again from the start
    }
    else if (tau < 2 * d + h)
    {
        m.state.startTick = static_cast<std::uint32_t>(now - (2 * d + h - tau)); // closing: open again from here
    }
    else
    {
        m.state.startTick = static_cast<std::uint32_t>(now);
    }
}

void World::StopMover(Mover& m)
{
    // Back to rest from where it is: an opening mover reverses, a holding one closes now.
    if (!m.state.running)
    {
        return;
    }
    const auto now = static_cast<std::int64_t>(m_tick);
    const std::int64_t tau = TicksSinceStart(static_cast<std::uint64_t>(now), m.state.startTick);
    const std::int64_t d = m.pathTicks, h = m.holdTicks;
    if (tau < d)
    {
        m.state.startTick = static_cast<std::uint32_t>(now - (2 * d + h - tau));
    }
    else if (tau < d + h)
    {
        m.state.startTick = static_cast<std::uint32_t>(now - (d + h));
    }
}

void World::StepTriggers()
{
    for (std::size_t i = 0; i < m_triggers.size(); ++i)
    {
        TriggerZone& z = m_triggers[i];
        std::vector<std::uint32_t> inside;
        for (const Tank& t : m_tanks)
        {
            if (!t.alive || (z.team >= 0 && t.team != z.team))
            {
                continue;
            }
            const glm::vec2 xz{t.position.x, t.position.z};
            if (CircleOverlapsShape(xz, t.chassis->collisionRadius, z.zone) && t.position.y < z.zone.Top() &&
                t.position.y + t.chassis->hitbox.y > z.zone.Bottom())
            {
                inside.push_back(t.id);
            }
        }
        std::sort(inside.begin(), inside.end());
        for (const std::uint32_t id : inside)
        {
            if (!std::binary_search(z.inside.begin(), z.inside.end(), id))
            {
                m_events.push_back({SimEvent::Type::TRIGGER_ENTERED, id, 0, i});
                if (m_scripts && m_scripts->Wants(ScriptEvent::TRIGGER_ENTERED))
                {
                    m_scripts->Queue(ScriptEvent::TRIGGER_ENTERED,
                                     {script::Value::Tank(id), script::Value::Entity(static_cast<int>(z.entityIndex))});
                }
            }
        }
        for (const std::uint32_t id : z.inside)
        {
            if (!std::binary_search(inside.begin(), inside.end(), id))
            {
                m_events.push_back({SimEvent::Type::TRIGGER_LEFT, id, 0, i});
                if (m_scripts && m_scripts->Wants(ScriptEvent::TRIGGER_LEFT))
                {
                    m_scripts->Queue(ScriptEvent::TRIGGER_LEFT,
                                     {script::Value::Tank(id), script::Value::Entity(static_cast<int>(z.entityIndex))});
                }
            }
        }
        if (!inside.empty())
        {
            for (const std::uint32_t m : z.movers)
            {
                StartMover(m_movers[m]);
            }
        }
        z.inside = std::move(inside);
    }
}

void World::StepMovers()
{
    std::vector<std::pair<std::size_t, MoverPush>> moves;
    for (std::size_t i = 0; i < m_movers.size(); ++i)
    {
        Mover& m = m_movers[i];
        m.blocked = false;
        const MoverPose from = m.PoseAt(static_cast<double>(m_tick));
        const MoverPose to = m.PoseAt(static_cast<double>(m_tick + 1));
        if (!(from == to))
        {
            // Every tank it carries or pushes must fit where it ends up; if one
            // doesn't, the mover waits this tick rather than crush it.
            moves.clear();
            bool blocked = false;
            for (std::size_t t = 0; t < m_tanks.size() && !blocked; ++t)
            {
                const Tank& tank = m_tanks[t];
                if (!tank.alive)
                {
                    continue;
                }
                if (const auto push = GetMoverPush(tank, m, from, to))
                {
                    if (TankFits(tank, push->position, i))
                    {
                        moves.emplace_back(t, *push);
                    }
                    else
                    {
                        blocked = true;
                    }
                }
            }
            if (blocked)
            {
                ++m.state.startTick; // pose(tick + 1) is now pose(tick)
                m.blocked = true;
                continue;
            }
            for (const Mover::Part& part : m.parts)
            {
                m_solids[part.solid].shape = m.PartAt(part, to);
            }
            for (const auto& [t, push] : moves)
            {
                m_tanks[t].position = push.position;
                m_tanks[t].hullYaw = WrapAngle(m_tanks[t].hullYaw + push.yaw);
            }
        }
        if (m.mode == MoverMode::TRIGGERED && m.state.running &&
            TicksSinceStart(m_tick + 1, m.state.startTick) >= static_cast<std::int64_t>(m.CycleTicks()))
        {
            m.state.running = false;
        }
    }
}

void World::PredictMovers(Tank& tank, std::uint64_t tick)
{
    if (tank.alive && tank.chassis)
    {
        for (const Mover& m : m_movers)
        {
            const MoverPose from = m.PoseAt(static_cast<double>(tick));
            const MoverPose to = m.PoseAt(static_cast<double>(tick + 1));
            if (from == to)
            {
                continue;
            }
            if (const auto push = GetMoverPush(tank, m, from, to))
            {
                tank.position = push->position;
                tank.hullYaw = WrapAngle(tank.hullYaw + push->yaw);
            }
        }
    }
    PoseMovers(tick + 1);
}

std::vector<std::uint32_t>& World::GetScratch() const
{
    if (m_scratchDepth == m_scratch.size())
    {
        m_scratch.emplace_back();
    }
    return m_scratch[m_scratchDepth];
}

template <class Fn>
void World::ForEachBlockerNear(glm::vec2 center, float radius, Fn&& fn) const
{
    std::vector<std::uint32_t>& ids = GetScratch();
    m_grid.QueryRect(center - glm::vec2(radius), center + glm::vec2(radius), ids);
    ++m_scratchDepth;
    for (const std::uint32_t i : ids)
    {
        fn(m_solids[m_gridSolids[i]].shape);
    }
    --m_scratchDepth;
    for (const std::uint32_t s : m_moverSolids)
    {
        const CollisionShape& shape = m_solids[s].shape;
        if (glm::distance(glm::vec2(shape.base.x, shape.base.z), center) <= radius + shape.FootprintRadius())
        {
            fn(shape);
        }
    }
    for (const Target& t : m_targets)
    {
        if (t.alive)
        {
            fn(CollisionShape::FromBox(t.box));
        }
    }
}

template <class Fn>
void World::ForEachSolidAlong(const glm::vec3& a, const glm::vec3& b, float radius, Fn&& fn) const
{
    std::vector<std::uint32_t>& ids = GetScratch();
    m_grid.QuerySegment(a, b, radius, ids);
    ++m_scratchDepth;
    for (const std::uint32_t i : ids)
    {
        fn(m_solids[m_gridSolids[i]]);
    }
    --m_scratchDepth;
    for (const std::uint32_t s : m_moverSolids)
    {
        fn(m_solids[s]);
    }
}

template <class Fn>
void World::ForEachBlockerAlong(const glm::vec3& a, const glm::vec3& b, float radius, Fn&& fn) const
{
    ForEachSolidAlong(a, b, radius,
                      [&](const Solid& s)
                      {
                          fn(s.shape);
                      });
    for (const Target& t : m_targets)
    {
        if (t.alive)
        {
            fn(CollisionShape::FromBox(t.box));
        }
    }
}

bool World::Walkable(const CollisionShape& shape) const
{
    return shape.kind == ShapeKind::RAMP &&
           shape.Slope() <= std::tan(glm::radians(std::clamp(m_defs.movement.maxSlope, 0.0f, 89.0f)));
}

float World::TopFor(const CollisionShape& shape, glm::vec2 xz) const
{
    return Walkable(shape) ? shape.base.y + shape.SurfaceAt(xz) : shape.Top();
}

std::uint32_t World::AddTank(const Loadout& loadout, int team, float spawnDelay, bool waiting)
{
    Tank tank;
    if (!ApplyLoadout(m_defs, loadout, tank))
    {
        return 0;
    }
    tank.id = m_nextTankId++;
    tank.team = team;
    if (m_scripts && m_scripts->Wants(ScriptEvent::PLAYER_JOINED))
    {
        m_scripts->Queue(ScriptEvent::PLAYER_JOINED, {script::Value::Tank(tank.id)});
    }
    if (spawnDelay > 0.0f || waiting)
    {
        for (const SpawnPoint& sp : m_spawns)
        {
            if (m_rules.teams <= 1 || sp.team == team)
            {
                tank.position = sp.position; // where its player looks from until then
                tank.hullYaw = tank.aimYaw = sp.yaw;
                break;
            }
        }
        tank.respawnTimer = std::max(spawnDelay, 0.0f);
        tank.waiting = waiting;
        if (waiting)
        {
            Refit(tank); // its player sees a full tank to come
        }
    }
    else
    {
        SpawnTank(tank);
    }
    m_tanks.push_back(std::move(tank));
    m_inputs.emplace_back();
    return m_tanks.back().id; // scripts hear of it at the next step, once the caller has named it
}

std::uint32_t World::AddTank(const std::string& chassisId, const std::string& mainWeaponId, int team)
{
    Loadout l;
    l.chassis = chassisId;
    l.main = mainWeaponId;
    return AddTank(l, team);
}

void World::RemoveTank(std::uint32_t id)
{
    if (!FindTank(id))
    {
        return;
    }
    if (m_scripts && m_scripts->Wants(ScriptEvent::PLAYER_LEFT))
    {
        m_scripts->Queue(ScriptEvent::PLAYER_LEFT, {script::Value::Tank(id)});
        if (!m_inStep)
        {
            m_scripts->Flush();
        }
    }
    if (const Tank* t = FindTank(id))
    {
        DropFlag(*t);
    }
    for (std::size_t i = 0; i < m_tanks.size(); ++i)
    {
        if (m_tanks[i].id == id)
        {
            m_tanks.erase(m_tanks.begin() + static_cast<std::ptrdiff_t>(i));
            m_inputs.erase(m_inputs.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    }
    std::erase_if(m_drones,
                  [&](const Drone& d)
                  {
                      return d.owner == id;
                  });
    if (m_scripts)
    {
        m_scripts->ForgetTank(id);
    }
}

bool World::ForfeitTank(std::uint32_t id)
{
    Tank* tank = FindTankMutable(id);
    if (!tank || !tank->alive || !Playing() || tank->lastHitTimer <= 0.0f || !FindTank(tank->lastHitBy))
    {
        return false;
    }
    KillTank(*tank, tank->lastHitBy);
    if (!m_inStep)
    {
        FlushScripts(); // scores it while the tank is still there
    }
    return true;
}

void World::SetInput(std::uint32_t tankId, const TankInput& input)
{
    for (std::size_t i = 0; i < m_tanks.size(); ++i)
    {
        if (m_tanks[i].id == tankId)
        {
            m_inputs[i] = input;
        }
    }
}

const Tank* World::FindTank(std::uint32_t id) const
{
    for (const Tank& t : m_tanks)
    {
        if (t.id == id)
        {
            return &t;
        }
    }
    return nullptr;
}

Tank* World::FindTankMutable(std::uint32_t id)
{
    for (Tank& t : m_tanks)
    {
        if (t.id == id)
        {
            return &t;
        }
    }
    return nullptr;
}

bool World::InSpawnZone(const Tank& tank) const
{
    for (const SpawnPoint& sp : m_spawns)
    {
        if (m_rules.teams > 1 && sp.team != tank.team)
        {
            continue;
        }
        const glm::vec2 d{tank.position.x - sp.position.x, tank.position.z - sp.position.z};
        if (glm::dot(d, d) <= sp.radius * sp.radius)
        {
            return true;
        }
    }
    return false;
}

LoadoutChange World::RequestLoadout(std::uint32_t tankId, const Loadout& loadout)
{
    Tank* tank = FindTankMutable(tankId);
    Tank probe;
    if (!tank || !ApplyLoadout(m_defs, loadout, probe))
    {
        return LoadoutChange::INVALID;
    }
    if (m_scripts && m_scripts->Hooks(ScriptHook::ALLOW_LOADOUT))
    {
        const bool allowed = m_scripts->AllowLoadout(tankId);
        if (!m_inStep)
        {
            m_scripts->Flush();
        }
        tank = FindTankMutable(tankId);
        if (!allowed || !tank)
        {
            return LoadoutChange::REFUSED;
        }
    }
    if (loadout == tank->loadout)
    {
        tank->pendingLoadout.reset();
        return LoadoutChange::APPLIED;
    }
    if (tank->waiting || (tank->alive && tank->refitLock <= 0.0f && InSpawnZone(*tank)))
    {
        ChangeLoadout(*tank, loadout);
        return LoadoutChange::APPLIED;
    }
    tank->pendingLoadout = loadout;
    return LoadoutChange::PENDING;
}

void World::ChangeLoadout(Tank& tank, const Loadout& loadout)
{
    const Loadout wanted = loadout; // may be the tank's own pendingLoadout
    ApplyLoadout(m_defs, wanted, tank);
    tank.pendingLoadout.reset();
    Refit(tank);
    tank.refitLock = REFIT_SECONDS;
    m_events.push_back({SimEvent::Type::LOADOUT_CHANGED, tank.id, 0, 0, 0.0f, tank.position});
}

void World::Refit(Tank& tank)
{
    tank.hitPoints = tank.stats.maxHitPoints;
    tank.charge = tank.stats.capacitor;
    tank.ammo = tank.stats.maxAmmo;
    tank.cooldown = {0.0f, 0.0f};
    tank.activeOn = false;
    tank.activeCooldown = 0.0f;
    tank.shieldUp = false;
}

void World::SpawnTank(Tank& tank)
{
    if (tank.pendingLoadout)
    {
        ApplyLoadout(m_defs, *tank.pendingLoadout, tank);
        tank.pendingLoadout.reset();
    }

    std::size_t chosen = m_nextSpawn % m_spawns.size();
    if (m_rules.teams <= 1)
    {
        // Free-for-all: any spawn point, the one furthest from the nearest live tank.
        float bestDistance = -1.0f;
        for (std::size_t i = 0; i < m_spawns.size(); ++i)
        {
            const std::size_t idx = (m_nextSpawn + i) % m_spawns.size();
            float nearest = std::numeric_limits<float>::max();
            for (const Tank& other : m_tanks)
            {
                if (other.alive && other.id != tank.id)
                {
                    nearest = std::min(nearest, glm::distance(other.position, m_spawns[idx].position));
                }
            }
            if (nearest > bestDistance)
            {
                bestDistance = nearest;
                chosen = idx;
            }
        }
    }
    else
    {
        // Team modes: the team's own spawn points, in rotation.
        for (std::size_t i = 0; i < m_spawns.size(); ++i)
        {
            const std::size_t idx = (m_nextSpawn + i) % m_spawns.size();
            if (m_spawns[idx].team == tank.team)
            {
                chosen = idx;
                break;
            }
        }
    }
    m_nextSpawn = chosen + 1;

    const SpawnPoint& sp = m_spawns[chosen];
    tank.position = sp.position;
    // Someone already on the spot: try nearby places inside the spawn zone.
    auto crowded = [&](const glm::vec3& p)
    {
        for (const Tank& other : m_tanks)
        {
            if (other.alive && other.id != tank.id && glm::distance(other.position, p) < 4.0f)
            {
                return true;
            }
        }
        return false;
    };
    auto occupied = [&](const glm::vec3& p)
    {
        if (crowded(p))
        {
            return true;
        }
        bool blocked = false;
        const glm::vec2 xz{p.x, p.z};
        const float radius = tank.chassis->collisionRadius;
        ForEachBlockerNear(xz, radius,
                           [&](const CollisionShape& shape)
                           {
                               blocked = blocked || (TopFor(shape, xz) > p.y + m_defs.movement.stepHeight &&
                                                     CircleOverlapsShape(xz, radius, shape));
                           });
        return blocked;
    };
    if (crowded(tank.position))
    {
        const float reach = std::clamp(sp.radius * 0.6f, 4.0f, 10.0f);
        for (int attempt = 0; attempt < 12; ++attempt)
        {
            const float angle = glm::two_pi<float>() * Random01();
            const float r = reach * (0.5f + 0.5f * Random01());
            const glm::vec3 p = sp.position + glm::vec3(std::sin(angle) * r, 0.0f, std::cos(angle) * r);
            const glm::vec2 limit = m_map.size * 0.5f - glm::vec2(tank.chassis->collisionRadius);
            if (std::abs(p.x) < limit.x && std::abs(p.z) < limit.y && !occupied(p))
            {
                tank.position = p;
                break;
            }
        }
    }
    tank.velocity = glm::vec3(0.0f);
    tank.hullYaw = sp.yaw;
    tank.aimYaw = sp.yaw;
    tank.aimPitch = 0.0f;
    tank.grounded = false;
    Refit(tank);
    tank.activeHeld = false;
    tank.markedTimer = 0.0f;
    tank.markedByTeam = -1;
    tank.markedBy = 0;
    tank.alive = true;
    tank.waiting = false;
    tank.holdFire = false;
    tank.respawnTimer = 0.0f;
    tank.refitLock = 0.0f;
    tank.lastHitBy = 0;
    tank.lastHitTimer = 0.0f;
    m_events.push_back({SimEvent::Type::TANK_SPAWNED, tank.id, 0, 0, 0.0f, tank.position});
    if (m_scripts && m_scripts->Wants(ScriptEvent::TANK_SPAWNED))
    {
        m_scripts->Queue(ScriptEvent::TANK_SPAWNED, {script::Value::Tank(tank.id)});
    }
}

void World::SetTankState(std::uint32_t id, const glm::vec3& position, float hullYaw)
{
    if (Tank* t = FindTankMutable(id))
    {
        t->position = position;
        t->hullYaw = hullYaw;
        t->aimYaw = hullYaw;
        t->velocity = glm::vec3(0.0f);
    }
}

void World::SpawnPickup(PickupType type, const glm::vec3& position)
{
    AddPickup(type, position, m_defs.pickups.dropLifetime, -1);
}

bool World::IsEnemy(int teamA, std::uint32_t idA, int teamB, std::uint32_t idB) const
{
    if (idA == idB)
    {
        return false;
    }
    return m_rules.teams <= 1 || teamA != teamB;
}

bool World::CanDamage(std::uint32_t owner, int team, const Tank& victim) const
{
    if (owner == victim.id)
    {
        return false; // no self damage
    }
    return IsEnemy(team, owner, victim.team, victim.id) || m_rules.friendlyFire;
}

float World::Random01()
{
    return static_cast<float>(NextRandom() >> 8) / static_cast<float>(1u << 24);
}

// ---------------------------------------------------------------------------
// Stepping
// ---------------------------------------------------------------------------

void World::Step(float dt)
{
    m_events.clear();
    m_inStep = true;
    if (m_scripts && m_scripts->Held())
    { // paused by a debugger: the world waits
        m_inStep = false;
        return;
    }
    if (m_scripts)
    {
        m_scripts->BeginTick();
        m_scripts->Flush(); // what happened between steps (joins, the first match_started)
    }
    if (!Playing())
    {
        // Intermission: everything is frozen until the next match starts,
        // except movers, whose poses follow the clock.
        StepMovers();
        StepMatch(dt);
        FlushScripts();
        ++m_tick;
        RecordHitboxHistory();
        m_inStep = false;
        return;
    }
    UpdateJamming();
    StepTriggers();
    StepMovers(); // before tanks, so they drive on where the movers are now
    for (std::size_t i = 0; i < m_tanks.size(); ++i)
    {
        StepTank(m_tanks[i], m_inputs[i], dt);
    }
    StepDrones(dt);
    StepProjectiles(dt);
    StepPickups(dt);
    StepTargets(dt);
    StepFlags(dt);
    // Scripts: this tick's events, then timers and delays, then event.tick.
    if (m_scripts)
    {
        m_scripts->Flush();
        if (Playing())
        {
            m_scripts->Update(dt);
            if (m_scripts->Wants(ScriptEvent::TICK))
            {
                m_scripts->RaiseNow(ScriptEvent::TICK, {script::Value::Number(dt)});
            }
            m_scripts->Flush();
        }
    }
    if (Playing())
    {
        StepMatch(dt);
    }
    FlushScripts();
    DropOrphanedFlags();
    ++m_tick;
    RecordHitboxHistory();
    m_inStep = false;
}

void World::UpdateJamming()
{
    for (Tank& t : m_tanks)
    {
        t.jammed = false;
        if (!t.alive)
        {
            continue;
        }
        for (const Tank& j : m_tanks)
        {
            if (!j.alive || !j.EffectOn(AccessoryEffect::JAMMING) || !IsEnemy(j.team, j.id, t.team, t.id))
            {
                continue;
            }
            if (glm::distance(j.position, t.position) <= j.active->radius)
            {
                t.jammed = true;
                break;
            }
        }
    }
}

void World::StepTank(Tank& tank, const TankInput& input, float dt)
{
    if (!tank.alive)
    {
        tank.respawnTimer = std::max(0.0f, tank.respawnTimer - dt);
        if (tank.respawnTimer <= 0.0f && (!tank.waiting || input.fire))
        {
            const bool pressed = tank.waiting;
            SpawnTank(tank);
            tank.holdFire = pressed;
        }
        return;
    }
    tank.lastHitTimer = std::max(0.0f, tank.lastHitTimer - dt);
    tank.refitLock = std::max(0.0f, tank.refitLock - dt);
    if (tank.pendingLoadout && tank.refitLock <= 0.0f && InSpawnZone(tank))
    {
        ChangeLoadout(tank, *tank.pendingLoadout);
    }
    tank.holdFire = tank.holdFire && input.fire;
    TankInput used = input;
    used.fire = input.fire && !tank.holdFire;
    const unsigned fired = AdvanceTank(tank, used, dt);
    if (fired != 0)
    {
        tank.refitLock = std::max(tank.refitLock, REFIT_COMBAT_SECONDS);
    }
    if (fired & FIRED_MAIN)
    {
        FireWeapon(tank, 0, input);
    }
    if (fired & FIRED_ALT)
    {
        FireWeapon(tank, 1, input);
    }
    if (fired & DEPLOY_DRONE)
    {
        DeployDrone(tank);
    }
}

unsigned World::AdvanceTank(Tank& tank, const TankInput& input, float dt) const
{
    if (!tank.alive)
    {
        return 0;
    }
    const ChassisDef& c = *tank.chassis;
    const float forward = std::clamp(input.forward, -1.0f, 1.0f);
    const float turn = std::clamp(input.turn, -1.0f, 1.0f);
    unsigned result = 0;

    tank.hullYaw = WrapAngle(tank.hullYaw + turn * glm::radians(c.turnRate) * dt);
    tank.aimYaw = WrapAngle(input.aimYaw);
    tank.aimPitch = std::clamp(input.aimPitch, MIN_PITCH, MAX_PITCH);

    // Active accessory: held ones drain charge while running; the drone
    // deploys on the key press.
    tank.activeOn = false;
    if (const AccessoryDef* a = tank.active)
    {
        if (a->effect == AccessoryEffect::DRONE)
        {
            if (input.active && !tank.activeHeld && tank.activeCooldown <= 0.0f && tank.charge >= a->activationCost)
            {
                tank.charge -= a->activationCost;
                tank.activeCooldown = a->cooldown;
                result |= DEPLOY_DRONE;
            }
        }
        else if (input.active && tank.charge > 0.0f)
        {
            tank.charge = std::max(0.0f, tank.charge - a->drain * dt);
            tank.activeOn = true;
        }
    }
    tank.activeHeld = input.active;
    tank.activeCooldown = std::max(0.0f, tank.activeCooldown - dt);

    // Arcade movement: horizontal velocity follows input instantly.
    float speedScale = tank.stats.speedMultiplier;
    if (tank.EffectOn(AccessoryEffect::TURBO))
    {
        speedScale *= tank.active->speedMultiplier;
    }
    const float speed = forward * c.topSpeed * speedScale * (forward < 0.0f ? c.reverseFactor : 1.0f);
    const glm::vec3 fwd = ForwardFromYaw(tank.hullYaw);
    tank.velocity.x = fwd.x * speed;
    tank.velocity.z = fwd.z * speed;
    if (tank.EffectOn(AccessoryEffect::JUMP_JETS))
    {
        tank.velocity.y = std::min(tank.velocity.y + tank.active->thrust * dt, tank.active->maxRiseSpeed);
        tank.grounded = false;
    }
    MoveTank(tank, dt);

    // Capacitor and weapons.
    tank.charge = std::min(tank.stats.capacitor, tank.charge + tank.stats.recharge * dt);
    tank.shieldUp = false;
    for (int slot = 0; slot < WEAPON_SLOTS; ++slot)
    {
        const WeaponDef* w = tank.weapons[slot];
        if (!w)
        {
            continue;
        }
        tank.cooldown[slot] = std::max(0.0f, tank.cooldown[slot] - dt);
        const bool held = slot == 0 ? input.fire : input.fireAlt;
        if (!held)
        {
            continue;
        }
        if (w->type == WeaponType::SHIELD)
        {
            if (tank.charge > 0.0f)
            {
                tank.charge = std::max(0.0f, tank.charge - w->chargeCost * dt);
                tank.shieldUp = true;
            }
            continue;
        }
        if (tank.cooldown[slot] > 0.0f || tank.charge < w->chargeCost || (w->UsesAmmo() && tank.ammo[slot] <= 0))
        {
            continue;
        }
        tank.charge -= w->chargeCost;
        if (w->UsesAmmo())
        {
            --tank.ammo[slot];
        }
        tank.cooldown[slot] = w->cooldown;
        result |= slot == 0 ? FIRED_MAIN : FIRED_ALT;
    }
    tank.markedTimer = std::max(0.0f, tank.markedTimer - dt);
    if (tank.markedTimer <= 0.0f)
    {
        tank.markedByTeam = -1;
    }
    return result;
}

void World::MoveTank(Tank& tank, float dt) const
{
    const ChassisDef& c = *tank.chassis;
    const float radius = c.collisionRadius;
    const float height = c.hitbox.y;
    const float step = m_defs.movement.stepHeight;

    // On a ramp the hull's uphill edge is higher than its centre: steps count
    // from there, or a tank could never leave the top of a ramp.
    const glm::vec2 startXZ{tank.position.x, tank.position.z};
    float stand = tank.position.y;
    ForEachBlockerNear(startXZ, radius,
                       [&](const CollisionShape& shape)
                       {
                           if (Walkable(shape) && CircleOverlapsShape(startXZ, radius, shape) &&
                               std::abs(shape.base.y + shape.SurfaceAt(startXZ) - tank.position.y) < 0.05f)
                           {
                               stand = std::max(stand, shape.base.y + shape.SurfaceMaxAt(startXZ, radius));
                           }
                       });

    // Horizontal: move, then push out of anything taller than a step.
    glm::vec2 xz{tank.position.x + tank.velocity.x * dt, tank.position.z + tank.velocity.z * dt};
    for (int iter = 0; iter < COLLISION_ITERATIONS; ++iter)
    {
        bool pushed = false;
        // Pushes move us a little within the pass: look a bit wider than the hull.
        ForEachBlockerNear(xz, radius + 2.0f,
                           [&](const CollisionShape& shape)
                           {
                               const bool overlapsVertically =
                                   TopFor(shape, xz) > stand + step && shape.Bottom() < tank.position.y + height;
                               if (!overlapsVertically)
                               {
                                   return;
                               }
                               if (const auto push = CircleShapePushOut(xz, radius, shape))
                               {
                                   xz += *push;
                                   pushed = true;
                               }
                           });
        if (!pushed)
        {
            break;
        }
    }
    const glm::vec2 halfSize = m_map.size * 0.5f - glm::vec2(radius);
    xz = glm::clamp(xz, -halfSize, halfSize);
    tank.position.x = xz.x;
    tank.position.z = xz.y;

    // Vertical: gravity, then land on the highest floor below us.
    const bool wasGrounded = tank.grounded;
    const float prevY = tank.position.y;
    tank.velocity.y -= m_defs.movement.gravity * dt;
    float y = prevY + tank.velocity.y * dt;

    float floor = 0.0f;
    float floorSlope = 0.0f; // of the ramp we stand on
    float ceiling = std::numeric_limits<float>::max();
    ForEachBlockerNear(xz, radius,
                       [&](const CollisionShape& shape)
                       {
                           if (!CircleOverlapsShape(xz, radius, shape))
                           {
                               return;
                           }
                           const float top = TopFor(shape, xz);
                           if (top <= prevY + step + 1e-4f)
                           {
                               if (top > floor)
                               {
                                   floorSlope = Walkable(shape) ? shape.Slope() : 0.0f;
                               }
                               floor = std::max(floor, top);
                           }
                           else if (shape.Bottom() >= prevY + height - 1e-4f)
                           {
                               ceiling = std::min(ceiling, shape.Bottom());
                           }
                       });
    // Driving down a slope or off a low step keeps us on the ground rather
    // than launching us into a short fall. Onto a ramp, the drop can also be
    // the height its slope gains across the hull (leaving a platform for it).
    if (wasGrounded && tank.velocity.y <= 0.0f && y > floor && floor >= prevY - step - radius * floorSlope - 1e-4f)
    {
        y = floor;
    }

    if (y + height > ceiling)
    {
        y = ceiling - height;
        tank.velocity.y = std::min(tank.velocity.y, 0.0f);
    }
    if (y <= floor)
    {
        y = floor;
        tank.velocity.y = 0.0f;
        tank.grounded = true;
    }
    else
    {
        tank.grounded = false;
    }
    tank.position.y = y;
}

// ---------------------------------------------------------------------------
// Weapons
// ---------------------------------------------------------------------------

std::uint32_t World::FindLockTarget(const Tank& shooter, const WeaponDef& weapon) const
{
    if (weapon.lock == LockMode::NONE || shooter.jammed)
    {
        return 0;
    }
    const glm::vec3 origin = shooter.Muzzle();
    const glm::vec3 aim = shooter.AimDirection();
    const float cone = glm::radians(weapon.lockCone);
    std::uint32_t best = 0;
    float bestScore = std::numeric_limits<float>::max();
    for (const Tank& t : m_tanks)
    {
        if (!t.alive || !IsEnemy(shooter.team, shooter.id, t.team, t.id))
        {
            continue;
        }
        const bool marked =
            t.markedTimer > 0.0f && (m_rules.teams <= 1 ? t.markedBy == shooter.id : t.markedByTeam == shooter.team);
        if (weapon.lock == LockMode::DESIGNATED && !marked)
        {
            continue;
        }
        const glm::vec3 to = t.Hitbox().Center() - origin;
        const float dist = glm::length(to);
        if (dist > weapon.lockRange || dist < 1e-3f)
        {
            continue;
        }
        // A designated target can be locked from any bearing; others must be in the cone.
        const float angle = std::acos(std::clamp(glm::dot(to / dist, aim), -1.0f, 1.0f));
        if ((!marked && angle > cone) || !LineOfSight(origin, t.Hitbox().Center()))
        {
            continue;
        }
        const float score = angle - (marked ? 10.0f : 0.0f); // marked targets first
        if (score < bestScore)
        {
            bestScore = score;
            best = t.id;
        }
    }
    return best;
}

void World::FireWeapon(Tank& tank, int slot, const TankInput& input)
{
    const WeaponDef& w = *tank.weapons[slot];
    const float damageScale = tank.EffectOn(AccessoryEffect::ZOOM) ? tank.active->damageMultiplier : 1.0f;
    const glm::vec3 muzzle = tank.Muzzle();
    const glm::vec3 aim = tank.AimDirection();
    const std::uint32_t rewind = std::min(input.rewindTicks, MAX_REWIND_TICKS);

    SimEvent shot{SimEvent::Type::SHOT_FIRED, tank.id, 0, static_cast<std::size_t>(slot), 0.0f, muzzle};
    shot.weapon = w.index;
    m_events.push_back(shot);

    switch (w.type)
    {
    case WeaponType::PROJECTILE:
    {
        const std::uint32_t lock = FindLockTarget(tank, w);
        // Basis for spread around the aim direction.
        const glm::vec3 right = glm::normalize(glm::cross(aim, glm::vec3(0, 1, 0)));
        const glm::vec3 up = glm::cross(right, aim);
        for (int i = 0; i < w.pellets; ++i)
        {
            glm::vec3 dir = aim;
            if (w.spread > 0.0f)
            {
                const float angle = std::tan(glm::radians(w.spread)) * std::sqrt(Random01());
                const float around = glm::two_pi<float>() * Random01();
                dir = glm::normalize(aim + right * (angle * std::cos(around)) + up * (angle * std::sin(around)));
            }
            Projectile p;
            p.id = m_nextProjectileId++;
            p.owner = tank.id;
            p.team = tank.team;
            p.weapon = &w;
            p.position = muzzle;
            p.velocity = dir * w.speed;
            p.timeLeft = w.lifetime;
            p.damage = w.damage * damageScale;
            p.splashDamage = w.splashDamage * damageScale;
            p.radius = w.radius;
            p.rewindTicks = rewind;
            p.homingTarget = lock;
            m_projectiles.push_back(p);
        }
        break;
    }
    case WeaponType::HITSCAN:
    {
        const RayHit hit = CastRay(muzzle, aim, w.range, tank.id, rewind);
        const glm::vec3 end = muzzle + aim * hit.distance;
        SimEvent beam{SimEvent::Type::BEAM, tank.id, 0, static_cast<std::size_t>(slot), 0.0f, muzzle};
        beam.end = end;
        beam.weapon = w.index;
        m_events.push_back(beam);

        if (hit.kind == RayHit::Kind::TANK)
        {
            Tank& target = m_tanks[hit.index];
            const bool enemy = IsEnemy(tank.team, tank.id, target.team, target.id);
            if (w.designate > 0.0f && enemy)
            {
                target.markedTimer = w.designate;
                target.markedByTeam = tank.team;
                target.markedBy = tank.id;
                m_events.push_back({SimEvent::Type::TANK_MARKED, target.id, tank.id, 0, w.designate, end});
            }
            if (w.heal > 0.0f && !enemy)
            {
                Heal(target, w.heal, tank.id);
            }
            if (w.damage > 0.0f)
            {
                ApplyDamage(target, w.damage * damageScale, tank.id, tank.team, muzzle);
            }
        }
        else if (hit.kind == RayHit::Kind::TARGET && w.damage > 0.0f)
        {
            DamageTarget(hit.index, w.damage * damageScale, tank.id, end);
        }
        else if (hit.kind == RayHit::Kind::DRONE && w.damage > 0.0f)
        {
            DamageDrone(hit.index, w.damage * damageScale, tank.id, tank.team);
        }
        break;
    }
    case WeaponType::AREA:
    {
        SimEvent area{SimEvent::Type::AREA_EFFECT, tank.id, 0, 0, w.areaRadius, tank.position};
        area.weapon = w.index;
        m_events.push_back(area);
        for (Tank& t : m_tanks)
        {
            if (!t.alive || IsEnemy(tank.team, tank.id, t.team, t.id))
            {
                continue; // self and allies only
            }
            if (glm::distance(t.position, tank.position) <= w.areaRadius)
            {
                Heal(t, w.heal, tank.id);
            }
        }
        break;
    }
    case WeaponType::SHIELD:
        break; // handled in AdvanceTank
    }
}

void World::DeployDrone(Tank& tank)
{
    const AccessoryDef& a = *tank.active;
    // One drone per tank: a new deployment replaces the old one.
    for (std::size_t i = 0; i < m_drones.size(); ++i)
    {
        if (m_drones[i].owner == tank.id)
        {
            m_events.push_back({SimEvent::Type::DRONE_DESTROYED, tank.id, 0, 0, 0.0f, m_drones[i].position});
            m_drones.erase(m_drones.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    }
    Drone d;
    d.id = m_nextDroneId++;
    d.owner = tank.id;
    d.team = tank.team;
    d.def = &a;
    d.weapon = m_defs.FindWeapon(a.weapon);
    d.position = tank.position + RotateY({0.0f, 0.0f, -(tank.chassis->hitbox.z * 0.5f + 1.5f)}, tank.hullYaw);
    const glm::vec2 limit = m_map.size * 0.5f - glm::vec2(1.0f);
    d.position.x = std::clamp(d.position.x, -limit.x, limit.x);
    d.position.z = std::clamp(d.position.z, -limit.y, limit.y);
    d.aimYaw = tank.aimYaw;
    d.hitPoints = a.hitPoints;
    d.timeLeft = a.lifetime;
    m_drones.push_back(d);
    m_events.push_back({SimEvent::Type::DRONE_DEPLOYED, tank.id, 0, 0, 0.0f, d.position});
}

void World::StepDrones(float dt)
{
    for (std::size_t i = 0; i < m_drones.size();)
    {
        Drone& d = m_drones[i];
        d.timeLeft -= dt;
        if (d.timeLeft <= 0.0f || !d.weapon)
        {
            m_events.push_back({SimEvent::Type::DRONE_DESTROYED, d.owner, 0, 0, 0.0f, d.position});
            m_drones.erase(m_drones.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        d.cooldown = std::max(0.0f, d.cooldown - dt);

        const glm::vec3 eye = d.position + glm::vec3(0.0f, DRONE_MUZZLE_HEIGHT, 0.0f);
        const Tank* target = nullptr;
        float best = d.def->range;
        for (const Tank& t : m_tanks)
        {
            if (!t.alive || !IsEnemy(d.team, d.owner, t.team, t.id))
            {
                continue;
            }
            const float dist = glm::distance(eye, t.Hitbox().Center());
            if (dist < best && LineOfSight(eye, t.Hitbox().Center()))
            {
                best = dist;
                target = &t;
            }
        }
        if (target)
        {
            const glm::vec3 to = target->Hitbox().Center() - eye;
            d.aimYaw = std::atan2(to.x, to.z);
            if (d.cooldown <= 0.0f)
            {
                const glm::vec3 muzzle = d.Muzzle();
                const glm::vec3 dir = glm::normalize(target->Hitbox().Center() - muzzle);
                Projectile p;
                p.id = m_nextProjectileId++;
                p.owner = d.owner;
                p.team = d.team;
                p.weapon = d.weapon;
                p.position = muzzle;
                p.velocity = dir * d.weapon->speed;
                p.timeLeft = d.weapon->lifetime;
                p.damage = d.weapon->damage;
                p.splashDamage = d.weapon->splashDamage;
                p.radius = d.weapon->radius;
                m_projectiles.push_back(p);
                d.cooldown = d.weapon->cooldown * 2.0f; // drones fire at half rate
                SimEvent shot{SimEvent::Type::SHOT_FIRED, 0, d.id, 0, 0.0f, muzzle};
                shot.weapon = d.weapon->index;
                m_events.push_back(shot);
            }
        }
        ++i;
    }
}

void World::RecordHitboxHistory()
{
    std::vector<HitboxRecord> records;
    records.reserve(m_tanks.size());
    for (const Tank& t : m_tanks)
    {
        records.push_back({t.id, t.Hitbox(), t.alive});
    }
    m_hitboxHistory.emplace_back(m_tick, std::move(records));
    if (m_hitboxHistory.size() > MAX_REWIND_TICKS + 4)
    {
        m_hitboxHistory.erase(m_hitboxHistory.begin());
    }
}

const std::vector<World::HitboxRecord>* World::RewoundHitboxes(std::uint32_t rewindTicks) const
{
    if (rewindTicks == 0 || m_tick < rewindTicks)
    {
        return nullptr;
    }
    const std::uint64_t wanted = m_tick - rewindTicks;
    for (const auto& [tick, records] : m_hitboxHistory)
    {
        if (tick == wanted)
        {
            return &records;
        }
    }
    return nullptr;
}

World::RayHit World::CastRay(const glm::vec3& origin, const glm::vec3& dir, float maxDistance, std::uint32_t ignoreTank,
                             std::uint32_t rewindTicks) const
{
    RayHit hit;
    hit.distance = maxDistance;
    const glm::vec3 end = origin + dir * maxDistance;
    float best = 1.0f;
    if (end.y < 0.0f && origin.y >= 0.0f)
    {
        best = origin.y / (origin.y - end.y);
        hit.kind = RayHit::Kind::GROUND;
    }
    ForEachSolidAlong(origin, end, 0.0f,
                      [&](const Solid& s)
                      {
                          if (const auto h = SweepSphereShape(origin, end, 0.0f, s.shape); h && h->t < best)
                          {
                              best = h->t;
                              hit.kind = RayHit::Kind::SOLID;
                          }
                      });
    for (std::size_t i = 0; i < m_targets.size(); ++i)
    {
        if (!m_targets[i].alive)
        {
            continue;
        }
        if (const auto t = SweepSphereBox(origin, end, 0.0f, m_targets[i].box); t && *t < best)
        {
            best = *t;
            hit.kind = RayHit::Kind::TARGET;
            hit.index = i;
        }
    }
    for (std::size_t i = 0; i < m_drones.size(); ++i)
    {
        if (m_drones[i].owner == ignoreTank)
        {
            continue;
        }
        if (const auto t = SweepSphereBox(origin, end, 0.0f, m_drones[i].Hitbox()); t && *t < best)
        {
            best = *t;
            hit.kind = RayHit::Kind::DRONE;
            hit.index = i;
        }
    }
    const auto* rewound = RewoundHitboxes(rewindTicks);
    for (std::size_t i = 0; i < m_tanks.size(); ++i)
    {
        const Tank& t = m_tanks[i];
        if (!t.alive || t.id == ignoreTank)
        {
            continue;
        }
        CollisionBox box = t.Hitbox();
        if (rewound)
        {
            const auto it = std::find_if(rewound->begin(), rewound->end(),
                                         [&](const HitboxRecord& r)
                                         {
                                             return r.id == t.id;
                                         });
            if (it == rewound->end() || !it->alive)
            {
                continue;
            }
            box = it->box;
        }
        if (const auto tHit = SweepSphereBox(origin, end, 0.0f, box); tHit && *tHit < best)
        {
            best = *tHit;
            hit.kind = RayHit::Kind::TANK;
            hit.index = i;
        }
    }
    hit.distance = best * maxDistance;
    return hit;
}

void World::StepProjectiles(float dt)
{
    const float gravity = m_defs.movement.gravity;
    for (std::size_t i = 0; i < m_projectiles.size();)
    {
        Projectile& p = m_projectiles[i];
        const WeaponDef* w = p.weapon;

        // Flight: gravity for lobbed shots, steering for homing ones.
        if (w && w->gravity > 0.0f)
        {
            p.velocity.y -= gravity * w->gravity * dt;
        }
        if (p.homingTarget != 0 && w)
        {
            const Tank* target = FindTank(p.homingTarget);
            if (!target || !target->alive)
            {
                p.homingTarget = 0;
            }
            else
            {
                const float speed = glm::length(p.velocity);
                const glm::vec3 desired = glm::normalize(target->Hitbox().Center() - p.position);
                p.velocity = TurnTowards(p.velocity / speed, desired, glm::radians(w->homing) * dt) * speed;
            }
        }

        const glm::vec3 from = p.position;
        const glm::vec3 to = from + p.velocity * dt;

        // Find the earliest hit along this tick's path.
        float bestT = std::numeric_limits<float>::max();
        enum class HitKind
        {
            NONE,
            GROUND,
            SOLID,
            TARGET,
            TANK,
            DRONE
        } kind = HitKind::NONE;
        std::size_t hitIndex = 0;

        if (to.y < 0.0f && from.y >= 0.0f)
        {
            bestT = from.y / (from.y - to.y);
            kind = HitKind::GROUND;
        }
        ForEachSolidAlong(from, to, p.radius,
                          [&](const Solid& s)
                          {
                              if (const auto h = SweepSphereShape(from, to, p.radius, s.shape); h && h->t < bestT)
                              {
                                  bestT = h->t;
                                  kind = HitKind::SOLID;
                              }
                          });
        for (std::size_t ti = 0; ti < m_targets.size(); ++ti)
        {
            if (!m_targets[ti].alive)
            {
                continue;
            }
            if (const auto t = SweepSphereBox(from, to, p.radius, m_targets[ti].box); t && *t < bestT)
            {
                bestT = *t;
                kind = HitKind::TARGET;
                hitIndex = ti;
            }
        }
        for (std::size_t di = 0; di < m_drones.size(); ++di)
        {
            if (m_drones[di].owner == p.owner)
            {
                continue;
            }
            if (const auto t = SweepSphereBox(from, to, p.radius, m_drones[di].Hitbox()); t && *t < bestT)
            {
                bestT = *t;
                kind = HitKind::DRONE;
                hitIndex = di;
            }
        }
        // Tanks: test against where the shooter saw them (lag compensation).
        const auto* rewound = RewoundHitboxes(p.rewindTicks);
        for (std::size_t ti = 0; ti < m_tanks.size(); ++ti)
        {
            const Tank& t = m_tanks[ti];
            if (!t.alive || t.id == p.owner)
            {
                continue;
            }
            CollisionBox box = t.Hitbox();
            if (rewound)
            {
                const auto it = std::find_if(rewound->begin(), rewound->end(),
                                             [&](const HitboxRecord& r)
                                             {
                                                 return r.id == t.id;
                                             });
                if (it == rewound->end() || !it->alive)
                {
                    continue; // wasn't there (or was dead) when the shot was aimed
                }
                box = it->box;
            }
            if (const auto hit = SweepSphereBox(from, to, p.radius, box); hit && *hit < bestT)
            {
                bestT = *hit;
                kind = HitKind::TANK;
                hitIndex = ti;
            }
        }

        if (kind != HitKind::NONE)
        {
            const Projectile shot = p; // p is invalidated by the erase below
            m_projectiles.erase(m_projectiles.begin() + static_cast<std::ptrdiff_t>(i));
            const glm::vec3 impact = from + (to - from) * bestT;
            SimEvent hitEvent{SimEvent::Type::PROJECTILE_HIT, shot.owner, 0, 0, 0.0f, impact};
            hitEvent.weapon = w ? w->index : SimEvent::NO_WEAPON;
            m_events.push_back(hitEvent);

            std::uint32_t directTank = 0;
            if (kind == HitKind::TARGET && shot.damage > 0.0f)
            {
                DamageTarget(hitIndex, shot.damage, shot.owner, impact);
            }
            else if (kind == HitKind::TANK)
            {
                directTank = m_tanks[hitIndex].id;
                if (shot.damage > 0.0f)
                {
                    ApplyDamage(m_tanks[hitIndex], shot.damage, shot.owner, shot.team, from);
                }
            }
            else if (kind == HitKind::DRONE && shot.damage > 0.0f)
            {
                DamageDrone(hitIndex, shot.damage, shot.owner, shot.team);
            }
            if (w && w->splashRadius > 0.0f)
            {
                Explode(impact - glm::normalize(shot.velocity) * 0.05f, w->splashRadius, shot.splashDamage, shot.owner,
                        shot.team, w, directTank);
            }
            continue;
        }

        p.position = to;
        p.timeLeft -= dt;
        if (p.timeLeft <= 0.0f)
        {
            const Projectile shot = p;
            m_projectiles.erase(m_projectiles.begin() + static_cast<std::ptrdiff_t>(i));
            if (w && w->explodeOnExpire && w->splashRadius > 0.0f)
            {
                Explode(shot.position, w->splashRadius, shot.splashDamage, shot.owner, shot.team, w, 0);
            }
            continue;
        }
        ++i;
    }
}

bool World::LineOfSight(const glm::vec3& a, const glm::vec3& b) const
{
    return LineOfSight(a, b, nullptr);
}

bool World::LineOfSight(const glm::vec3& a, const glm::vec3& b, CollisionShape* blocker) const
{
    bool clear = true;
    ForEachBlockerAlong(a, b, 0.0f,
                        [&](const CollisionShape& shape)
                        {
                            if (clear)
                            {
                                if (const auto h = SweepSphereShape(a, b, 0.0f, shape); h && h->t < 0.98f)
                                {
                                    clear = false;
                                    if (blocker)
                                    {
                                        *blocker = shape;
                                    }
                                }
                            }
                        });
    return clear;
}

void World::Explode(const glm::vec3& center, float radius, float damage, std::uint32_t owner, int team,
                    const WeaponDef* weapon, std::uint32_t excludeTank)
{
    SimEvent ev{SimEvent::Type::EXPLOSION, owner, 0, 0, radius, center};
    ev.weapon = weapon ? weapon->index : SimEvent::NO_WEAPON;
    m_events.push_back(ev);
    if (damage <= 0.0f)
    {
        return;
    }

    // Linear falloff from the closest point of each box; walls block the blast.
    auto falloff = [&](const CollisionBox& box) -> float
    {
        const glm::vec3 closest = ClosestPointOnBox(box, center);
        const float d = glm::distance(center, closest);
        if (d >= radius)
        {
            return 0.0f;
        }
        // Aim the line of sight slightly into the box so its own surface doesn't block.
        const glm::vec3 probe = glm::mix(closest, box.Center(), 0.05f);
        if (!LineOfSight(center, probe))
        {
            return 0.0f;
        }
        return damage * (1.0f - d / radius);
    };

    for (Tank& t : m_tanks)
    {
        if (!t.alive || t.id == excludeTank)
        {
            continue;
        }
        if (const float amount = falloff(t.Hitbox()); amount > 0.0f)
        {
            ApplyDamage(t, amount, owner, team, center);
        }
    }
    for (std::size_t i = 0; i < m_targets.size(); ++i)
    {
        if (!m_targets[i].alive)
        {
            continue;
        }
        // A target's own box would block the probe; test against other blockers only.
        const glm::vec3 closest = ClosestPointOnBox(m_targets[i].box, center);
        const float d = glm::distance(center, closest);
        if (d < radius)
        {
            DamageTarget(i, damage * (1.0f - d / radius), owner, closest);
        }
    }
    for (std::size_t i = 0; i < m_drones.size();)
    {
        const float amount = falloff(m_drones[i].Hitbox());
        const std::size_t before = m_drones.size();
        if (amount > 0.0f)
        {
            DamageDrone(i, amount, owner, team);
        }
        if (m_drones.size() == before)
        {
            ++i;
        }
    }
}

void World::ApplyDamage(Tank& victim, float amount, std::uint32_t owner, int team, const glm::vec3& source)
{
    if (!victim.alive || !CanDamage(owner, team, victim))
    {
        return;
    }

    // Shield Projector: a bubble that stops everything.
    bool blocked = victim.EffectOn(AccessoryEffect::SHIELD);
    // Directional Shield: stops damage arriving within its frontal arc.
    if (!blocked && victim.shieldUp)
    {
        const WeaponDef* shield = nullptr;
        for (const WeaponDef* w : victim.weapons)
        {
            if (w && w->type == WeaponType::SHIELD)
            {
                shield = w;
            }
        }
        glm::vec3 toSource = source - victim.TurretPivot();
        toSource.y = 0.0f;
        if (shield && glm::dot(toSource, toSource) > 1e-6f)
        {
            const float cosHalfArc = std::cos(glm::radians(shield->arc * 0.5f));
            blocked = glm::dot(glm::normalize(toSource), ForwardFromYaw(victim.aimYaw)) >= cosHalfArc;
        }
    }
    if (blocked)
    {
        m_events.push_back({SimEvent::Type::SHIELD_BLOCKED, victim.id, owner, 0, amount, victim.TurretPivot()});
        return;
    }

    if (m_scripts && m_scripts->Hooks(ScriptHook::DAMAGE))
    {
        amount = m_scripts->Damage(victim.id, owner, amount);
        if (!victim.alive || amount <= 0.0f)
        {
            return; // cancelled, or the hook's actions finished it
        }
    }
    victim.hitPoints -= amount;
    victim.refitLock = std::max(victim.refitLock, REFIT_COMBAT_SECONDS);
    if (owner != 0 && IsEnemy(team, owner, victim.team, victim.id))
    {
        victim.lastHitBy = owner;
        victim.lastHitTimer = ESCAPE_SECONDS;
    }
    m_events.push_back({SimEvent::Type::TANK_DAMAGED, victim.id, owner, 0, amount, victim.position});
    if (m_scripts && m_scripts->Wants(ScriptEvent::TANK_DAMAGED))
    {
        m_scripts->Queue(ScriptEvent::TANK_DAMAGED,
                         {script::Value::Tank(victim.id), script::Value::Tank(owner), script::Value::Number(amount)});
    }
    if (victim.hitPoints <= 0.0f)
    {
        KillTank(victim, owner);
    }
}

void World::KillTank(Tank& victim, std::uint32_t attacker)
{
    victim.hitPoints = 0.0f;
    victim.alive = false;
    victim.activeOn = false;
    victim.shieldUp = false;
    victim.markedTimer = 0.0f;
    victim.markedByTeam = -1;
    victim.respawnTimer = victim.chassis->respawnTime;
    m_events.push_back({SimEvent::Type::TANK_DESTROYED, victim.id, attacker, 0, 0.0f, victim.position});
    if (m_scripts && m_scripts->Wants(ScriptEvent::TANK_DESTROYED))
    {
        m_scripts->Queue(ScriptEvent::TANK_DESTROYED, {script::Value::Tank(victim.id), script::Value::Tank(attacker)});
    }

    // Combat drops.
    const PickupRules& rules = m_defs.pickups;
    auto scatter = [&]
    {
        const float angle = glm::two_pi<float>() * Random01();
        return victim.position + glm::vec3(std::sin(angle), 0.0f, std::cos(angle)) * 1.5f;
    };
    if (Random01() < rules.armorDropChance)
    {
        AddPickup(PickupType::ARMOR, scatter(), rules.dropLifetime, -1);
    }
    if (Random01() < rules.ammoDropChance)
    {
        AddPickup(PickupType::AMMO, scatter(), rules.dropLifetime, -1);
    }
}

void World::Heal(Tank& tank, float amount, std::uint32_t healer)
{
    if (!tank.alive || tank.hitPoints >= tank.stats.maxHitPoints)
    {
        return;
    }
    const float before = tank.hitPoints;
    tank.hitPoints = std::min(tank.stats.maxHitPoints, tank.hitPoints + amount);
    m_events.push_back({SimEvent::Type::HEALED, tank.id, healer, 0, tank.hitPoints - before, tank.position});
}

void World::DamageTarget(std::size_t index, float amount, std::uint32_t owner, const glm::vec3& at)
{
    Target& t = m_targets[index];
    if (!t.alive)
    {
        return;
    }
    t.hitPoints -= amount;
    m_events.push_back({SimEvent::Type::TARGET_DAMAGED, 0, owner, index, amount, at});
    if (t.hitPoints <= 0.0f)
    {
        t.alive = false;
        t.respawnTimer = t.respawnTime;
        m_events.push_back({SimEvent::Type::TARGET_DESTROYED, 0, owner, index, 0.0f, t.box.Center()});
    }
}

void World::DamageDrone(std::size_t index, float amount, std::uint32_t owner, int team)
{
    Drone& d = m_drones[index];
    if (owner == d.owner || !(IsEnemy(team, owner, d.team, d.owner) || m_rules.friendlyFire))
    {
        return;
    }
    d.hitPoints -= amount;
    if (d.hitPoints <= 0.0f)
    {
        m_events.push_back({SimEvent::Type::DRONE_DESTROYED, d.owner, owner, 0, 0.0f, d.position});
        m_drones.erase(m_drones.begin() + static_cast<std::ptrdiff_t>(index));
    }
}

// ---------------------------------------------------------------------------
// Pickups and targets
// ---------------------------------------------------------------------------

void World::AddPickup(PickupType type, const glm::vec3& position, float timeLeft, int spawner)
{
    Pickup p;
    p.id = m_nextPickupId++;
    p.type = type;
    p.position = position;
    p.timeLeft = timeLeft;
    p.spawner = spawner;
    m_pickups.push_back(p);
}

bool World::Collect(Tank& tank, PickupType type)
{
    const PickupRules& rules = m_defs.pickups;
    if (type == PickupType::ARMOR)
    {
        if (tank.hitPoints >= tank.stats.maxHitPoints)
        {
            return false;
        }
        tank.hitPoints = std::min(tank.stats.maxHitPoints, tank.hitPoints + rules.armorAmount);
        return true;
    }
    bool useful = false;
    for (int slot = 0; slot < WEAPON_SLOTS; ++slot)
    {
        const int max = tank.stats.maxAmmo[slot];
        if (max <= 0 || tank.ammo[slot] >= max)
        {
            continue;
        }
        const int amount = std::max(1, static_cast<int>(std::ceil(max * rules.ammoAmount)));
        tank.ammo[slot] = std::min(max, tank.ammo[slot] + amount);
        useful = true;
    }
    return useful;
}

void World::StepPickups(float dt)
{
    for (std::size_t i = 0; i < m_spawners.size(); ++i)
    {
        PickupSpawner& s = m_spawners[i];
        if (s.present)
        {
            continue;
        }
        s.timer -= dt;
        if (s.timer <= 0.0f)
        {
            s.present = true;
            AddPickup(s.type, s.position, -1.0f, static_cast<int>(i));
        }
    }

    for (std::size_t i = 0; i < m_pickups.size();)
    {
        bool remove = false;
        if (m_pickups[i].timeLeft >= 0.0f)
        {
            m_pickups[i].timeLeft -= dt;
            remove = m_pickups[i].timeLeft <= 0.0f;
        }
        for (Tank& t : m_tanks)
        {
            if (remove || !t.alive)
            {
                continue;
            }
            const Pickup& p = m_pickups[i]; // again each time: a hook's actions may add pickups
            const glm::vec2 d{t.position.x - p.position.x, t.position.z - p.position.z};
            const float dy = t.position.y - p.position.y;
            if (glm::dot(d, d) > t.stats.pickupRadius * t.stats.pickupRadius || dy < -1.0f || dy > 3.0f)
            {
                continue;
            }
            const PickupType type = p.type;
            if (m_scripts && m_scripts->Hooks(ScriptHook::ALLOW_PICKUP) && !m_scripts->AllowPickup(t.id, type))
            {
                continue;
            }
            if (t.alive && Collect(t, type))
            {
                m_events.push_back({SimEvent::Type::PICKUP_COLLECTED, t.id, 0, static_cast<std::size_t>(type), 0.0f,
                                    m_pickups[i].position});
                if (m_scripts && m_scripts->Wants(ScriptEvent::PICKUP_COLLECTED))
                {
                    m_scripts->Queue(ScriptEvent::PICKUP_COLLECTED,
                                     {script::Value::Tank(t.id), script::Value::Text(PickupKindName(type))});
                }
                remove = true;
            }
        }
        const Pickup& p = m_pickups[i];
        if (remove)
        {
            if (p.spawner >= 0)
            {
                PickupSpawner& s = m_spawners[static_cast<std::size_t>(p.spawner)];
                s.present = false;
                s.timer = s.respawnTime;
            }
            m_pickups.erase(m_pickups.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

void World::StepTargets(float dt)
{
    for (std::size_t i = 0; i < m_targets.size(); ++i)
    {
        Target& t = m_targets[i];
        if (t.alive)
        {
            continue;
        }
        t.respawnTimer -= dt;
        if (t.respawnTimer <= 0.0f)
        {
            t.alive = true;
            t.hitPoints = t.maxHitPoints;
            m_events.push_back({SimEvent::Type::TARGET_RESPAWNED, 0, 0, i, 0.0f, t.box.Center()});
        }
    }
}

void World::SetTargetState(std::size_t index, bool alive, float hitPoints)
{
    if (index < m_targets.size())
    {
        m_targets[index].alive = alive;
        m_targets[index].hitPoints = hitPoints;
    }
}

// ---------------------------------------------------------------------------
// Match flow: scoring, flags, match end and restart
// ---------------------------------------------------------------------------

void World::SetTankName(std::uint32_t id, std::string name)
{
    if (Tank* t = FindTankMutable(id))
    {
        t->name = std::move(name);
    }
}

void World::SetTankRankTier(std::uint32_t id, std::uint8_t tier)
{
    if (Tank* t = FindTankMutable(id))
    {
        t->rankTier = tier;
    }
}

const Flag* World::CarriedFlag(std::uint32_t tankId) const
{
    for (const Flag& f : m_flags)
    {
        if (f.state == Flag::State::CARRIED && f.carrier == tankId)
        {
            return &f;
        }
    }
    return nullptr;
}

void World::SetTeamScore(int team, int score)
{
    if (team >= 0 && team < MAX_TEAMS)
    {
        m_match.teamScores[static_cast<std::size_t>(team)] = score;
    }
}

void World::ReturnFlag(Flag& flag, std::uint32_t by)
{
    flag.state = Flag::State::HOME;
    flag.position = flag.home;
    flag.carrier = 0;
    flag.returnTimer = 0.0f;
    m_events.push_back({SimEvent::Type::FLAG_RETURNED, by, 0, static_cast<std::size_t>(flag.team), 0.0f, flag.home});
}

void World::DropFlag(const Tank& tank)
{
    for (Flag& f : m_flags)
    {
        if (f.state != Flag::State::CARRIED || f.carrier != tank.id)
        {
            continue;
        }
        f.state = Flag::State::DROPPED;
        f.carrier = 0;
        f.position = tank.position;
        f.returnTimer = 0.0f; // no countdown: when it goes home is up to the scripts
        m_flagDroppedFor[static_cast<std::size_t>(&f - m_flags.data())] = 0.0f;
        m_events.push_back(
            {SimEvent::Type::FLAG_DROPPED, tank.id, 0, static_cast<std::size_t>(f.team), 0.0f, f.position});
    }
}

void World::DropOrphanedFlags()
{
    for (std::size_t i = 0; i < m_flags.size(); ++i)
    {
        Flag& f = m_flags[i];
        if (f.state != Flag::State::CARRIED)
        {
            continue;
        }
        const Tank* carrier = FindTank(f.carrier);
        if (carrier && carrier->alive)
        {
            continue;
        }
        f.state = Flag::State::DROPPED;
        f.carrier = 0;
        f.returnTimer = 0.0f;
        m_flagDroppedFor[i] = 0.0f;
        m_events.push_back({SimEvent::Type::FLAG_DROPPED, 0, 0, static_cast<std::size_t>(f.team), 0.0f, f.position});
    }
}

void World::StepFlags(float dt)
{
    const MatchRules& rules = m_defs.match;
    auto touching = [&](const Tank& t, const glm::vec3& p)
    {
        const glm::vec2 d{t.position.x - p.x, t.position.z - p.z};
        const float dy = t.position.y - p.y;
        return glm::dot(d, d) <= rules.flagRadius * rules.flagRadius && dy > -2.0f && dy < 4.0f;
    };
    // The mechanics: carried flags go with their carriers, dropped ones count
    // the time. Taking, returning and capturing are the scripts' (flag_touched,
    // flag_base_touched).
    for (std::size_t i = 0; i < m_flags.size(); ++i)
    {
        Flag& f = m_flags[i];
        if (f.state == Flag::State::CARRIED)
        {
            if (const Tank* carrier = FindTank(f.carrier); carrier && carrier->alive)
            {
                f.position = carrier->position;
            }
        }
        else if (f.state == Flag::State::DROPPED)
        {
            f.returnTimer = std::max(0.0f, f.returnTimer - dt);
            m_flagDroppedFor[i] += dt;
        }
    }
    const bool wantsFlag = m_scripts && m_scripts->Wants(ScriptEvent::FLAG_TOUCHED);
    const bool wantsBase = m_scripts && m_scripts->Wants(ScriptEvent::FLAG_BASE_TOUCHED);
    if (!wantsFlag && !wantsBase)
    {
        return;
    }
    // Each touch is checked against the flags as the touches before it left
    // them, and handled at once: queued, a touch would outlive a capture or a
    // return in the same tick and act on a flag that has since gone home
    // (a teammate beside a capturing carrier took the flag from its base).
    m_scripts->Flush(); // this tick's earlier events first, in order
    for (std::size_t i = 0; i < m_flags.size(); ++i)
    {
        for (std::size_t j = 0; j < m_tanks.size() && Playing(); ++j)
        {
            const Tank& t = m_tanks[j];
            if (!t.alive)
            {
                continue;
            }
            const std::uint32_t id = t.id;
            const Flag& f = m_flags[i];
            if (wantsFlag && !(f.state == Flag::State::CARRIED && f.carrier == id) && touching(t, f.position))
            {
                m_scripts->RaiseNow(ScriptEvent::FLAG_TOUCHED,
                                    {script::Value::Tank(id), script::Value::Flag(static_cast<int>(i))});
                m_scripts->Flush();
            }
            if (j >= m_tanks.size() || m_tanks[j].id != id || !m_tanks[j].alive || !Playing())
            {
                continue;
            }
            if (wantsBase && touching(m_tanks[j], m_flags[i].home))
            {
                m_scripts->RaiseNow(ScriptEvent::FLAG_BASE_TOUCHED,
                                    {script::Value::Tank(id), script::Value::Team(m_flags[i].team)});
                m_scripts->Flush();
            }
        }
    }
}

void World::StepMatch(float dt)
{
    if (m_match.phase == MatchPhase::INTERMISSION)
    {
        m_match.intermissionLeft -= dt;
        if (m_match.intermissionLeft <= 0.0f)
        {
            StartMatch();
        }
        return;
    }
    m_match.elapsed += dt;
    // Every tick from the limit on, while the match goes on (overtime, if a
    // script refuses to end it): the mode's script ends it (or doesn't).
    if (m_scripts && m_rules.timeLimit > 0.0f && m_match.elapsed >= m_rules.timeLimit &&
        m_scripts->Wants(ScriptEvent::TIME_LIMIT))
    {
        m_scripts->Queue(ScriptEvent::TIME_LIMIT, {});
        m_scripts->Flush();
    }
}

void World::EndMatchNow()
{
    if (!Playing())
    {
        return;
    }
    if (m_scripts && m_scripts->Wants(ScriptEvent::TIME_LIMIT))
    {
        m_scripts->Queue(ScriptEvent::TIME_LIMIT, {});
        m_scripts->Flush();
    }
    if (Playing())
    { // no script ended it
        m_match.winnerTeam = -1;
        m_match.winnerTank = 0;
        EndMatch();
        FlushScripts();
    }
}

void World::EndMatch()
{
    m_match.phase = MatchPhase::INTERMISSION;
    m_match.intermissionLeft = m_defs.match.intermission;
    m_projectiles.clear();
    m_drones.clear();
    for (Tank& t : m_tanks)
    {
        t.velocity = glm::vec3(0.0f);
        t.activeOn = false;
        t.shieldUp = false;
    }
    m_events.push_back({SimEvent::Type::MATCH_ENDED, m_match.winnerTank, 0,
                        static_cast<std::size_t>(m_match.winnerTeam + 1), 0.0f, glm::vec3(0.0f)});
    if (m_scripts && m_scripts->Wants(ScriptEvent::MATCH_ENDED))
    {
        m_scripts->Queue(ScriptEvent::MATCH_ENDED,
                         {script::Value::Team(m_match.winnerTeam), script::Value::Tank(m_match.winnerTank)});
    }
}

void World::StartMatch()
{
    ++m_match.number;
    m_match.phase = MatchPhase::PLAYING;
    m_match.elapsed = 0.0f;
    m_match.intermissionLeft = 0.0f;
    m_match.teamScores = {};
    m_match.winnerTeam = -1;
    m_match.winnerTank = 0;
    m_projectiles.clear();
    m_drones.clear();
    for (Flag& f : m_flags)
    {
        f.state = Flag::State::HOME;
        f.position = f.home;
        f.carrier = 0;
        f.returnTimer = 0.0f;
    }
    // Fresh pickups: spawners full, combat drops gone.
    m_pickups.clear();
    for (std::size_t i = 0; i < m_spawners.size(); ++i)
    {
        m_spawners[i].present = true;
        m_spawners[i].timer = 0.0f;
        AddPickup(m_spawners[i].type, m_spawners[i].position, -1.0f, static_cast<int>(i));
    }
    m_events.push_back({SimEvent::Type::MATCH_STARTED, 0, 0, m_match.number, 0.0f, glm::vec3(0.0f)});
    if (m_scripts)
    {
        m_scripts->ResetMatch();
        if (m_scripts->Wants(ScriptEvent::MATCH_STARTED))
        {
            m_scripts->Queue(ScriptEvent::MATCH_STARTED, {});
        }
    }
    for (Tank& t : m_tanks)
    {
        t.score = t.kills = t.deaths = t.captures = 0;
        if (!t.waiting) // still choosing a tank: they come in when they fire
        {
            SpawnTank(t);
        }
    }
}

float World::Raycast(const glm::vec3& origin, const glm::vec3& dir, float maxDistance, std::uint32_t ignoreTank) const
{
    return CastRay(origin, dir, maxDistance, ignoreTank, 0).distance;
}

World::LobPrediction World::PredictLob(const Tank& tank, const WeaponDef& weapon) const
{
    LobPrediction out;
    const float dt = static_cast<float>(1.0 / TICK_RATE);
    glm::vec3 position = tank.Muzzle();
    glm::vec3 velocity = tank.AimDirection() * weapon.speed;
    const float gravity = m_defs.movement.gravity * std::max(weapon.gravity, 0.0f);
    out.path.push_back(position);
    // The same steps as StepProjectiles: gravity, move, hit, then the fuse.
    for (float timeLeft = weapon.lifetime; timeLeft > 0.0f; timeLeft -= dt)
    {
        velocity.y -= gravity * dt;
        const glm::vec3 to = position + velocity * dt;
        float bestT = 2.0f;
        if (to.y < 0.0f && position.y >= 0.0f)
        {
            bestT = position.y / (position.y - to.y);
        }
        ForEachBlockerAlong(position, to, weapon.radius,
                            [&](const CollisionShape& shape)
                            {
                                if (const auto h = SweepSphereShape(position, to, weapon.radius, shape);
                                    h && h->t < bestT)
                                {
                                    bestT = h->t;
                                }
                            });
        if (bestT <= 1.0f)
        {
            out.end = position + (to - position) * bestT;
            out.path.push_back(out.end);
            return out;
        }
        position = to;
        out.path.push_back(position);
    }
    out.end = position;
    out.burst = true;
    return out;
}

float World::RaycastStatic(const glm::vec3& origin, const glm::vec3& dir, float maxDistance) const
{
    return RaycastStaticImpl(origin, dir, maxDistance, false);
}

float World::RaycastDrive(const glm::vec3& origin, const glm::vec3& dir, float maxDistance) const
{
    return RaycastStaticImpl(origin, dir, maxDistance, true);
}

float World::RaycastStaticImpl(const glm::vec3& origin, const glm::vec3& dir, float maxDistance, bool climbRamps) const
{
    const glm::vec3 end = origin + dir * maxDistance;
    float best = 1.0f;
    if (end.y < 0.0f && origin.y >= 0.0f)
    {
        best = origin.y / (origin.y - end.y);
    }
    ForEachBlockerAlong(origin, end, 0.0f,
                        [&](const CollisionShape& shape)
                        {
                            if (const auto h = SweepSphereShape(origin, end, 0.0f, shape); h && h->t < best)
                            {
                                if (!(climbRamps && h->slope && Walkable(shape)))
                                {
                                    best = h->t;
                                }
                            }
                        });
    return best * maxDistance;
}

} // namespace tg::sim
