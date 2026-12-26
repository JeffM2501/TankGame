#include "sim/Visibility.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <optional>

namespace tg::sim {

namespace {

float findTimer(const auto& timers, std::uint32_t id)
{
    const auto it = std::lower_bound(timers.begin(), timers.end(), id,
                                     [](const auto& t, std::uint32_t key) { return t.id < key; });
    return it != timers.end() && it->id == id ? it->left : 0.0f;
}

} // namespace

CameraPose thirdPersonCamera(const World& world, const Tank& tank)
{
    const glm::vec3 pivot = tank.turretPivot();
    const glm::vec3 dir = directionFromYawPitch(tank.aimYaw, tank.aimPitch * 0.6f - 0.2f);
    const glm::vec3 lift{0.0f, 1.2f, 0.0f};
    float distance = 4.0f + tank.chassis->hitbox.z * 1.6f;
    distance = std::min(distance, world.raycastStatic(pivot + lift, -dir, distance) - 0.4f);
    glm::vec3 position = pivot + lift - dir * std::max(distance, 1.0f);
    position.y = std::max(position.y, 0.4f);
    return {position, dir};
}

std::vector<glm::vec3> sightPoints(const Tank& tank)
{
    const CollisionBox box = tank.hitbox();
    const glm::vec3 c = box.center();
    const float inset = 0.85f;
    std::vector<glm::vec3> points;
    points.reserve(16);
    points.push_back(c);
    points.push_back({c.x, box.top() - 0.1f, c.z});
    for (const glm::vec3 side : {glm::vec3(box.half.x, 0, 0), glm::vec3(-box.half.x, 0, 0),
                                 glm::vec3(0, 0, box.half.z), glm::vec3(0, 0, -box.half.z)})
        points.push_back(c + rotateY(side * inset, box.yaw));
    // The corners, low and high, so a tank whose nose, tail or edge shows past cover is seen.
    const float low = box.bottom() + 0.15f;
    const float high = box.top() - 0.1f;
    for (const float sx : {-1.0f, 1.0f})
        for (const float sz : {-1.0f, 1.0f}) {
            const glm::vec3 corner = rotateY(glm::vec3(sx * box.half.x, 0.0f, sz * box.half.z) * inset, box.yaw);
            points.push_back({c.x + corner.x, low, c.z + corner.z});
            points.push_back({c.x + corner.x, high, c.z + corner.z});
        }
    // The turret and the barrel's tip, which can stick out past the hull.
    if (tank.chassis) {
        points.push_back(tank.turretPivot());
        points.push_back(tank.muzzle());
    }
    return points;
}

bool hearsShot(const glm::vec3& listener, const glm::vec3& shot)
{
    return glm::distance(listener, shot) <= kShotHearingRange;
}

void Visibility::clear()
{
    m_viewers.clear();
    m_fired.clear();
}

void Visibility::update(const World& world, std::span<const SimEvent> events, float dt)
{
    // Shots reveal their shooter for a while.
    for (Timer& t : m_fired)
        t.left -= dt;
    std::erase_if(m_fired, [](const Timer& t) { return t.left <= 0.0f; });
    for (const SimEvent& e : events) {
        if (e.type != SimEvent::Type::ShotFired || e.a == 0)
            continue;
        auto it = std::lower_bound(m_fired.begin(), m_fired.end(), e.a,
                                   [](const Timer& t, std::uint32_t key) { return t.id < key; });
        if (it != m_fired.end() && it->id == e.a)
            it->left = kFireRevealTime;
        else
            m_fired.insert(it, {e.a, kFireRevealTime});
    }

    const std::vector<Tank>& tanks = world.tanks();
    auto enemies = [&](const Tank& a, const Tank& b) { return world.isEnemy(a.team, a.id, b.team, b.id); };

    // Pass 1: each tank's own line of sight, with the grace period. A dead
    // tank still looks out from its wreck (its player's camera stays there).
    // A target that dies stays seen until its grace runs out, so its death is
    // seen too.
    std::vector<Viewer> viewers;
    viewers.reserve(tanks.size());
    std::vector<std::vector<glm::vec3>> points(tanks.size());
    for (std::size_t i = 0; i < tanks.size(); ++i)
        if (tanks[i].alive)
            points[i] = sightPoints(tanks[i]);
    for (const Tank& v : tanks) {
        Viewer viewer;
        viewer.id = v.id;
        const Viewer* old = find(v.id);
        viewer.eyes[0] = v.turretPivot();
        viewer.eyes[1] = thirdPersonCamera(world, v).position;
        const auto& eyes = viewer.eyes;
        for (std::size_t i = 0; i < tanks.size(); ++i) {
            const Tank& t = tanks[i];
            if (t.id == v.id || !enemies(v, t))
                continue;
            bool inSight = false;
            if (t.alive && glm::distance(v.position, t.position) <= kSightRange)
                for (const glm::vec3& eye : eyes) {
                    // What blocked the last line: a tank behind a wall usually has every
                    // point behind that one wall, which is quicker to test than the map.
                    std::optional<CollisionShape> wall;
                    for (const glm::vec3& p : points[i]) {
                        if (wall)
                            if (const auto h = sweepSphereShape(eye, p, 0.0f, *wall); h && h->t < 0.98f)
                                continue;
                        CollisionShape blocker;
                        if (world.lineOfSight(eye, p, &blocker)) {
                            inSight = true;
                            break;
                        }
                        wall = blocker;
                    }
                    if (inSight)
                        break;
                }
            const float left = inSight ? kSightGrace : (old ? findTimer(old->sight, t.id) : 0.0f) - dt;
            if (left > 0.0f)
                viewer.sight.push_back({t.id, left});
        }
        std::sort(viewer.sight.begin(), viewer.sight.end(), [](const Timer& a, const Timer& b) { return a.id < b.id; });
        viewers.push_back(std::move(viewer));
    }

    // Jamming: is `t` hidden from `v`'s spotting and sensors? Yes if a jammer on
    // t's side (t itself or a teammate) that is v's enemy has t in its radius.
    auto hiddenByJam = [&](const Tank& t, const Tank& v) {
        for (const Tank& j : tanks) {
            if (!j.alive || !j.effectOn(AccessoryEffect::Jamming))
                continue;
            if ((j.id != t.id && enemies(j, t)) || !enemies(j, v))
                continue;
            if (glm::distance(j.position, t.position) <= j.active->radius)
                return true;
        }
        return false;
    };

    // Pass 2: radar contacts and what each viewer knows in full.
    const bool freeForAll = world.rules().teams <= 1;
    for (std::size_t vi = 0; vi < tanks.size(); ++vi) {
        const Tank& v = tanks[vi];
        Viewer& viewer = viewers[vi];
        viewer.known.push_back(v.id);
        const bool sensors = v.alive && v.effectOn(AccessoryEffect::Sensors);
        for (const Tank& t : tanks) {
            if (t.id == v.id)
                continue;
            if (!enemies(v, t)) {
                viewer.known.push_back(t.id);
                if (t.alive)
                    viewer.contacts.push_back({t.id, kContactTeammate});
                continue;
            }
            const bool seen = findTimer(viewer.sight, t.id) > 0.0f;
            if (seen)
                viewer.known.push_back(t.id);
            if (!t.alive)
                continue;
            std::uint8_t flags = 0;
            if (seen)
                flags |= kContactSeen;
            if (world.carriedFlag(t.id))
                flags |= kContactCarrier;
            if (!v.jammed) {
                const bool hidden = hiddenByJam(t, v);
                if (!hidden) {
                    for (std::size_t mi = 0; mi < tanks.size(); ++mi) {
                        const Tank& m = tanks[mi];
                        if (m.id != v.id && m.alive && !enemies(v, m) && findTimer(viewers[mi].sight, t.id) > 0.0f) {
                            flags |= kContactSpotted;
                            break;
                        }
                    }
                    if (sensors && glm::distance(v.position, t.position) <= v.active->radius)
                        flags |= kContactSensed;
                }
                if (t.markedTimer > 0.0f && (freeForAll ? t.markedBy == v.id : t.markedByTeam == v.team))
                    flags |= kContactMarked;
                if (revealed(t.id))
                    flags |= kContactFired;
            }
            if (flags)
                viewer.contacts.push_back({t.id, flags});
        }
        std::sort(viewer.known.begin(), viewer.known.end());
        std::sort(viewer.contacts.begin(), viewer.contacts.end(),
                  [](const RadarContact& a, const RadarContact& b) { return a.id < b.id; });
    }
    m_viewers = std::move(viewers);
}

const Visibility::Viewer* Visibility::find(std::uint32_t id) const
{
    for (const Viewer& v : m_viewers)
        if (v.id == id)
            return &v;
    return nullptr;
}

bool Visibility::visible(std::uint32_t viewer, std::uint32_t target) const
{
    const Viewer* v = find(viewer);
    return v && std::binary_search(v->known.begin(), v->known.end(), target);
}

std::uint8_t Visibility::contact(std::uint32_t viewer, std::uint32_t target) const
{
    const Viewer* v = find(viewer);
    if (!v)
        return 0;
    const auto it = std::lower_bound(v->contacts.begin(), v->contacts.end(), target,
                                     [](const RadarContact& c, std::uint32_t key) { return c.id < key; });
    return it != v->contacts.end() && it->id == target ? it->flags : 0;
}

std::span<const RadarContact> Visibility::radar(std::uint32_t viewer) const
{
    const Viewer* v = find(viewer);
    return v ? std::span<const RadarContact>(v->contacts) : std::span<const RadarContact>();
}

bool Visibility::seesPoint(const World& world, std::uint32_t viewer, const glm::vec3& point) const
{
    const Viewer* v = find(viewer);
    if (!v || glm::distance(v->eyes[0], point) > kSightRange)
        return false;
    for (const glm::vec3& eye : v->eyes)
        if (world.lineOfSight(eye, point))
            return true;
    return false;
}

bool Visibility::revealed(std::uint32_t tank) const
{
    return findTimer(m_fired, tank) > 0.0f;
}

} // namespace tg::sim
