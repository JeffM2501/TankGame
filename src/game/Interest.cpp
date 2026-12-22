#include "game/Interest.h"

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace tg::game {

sim::Tank filterTank(const sim::Tank& tank, std::uint32_t viewerTank, bool visible)
{
    if (tank.id == viewerTank)
        return tank;
    if (visible) {
        sim::Tank t = tank;
        t.charge = 0.0f;
        t.cooldown = {0.0f, 0.0f};
        t.ammo = {0, 0};
        t.activeCooldown = 0.0f;
        t.activeHeld = false;
        return t;
    }
    // The roster entry only. Build-derived fields come with the loadout.
    sim::Tank t;
    t.id = tank.id;
    t.team = tank.team;
    t.name = tank.name;
    t.score = tank.score;
    t.kills = tank.kills;
    t.deaths = tank.deaths;
    t.captures = tank.captures;
    t.loadout = tank.loadout;
    t.chassis = tank.chassis;
    t.weapons = tank.weapons;
    t.passives = tank.passives;
    t.active = tank.active;
    t.stats = tank.stats;
    t.alive = tank.alive;
    t.hidden = true;
    return t;
}

namespace {

std::int16_t quantizeRadar(float metres)
{
    const float units = std::round(metres / net::kRadarUnit);
    return static_cast<std::int16_t>(std::clamp(units, -32767.0f, 32767.0f));
}

} // namespace

net::RadarUpdate buildRadar(const sim::World& world, const sim::Visibility& visibility, std::uint32_t viewerTank)
{
    net::RadarUpdate radar;
    radar.tick = static_cast<std::uint32_t>(world.tickCount());
    const sim::Tank* viewer = world.findTank(viewerTank);
    radar.jammed = viewer && viewer->alive && viewer->jammed;
    for (const sim::RadarContact& c : visibility.radar(viewerTank)) {
        const sim::Tank* t = world.findTank(c.id);
        if (!t)
            continue;
        net::RadarContact out;
        out.id = c.id;
        out.x = quantizeRadar(t->position.x);
        out.z = quantizeRadar(t->position.z);
        const float turns = t->hullYaw / glm::two_pi<float>();
        out.heading = static_cast<std::uint8_t>(static_cast<int>(std::round(turns * 256.0f)) & 0xFF);
        out.flags = c.flags;
        radar.contacts.push_back(out);
    }
    return radar;
}

glm::vec3 radarPosition(const net::RadarContact& contact)
{
    return {static_cast<float>(contact.x) * net::kRadarUnit, 0.0f, static_cast<float>(contact.z) * net::kRadarUnit};
}

float radarHeading(const net::RadarContact& contact)
{
    return static_cast<float>(contact.heading) / 256.0f * glm::two_pi<float>();
}

WorldSnapshot filterSnapshot(const WorldSnapshot& full, const sim::World& world, const sim::Visibility& visibility,
                             std::uint32_t viewerTank)
{
    using Type = sim::SimEvent::Type;
    const sim::Tank* viewer = world.findTank(viewerTank);

    // The viewer itself, or a teammate (never in free-for-all).
    auto friendly = [&](std::uint32_t tankId) {
        if (tankId == 0)
            return false;
        if (tankId == viewerTank)
            return true;
        const sim::Tank* t = world.findTank(tankId);
        return viewer && t && !world.isEnemy(viewer->team, viewer->id, t->team, t->id);
    };
    auto friendlyTeam = [&](std::uint32_t owner, int team) {
        if (owner == viewerTank)
            return true;
        return viewer && world.rules().teams > 1 && team == viewer->team;
    };
    auto sees = [&](const glm::vec3& p) { return visibility.seesPoint(world, viewerTank, p); };
    auto hears = [&](const glm::vec3& p) { return viewer && sim::hearsShot(viewer->position, p); };
    auto knows = [&](std::uint32_t tankId) { return tankId != 0 && visibility.visible(viewerTank, tankId); };

    WorldSnapshot s;
    s.tick = full.tick;
    s.tanks.reserve(full.tanks.size());
    for (const sim::Tank& t : full.tanks) {
        // Marked and sensed enemies behind walls come through the radar only.
        s.tanks.push_back(filterTank(t, viewerTank, visibility.visible(viewerTank, t.id)));
    }
    for (const sim::Projectile& p : full.projectiles)
        if (friendlyTeam(p.owner, p.team) || sees(p.position))
            s.projectiles.push_back(p);
    for (const sim::Drone& d : full.drones)
        if (friendlyTeam(d.owner, d.team) || sees(d.hitbox().center()) ||
            sees(d.position + glm::vec3(0.0f, 1.2f, 0.0f)))
            s.drones.push_back(d);
    s.pickups = full.pickups;
    s.targets = full.targets;
    s.movers = full.movers;
    s.match = full.match;
    s.flags = full.flags;

    for (const sim::SimEvent& e : full.events) {
        bool deliver = false;
        switch (e.type) {
        case Type::TargetDamaged:
        case Type::TargetDestroyed:
        case Type::TargetRespawned:
        case Type::LoadoutChanged:
        case Type::FlagTaken:
        case Type::FlagDropped:
        case Type::FlagReturned:
        case Type::FlagCaptured:
        case Type::MatchEnded:
        case Type::MatchStarted:
            deliver = true;
            break;
        case Type::TankDestroyed: {
            // Everyone gets the kill list; only those who see it get where.
            sim::SimEvent kill = e;
            if (!friendly(e.a) && !friendly(e.b) && !knows(e.a) && !sees(e.position)) {
                kill.position = glm::vec3(0.0f);
                kill.index = sim::SimEvent::kUnseen;
            }
            s.events.push_back(kill);
            continue;
        }
        case Type::ShotFired:
            if (e.a == 0) { // a drone's shot: b = drone
                const sim::Drone* d = nullptr;
                for (const sim::Drone& x : full.drones)
                    if (x.id == e.b)
                        d = &x;
                deliver = (d && friendlyTeam(d->owner, d->team)) || sees(e.position) || hears(e.position);
            } else {
                deliver = friendly(e.a) || knows(e.a) || sees(e.position) || hears(e.position);
            }
            break;
        case Type::Explosion:
            deliver = friendly(e.a) || sees(e.position) || hears(e.position);
            break;
        case Type::Beam:
            deliver = friendly(e.a) || knows(e.a) || sees(e.position) || sees(e.end);
            break;
        case Type::TankDamaged:
        case Type::Healed:
        case Type::TankMarked:
            deliver = friendly(e.a) || friendly(e.b) || knows(e.a);
            break;
        case Type::TankSpawned:
            deliver = friendly(e.a) || knows(e.a);
            break;
        case Type::ProjectileHit:
        case Type::ShieldBlocked:
        case Type::PickupCollected:
        case Type::DroneDeployed:
        case Type::DroneDestroyed:
        case Type::AreaEffect:
            deliver = friendly(e.a) || sees(e.position);
            break;
        case Type::TriggerEntered:
        case Type::TriggerLeft:
            break; // the server's (scripts, Phase 7): they would say where tanks are
        }
        if (deliver)
            s.events.push_back(e);
    }
    return s;
}

} // namespace tg::game
