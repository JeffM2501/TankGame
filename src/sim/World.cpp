#include "sim/World.h"

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace tg::sim {

namespace {

constexpr float kMinPitch = glm::radians(-10.0f);
constexpr float kMaxPitch = glm::radians(30.0f);
constexpr int kCollisionIterations = 4;

float wrapAngle(float a)
{
    a = std::fmod(a + glm::pi<float>(), glm::two_pi<float>());
    if (a < 0.0f)
        a += glm::two_pi<float>();
    return a - glm::pi<float>();
}

} // namespace

// ---------------------------------------------------------------------------
// Tank helpers
// ---------------------------------------------------------------------------

glm::vec3 Tank::turretPivot() const
{
    return position + rotateY(chassis->turretPivot, hullYaw);
}

glm::vec3 Tank::aimDirection() const
{
    return directionFromYawPitch(aimYaw, aimPitch);
}

glm::vec3 Tank::muzzle() const
{
    return turretPivot() + aimDirection() * chassis->muzzleLength;
}

CollisionBox Tank::hitbox() const
{
    return CollisionBox::fromSize(position, chassis->hitbox, hullYaw);
}

// ---------------------------------------------------------------------------
// World
// ---------------------------------------------------------------------------

World::World(const Defs& defs, const Map& map) : m_defs(defs), m_map(map)
{
    for (std::size_t i = 0; i < m_map.entities.size(); ++i) {
        const MapEntity& e = m_map.entities[i];
        const float yaw = glm::radians(e.transform.yawDegrees);
        if (e.box) {
            const auto box = CollisionBox::fromSize(e.transform.position, e.box->size, yaw);
            if (e.target) {
                Target t;
                t.entity = e.id;
                t.box = box;
                t.maxHitPoints = t.hitPoints = e.target->hitPoints;
                t.respawnTime = e.target->respawnTime;
                m_targets.push_back(t);
            } else {
                m_solids.push_back(SolidBox{e.id, box, e.box->material});
            }
        }
        if (e.spawn)
            m_spawns.push_back(SpawnPoint{e.transform.position, yaw, e.spawn->team});
    }
    if (m_spawns.empty())
        m_spawns.push_back(SpawnPoint{});
}

template <class Fn>
void World::forEachBlocker(Fn&& fn) const
{
    for (const SolidBox& s : m_solids)
        fn(s.box);
    for (const Target& t : m_targets)
        if (t.alive)
            fn(t.box);
}

std::uint32_t World::addTank(const std::string& chassisId, const std::string& weaponId, int team)
{
    const ChassisDef* chassis = m_defs.findChassis(chassisId);
    const WeaponDef* weapon = m_defs.findWeapon(weaponId);
    if (!chassis || !weapon)
        return 0;

    Tank tank;
    tank.id = m_nextTankId++;
    tank.chassis = chassis;
    tank.mainWeapon = weapon;
    tank.team = team;
    spawnTank(tank);
    m_tanks.push_back(tank);
    m_inputs.emplace_back();
    return tank.id;
}

void World::removeTank(std::uint32_t id)
{
    for (std::size_t i = 0; i < m_tanks.size(); ++i) {
        if (m_tanks[i].id == id) {
            m_tanks.erase(m_tanks.begin() + static_cast<std::ptrdiff_t>(i));
            m_inputs.erase(m_inputs.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

void World::setInput(std::uint32_t tankId, const TankInput& input)
{
    for (std::size_t i = 0; i < m_tanks.size(); ++i)
        if (m_tanks[i].id == tankId)
            m_inputs[i] = input;
}

const Tank* World::findTank(std::uint32_t id) const
{
    for (const Tank& t : m_tanks)
        if (t.id == id)
            return &t;
    return nullptr;
}

Tank* World::findTankMutable(std::uint32_t id)
{
    for (Tank& t : m_tanks)
        if (t.id == id)
            return &t;
    return nullptr;
}

void World::spawnTank(Tank& tank)
{
    // Prefer spawn points on the tank's team; rotate through them.
    std::size_t chosen = m_nextSpawn % m_spawns.size();
    for (std::size_t i = 0; i < m_spawns.size(); ++i) {
        const std::size_t idx = (m_nextSpawn + i) % m_spawns.size();
        if (m_spawns[idx].team == tank.team) {
            chosen = idx;
            break;
        }
    }
    m_nextSpawn = chosen + 1;

    const SpawnPoint& sp = m_spawns[chosen];
    tank.position = sp.position;
    tank.velocity = glm::vec3(0.0f);
    tank.hullYaw = sp.yaw;
    tank.aimYaw = sp.yaw;
    tank.aimPitch = 0.0f;
    tank.grounded = false;
    tank.hitPoints = tank.chassis->hitPoints;
    tank.charge = tank.chassis->capacitor;
    tank.fireCooldown = 0.0f;
    tank.alive = true;
    tank.respawnTimer = 0.0f;
    m_events.push_back({SimEvent::Type::TankSpawned, tank.id, 0, 0, 0.0f, tank.position});
}

void World::step(float dt)
{
    m_events.clear();
    for (std::size_t i = 0; i < m_tanks.size(); ++i)
        stepTank(m_tanks[i], m_inputs[i], dt);
    stepProjectiles(dt);
    stepTargets(dt);
    ++m_tick;
    recordHitboxHistory();
}

void World::stepTank(Tank& tank, const TankInput& input, float dt)
{
    if (!tank.alive) {
        tank.respawnTimer -= dt;
        if (tank.respawnTimer <= 0.0f)
            spawnTank(tank);
        return;
    }
    if (!advanceTank(tank, input, dt))
        return;

    const WeaponDef& w = *tank.mainWeapon;
    Projectile p;
    p.id = m_nextProjectileId++;
    p.owner = tank.id;
    p.position = tank.muzzle();
    p.velocity = tank.aimDirection() * w.projectileSpeed;
    p.timeLeft = w.lifetime;
    p.damage = w.damage;
    p.radius = w.projectileRadius;
    p.rewindTicks = std::min(input.rewindTicks, kMaxRewindTicks);
    m_projectiles.push_back(p);
    m_events.push_back({SimEvent::Type::ShotFired, tank.id, 0, 0, 0.0f, p.position});
}

bool World::advanceTank(Tank& tank, const TankInput& input, float dt) const
{
    if (!tank.alive)
        return false;
    const ChassisDef& c = *tank.chassis;
    const float forward = std::clamp(input.forward, -1.0f, 1.0f);
    const float turn = std::clamp(input.turn, -1.0f, 1.0f);

    tank.hullYaw = wrapAngle(tank.hullYaw + turn * glm::radians(c.turnRate) * dt);
    tank.aimYaw = wrapAngle(input.aimYaw);
    tank.aimPitch = std::clamp(input.aimPitch, kMinPitch, kMaxPitch);

    // Arcade movement: horizontal velocity follows input instantly.
    const float speed = forward * c.topSpeed * (forward < 0.0f ? c.reverseFactor : 1.0f);
    const glm::vec3 fwd = forwardFromYaw(tank.hullYaw);
    tank.velocity.x = fwd.x * speed;
    tank.velocity.z = fwd.z * speed;
    if (input.jump && tank.grounded) {
        tank.velocity.y = m_defs.movement.jumpSpeed;
        tank.grounded = false;
    }
    moveTank(tank, dt);

    // Capacitor and weapon.
    tank.charge = std::min(c.capacitor, tank.charge + c.recharge * dt);
    tank.fireCooldown = std::max(0.0f, tank.fireCooldown - dt);
    const WeaponDef& w = *tank.mainWeapon;
    if (input.fire && tank.fireCooldown <= 0.0f && tank.charge >= w.chargeCost) {
        tank.charge -= w.chargeCost;
        tank.fireCooldown = w.cooldown;
        return true;
    }
    return false;
}

void World::setTargetState(std::size_t index, bool alive, float hitPoints)
{
    if (index < m_targets.size()) {
        m_targets[index].alive = alive;
        m_targets[index].hitPoints = hitPoints;
    }
}

void World::recordHitboxHistory()
{
    std::vector<HitboxRecord> records;
    records.reserve(m_tanks.size());
    for (const Tank& t : m_tanks)
        records.push_back({t.id, t.hitbox(), t.alive});
    m_hitboxHistory.emplace_back(m_tick, std::move(records));
    if (m_hitboxHistory.size() > kMaxRewindTicks + 4)
        m_hitboxHistory.erase(m_hitboxHistory.begin());
}

void World::moveTank(Tank& tank, float dt) const
{
    const ChassisDef& c = *tank.chassis;
    const float radius = c.collisionRadius;
    const float height = c.hitbox.y;
    const float step = m_defs.movement.stepHeight;

    // Horizontal: move, then push out of anything taller than a step.
    glm::vec2 xz{tank.position.x + tank.velocity.x * dt, tank.position.z + tank.velocity.z * dt};
    for (int iter = 0; iter < kCollisionIterations; ++iter) {
        bool pushed = false;
        forEachBlocker([&](const CollisionBox& box) {
            const bool overlapsVertically = box.top() > tank.position.y + step && box.bottom() < tank.position.y + height;
            if (!overlapsVertically)
                return;
            if (const auto push = circleBoxPushOut(xz, radius, box)) {
                xz += *push;
                pushed = true;
            }
        });
        if (!pushed)
            break;
    }
    const glm::vec2 halfSize = m_map.size * 0.5f - glm::vec2(radius);
    xz = glm::clamp(xz, -halfSize, halfSize);
    tank.position.x = xz.x;
    tank.position.z = xz.y;

    // Vertical: gravity, then land on the highest floor below us.
    const float prevY = tank.position.y;
    tank.velocity.y -= m_defs.movement.gravity * dt;
    float y = prevY + tank.velocity.y * dt;

    float floor = 0.0f;
    float ceiling = std::numeric_limits<float>::max();
    forEachBlocker([&](const CollisionBox& box) {
        if (!circleOverlapsBox(xz, radius, box))
            return;
        if (box.top() <= prevY + step + 1e-4f)
            floor = std::max(floor, box.top());
        else if (box.bottom() >= prevY + height - 1e-4f)
            ceiling = std::min(ceiling, box.bottom());
    });

    if (y + height > ceiling) {
        y = ceiling - height;
        tank.velocity.y = std::min(tank.velocity.y, 0.0f);
    }
    if (y <= floor) {
        y = floor;
        tank.velocity.y = 0.0f;
        tank.grounded = true;
    } else {
        tank.grounded = false;
    }
    tank.position.y = y;
}

void World::stepProjectiles(float dt)
{
    for (std::size_t i = 0; i < m_projectiles.size();) {
        Projectile& p = m_projectiles[i];
        const glm::vec3 from = p.position;
        const glm::vec3 to = from + p.velocity * dt;

        // Find the earliest hit along this tick's path.
        float bestT = std::numeric_limits<float>::max();
        enum class HitKind { None, Ground, Solid, Target, Tank } kind = HitKind::None;
        std::size_t hitIndex = 0;

        if (to.y < 0.0f && from.y >= 0.0f) {
            bestT = from.y / (from.y - to.y);
            kind = HitKind::Ground;
        }
        for (const SolidBox& s : m_solids) {
            if (const auto t = sweepSphereBox(from, to, p.radius, s.box); t && *t < bestT) {
                bestT = *t;
                kind = HitKind::Solid;
            }
        }
        for (std::size_t ti = 0; ti < m_targets.size(); ++ti) {
            if (!m_targets[ti].alive)
                continue;
            if (const auto t = sweepSphereBox(from, to, p.radius, m_targets[ti].box); t && *t < bestT) {
                bestT = *t;
                kind = HitKind::Target;
                hitIndex = ti;
            }
        }
        // Tanks: test against where the shooter saw them (lag compensation).
        const std::vector<HitboxRecord>* rewound = nullptr;
        if (p.rewindTicks > 0 && m_tick >= p.rewindTicks) {
            const std::uint64_t wanted = m_tick - p.rewindTicks;
            for (const auto& [tick, records] : m_hitboxHistory)
                if (tick == wanted)
                    rewound = &records;
        }
        for (std::size_t ti = 0; ti < m_tanks.size(); ++ti) {
            const Tank& t = m_tanks[ti];
            if (!t.alive || t.id == p.owner)
                continue;
            CollisionBox box = t.hitbox();
            if (rewound) {
                const auto it = std::find_if(rewound->begin(), rewound->end(),
                                             [&](const HitboxRecord& r) { return r.id == t.id; });
                if (it == rewound->end() || !it->alive)
                    continue; // wasn't there (or was dead) when the shot was aimed
                box = it->box;
            }
            if (const auto hit = sweepSphereBox(from, to, p.radius, box); hit && *hit < bestT) {
                bestT = *hit;
                kind = HitKind::Tank;
                hitIndex = ti;
            }
        }

        if (kind != HitKind::None) {
            const glm::vec3 impact = from + (to - from) * bestT;
            m_events.push_back({SimEvent::Type::ProjectileHit, p.owner, 0, 0, 0.0f, impact});
            if (kind == HitKind::Target) {
                Target& t = m_targets[hitIndex];
                t.hitPoints -= p.damage;
                m_events.push_back({SimEvent::Type::TargetDamaged, 0, p.owner, hitIndex, p.damage, impact});
                if (t.hitPoints <= 0.0f) {
                    t.alive = false;
                    t.respawnTimer = t.respawnTime;
                    m_events.push_back({SimEvent::Type::TargetDestroyed, 0, p.owner, hitIndex, 0.0f, t.box.center()});
                }
            } else if (kind == HitKind::Tank) {
                damageTank(m_tanks[hitIndex], p.damage, p.owner);
            }
            m_projectiles.erase(m_projectiles.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }

        p.position = to;
        p.timeLeft -= dt;
        if (p.timeLeft <= 0.0f) {
            m_projectiles.erase(m_projectiles.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

void World::damageTank(Tank& victim, float amount, std::uint32_t attacker)
{
    victim.hitPoints -= amount;
    m_events.push_back({SimEvent::Type::TankDamaged, victim.id, attacker, 0, amount, victim.position});
    if (victim.hitPoints <= 0.0f) {
        victim.hitPoints = 0.0f;
        victim.alive = false;
        victim.respawnTimer = victim.chassis->respawnTime;
        m_events.push_back({SimEvent::Type::TankDestroyed, victim.id, attacker, 0, 0.0f, victim.position});
    }
}

void World::stepTargets(float dt)
{
    for (std::size_t i = 0; i < m_targets.size(); ++i) {
        Target& t = m_targets[i];
        if (t.alive)
            continue;
        t.respawnTimer -= dt;
        if (t.respawnTimer <= 0.0f) {
            t.alive = true;
            t.hitPoints = t.maxHitPoints;
            m_events.push_back({SimEvent::Type::TargetRespawned, 0, 0, i, 0.0f, t.box.center()});
        }
    }
}

float World::raycast(const glm::vec3& origin, const glm::vec3& dir, float maxDistance, std::uint32_t ignoreTank) const
{
    const glm::vec3 end = origin + dir * maxDistance;
    float best = 1.0f;
    if (end.y < 0.0f && origin.y >= 0.0f)
        best = origin.y / (origin.y - end.y);
    forEachBlocker([&](const CollisionBox& box) {
        if (const auto t = sweepSphereBox(origin, end, 0.0f, box); t && *t < best)
            best = *t;
    });
    for (const Tank& t : m_tanks) {
        if (!t.alive || t.id == ignoreTank)
            continue;
        if (const auto hit = sweepSphereBox(origin, end, 0.0f, t.hitbox()); hit && *hit < best)
            best = *hit;
    }
    return best * maxDistance;
}

} // namespace tg::sim
