#include "game/Interest.h"

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace tg::game
{

sim::Tank FilterTank(const sim::Tank& tank, std::uint32_t viewerTank, bool visible)
{
    if (tank.id == viewerTank)
    {
        return tank;
    }
    if (visible)
    {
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

namespace
{

std::int16_t QuantizeRadar(float metres)
{
    const float units = std::round(metres / net::RADAR_UNIT);
    return static_cast<std::int16_t>(std::clamp(units, -32767.0f, 32767.0f));
}

} // namespace

net::RadarUpdate BuildRadar(const sim::World& world, const sim::Visibility& visibility, std::uint32_t viewerTank)
{
    net::RadarUpdate radar;
    radar.tick = static_cast<std::uint32_t>(world.TickCount());
    const sim::Tank* viewer = world.FindTank(viewerTank);
    radar.jammed = viewer && viewer->alive && viewer->jammed;
    for (const sim::RadarContact& c : visibility.Radar(viewerTank))
    {
        const sim::Tank* t = world.FindTank(c.id);
        if (!t)
        {
            continue;
        }
        net::RadarContact out;
        out.id = c.id;
        out.x = QuantizeRadar(t->position.x);
        out.z = QuantizeRadar(t->position.z);
        const float turns = t->hullYaw / glm::two_pi<float>();
        out.heading = static_cast<std::uint8_t>(static_cast<int>(std::round(turns * 256.0f)) & 0xFF);
        out.flags = c.flags;
        radar.contacts.push_back(out);
    }
    return radar;
}

glm::vec3 RadarPosition(const net::RadarContact& contact)
{
    return {static_cast<float>(contact.x) * net::RADAR_UNIT, 0.0f, static_cast<float>(contact.z) * net::RADAR_UNIT};
}

float RadarHeading(const net::RadarContact& contact)
{
    return static_cast<float>(contact.heading) / 256.0f * glm::two_pi<float>();
}

WorldSnapshot FilterSnapshot(const WorldSnapshot& full, const sim::World& world, const sim::Visibility& visibility,
                             std::uint32_t viewerTank)
{
    using Type = sim::SimEvent::Type;
    const sim::Tank* viewer = world.FindTank(viewerTank);

    // The viewer itself, or a teammate (never in free-for-all).
    auto friendly = [&](std::uint32_t tankId)
    {
        if (tankId == 0)
        {
            return false;
        }
        if (tankId == viewerTank)
        {
            return true;
        }
        const sim::Tank* t = world.FindTank(tankId);
        return viewer && t && !world.IsEnemy(viewer->team, viewer->id, t->team, t->id);
    };
    auto friendlyTeam = [&](std::uint32_t owner, int team)
    {
        if (owner == viewerTank)
        {
            return true;
        }
        return viewer && world.Rules().teams > 1 && team == viewer->team;
    };
    auto sees = [&](const glm::vec3& p)
    {
        return visibility.SeesPoint(world, viewerTank, p);
    };
    auto hears = [&](const glm::vec3& p)
    {
        return viewer && sim::HearsShot(viewer->position, p);
    };
    auto knows = [&](std::uint32_t tankId)
    {
        return tankId != 0 && visibility.Visible(viewerTank, tankId);
    };

    WorldSnapshot s;
    s.tick = full.tick;
    s.tanks.reserve(full.tanks.size());
    for (const sim::Tank& t : full.tanks)
    {
        // Marked and sensed enemies behind walls come through the radar only.
        s.tanks.push_back(FilterTank(t, viewerTank, visibility.Visible(viewerTank, t.id)));
    }
    for (const sim::Projectile& p : full.projectiles)
    {
        if (friendlyTeam(p.owner, p.team) || sees(p.position))
        {
            s.projectiles.push_back(p);
        }
    }
    for (const sim::Drone& d : full.drones)
    {
        if (friendlyTeam(d.owner, d.team) || sees(d.Hitbox().Center()) ||
            sees(d.position + glm::vec3(0.0f, 1.2f, 0.0f)))
        {
            s.drones.push_back(d);
        }
    }
    s.pickups = full.pickups;
    s.targets = full.targets;
    s.movers = full.movers;
    s.match = full.match;
    s.flags = full.flags;

    for (const sim::SimEvent& e : full.events)
    {
        bool deliver = false;
        switch (e.type)
        {
        case Type::TARGET_DAMAGED:
        case Type::TARGET_DESTROYED:
        case Type::TARGET_RESPAWNED:
        case Type::LOADOUT_CHANGED:
        case Type::FLAG_TAKEN:
        case Type::FLAG_DROPPED:
        case Type::FLAG_RETURNED:
        case Type::FLAG_CAPTURED:
        case Type::MATCH_ENDED:
        case Type::MATCH_STARTED:
            deliver = true;
            break;
        case Type::TANK_DESTROYED:
        {
            // Everyone gets the kill list; only those who see it get where.
            sim::SimEvent kill = e;
            if (!friendly(e.a) && !friendly(e.b) && !knows(e.a) && !sees(e.position))
            {
                kill.position = glm::vec3(0.0f);
                kill.index = sim::SimEvent::UNSEEN;
            }
            s.events.push_back(kill);
            continue;
        }
        case Type::SHOT_FIRED:
            if (e.a == 0)
            { // a drone's shot: b = drone
                const sim::Drone* d = nullptr;
                for (const sim::Drone& x : full.drones)
                {
                    if (x.id == e.b)
                    {
                        d = &x;
                    }
                }
                deliver = (d && friendlyTeam(d->owner, d->team)) || sees(e.position) || hears(e.position);
            }
            else
            {
                deliver = friendly(e.a) || knows(e.a) || sees(e.position) || hears(e.position);
            }
            break;
        case Type::EXPLOSION:
            deliver = friendly(e.a) || sees(e.position) || hears(e.position);
            break;
        case Type::BEAM:
            deliver = friendly(e.a) || knows(e.a) || sees(e.position) || sees(e.end);
            break;
        case Type::TANK_DAMAGED:
        case Type::HEALED:
        case Type::TANK_MARKED:
            deliver = friendly(e.a) || friendly(e.b) || knows(e.a);
            break;
        case Type::TANK_SPAWNED:
            deliver = friendly(e.a) || knows(e.a);
            break;
        case Type::PROJECTILE_HIT:
        case Type::SHIELD_BLOCKED:
        case Type::PICKUP_COLLECTED:
        case Type::DRONE_DEPLOYED:
        case Type::DRONE_DESTROYED:
        case Type::AREA_EFFECT:
            deliver = friendly(e.a) || sees(e.position);
            break;
        case Type::TRIGGER_ENTERED:
        case Type::TRIGGER_LEFT:
            break; // the server's (scripts, Phase 7): they would say where tanks are
        }
        if (deliver)
        {
            s.events.push_back(e);
        }
    }
    return s;
}

} // namespace tg::game
