#include "game/Snapshot.h"

#include "net/Messages.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace tg::game {

namespace {

// Tank field bits.
enum : std::uint32_t {
    kTankIdentity = 1u << 0, // team, name, loadout
    kTankPosition = 1u << 1,
    kTankVelocity = 1u << 2,
    kTankHullYaw = 1u << 3,
    kTankAim = 1u << 4,
    kTankFlags = 1u << 5, // grounded, alive, activeOn, activeHeld, shieldUp, jammed, hidden
    kTankHitPoints = 1u << 6,
    kTankCharge = 1u << 7,
    kTankCooldown = 1u << 8,
    kTankRespawn = 1u << 9,
    kTankAmmo = 1u << 10,
    kTankActiveCooldown = 1u << 11,
    kTankMark = 1u << 12,
    kTankScore = 1u << 13, // score, kills, deaths, captures
    kTankAll = (1u << 14) - 1,
};

// Projectile field bits.
enum : std::uint32_t {
    kProjIdentity = 1u << 0, // owner, team, weapon, homing target
    kProjPosition = 1u << 1,
    kProjVelocity = 1u << 2,
    kProjTimeLeft = 1u << 3,
    kProjAll = (1u << 4) - 1,
};

// Drone field bits.
enum : std::uint32_t {
    kDroneIdentity = 1u << 0, // owner, team, accessory
    kDronePosition = 1u << 1,
    kDroneAim = 1u << 2,
    kDroneHitPoints = 1u << 3,
    kDroneTimeLeft = 1u << 4,
    kDroneAll = (1u << 5) - 1,
};

// Pickup field bits.
enum : std::uint32_t {
    kPickupIdentity = 1u << 0, // type
    kPickupPosition = 1u << 1,
    kPickupAll = (1u << 2) - 1,
};

// Compact encoding, used for the snapshots a server sends its clients:
// positions, velocities, angles and projectile lifetimes of everything except
// the client's own tank and projectiles go as fixed-point deltas from the
// baseline (or from a default-constructed entity when there is none). The
// scales are powers of two, so a decoded value lies exactly on the grid and
// server and client quantize the baseline the same way. Entities sent with
// the "exact" bit carry full floats: client prediction needs those bit-exact.
enum : std::uint32_t {
    kTankExact = 1u << 14,
    kProjExact = 1u << 4,
};
constexpr float kPositionScale = 256.0f; // 4 mm
constexpr float kVelocityScale = 256.0f; // 4 mm/s
constexpr float kAngleScale = 4096.0f;   // 0.25 mrad
constexpr float kTimeScale = 512.0f;     // 2 ms

constexpr std::size_t kMaxEntities = 4096;
constexpr std::size_t kMaxIdLength = 32;
constexpr std::size_t kMaxNameLength = 32;
constexpr std::uint8_t kMaxRankTier = 5; // Diamond
constexpr std::size_t kMaxFlags = 8;

// Bitwise comparison: a field is "unchanged" only if it is exactly equal.
bool same(float a, float b)
{
    return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b);
}

bool same(const glm::vec3& a, const glm::vec3& b)
{
    return same(a.x, b.x) && same(a.y, b.y) && same(a.z, b.z);
}

void writeVec3(BinaryWriter& out, const glm::vec3& v)
{
    out.writeF32(v.x);
    out.writeF32(v.y);
    out.writeF32(v.z);
}

glm::vec3 readVec3(BinaryReader& in)
{
    glm::vec3 v;
    v.x = in.readF32();
    v.y = in.readF32();
    v.z = in.readF32();
    return v;
}

std::int64_t quantize(float v, float scale)
{
    constexpr double kLimit = 1 << 23; // grid values stay exact in a float
    if (!std::isfinite(v))
        return 0;
    return std::llround(std::clamp(static_cast<double>(v) * scale, -kLimit, kLimit));
}

bool sameQ(float a, float b, float scale)
{
    return quantize(a, scale) == quantize(b, scale);
}

bool sameQ(const glm::vec3& a, const glm::vec3& b, float scale)
{
    return sameQ(a.x, b.x, scale) && sameQ(a.y, b.y, scale) && sameQ(a.z, b.z, scale);
}

void writeQ(BinaryWriter& out, float v, float base, float scale)
{
    out.writeVarI64(quantize(v, scale) - quantize(base, scale));
}

float readQ(BinaryReader& in, float current, float scale)
{
    return static_cast<float>(quantize(current, scale) + in.readVarI64()) / scale;
}

void writeQ(BinaryWriter& out, const glm::vec3& v, const glm::vec3& base, float scale)
{
    writeQ(out, v.x, base.x, scale);
    writeQ(out, v.y, base.y, scale);
    writeQ(out, v.z, base.z, scale);
}

glm::vec3 readQ(BinaryReader& in, const glm::vec3& current, float scale)
{
    glm::vec3 v;
    v.x = readQ(in, current.x, scale);
    v.y = readQ(in, current.y, scale);
    v.z = readQ(in, current.z, scale);
    return v;
}

std::uint8_t tankFlags(const sim::Tank& t)
{
    return static_cast<std::uint8_t>((t.grounded ? 1 : 0) | (t.alive ? 2 : 0) | (t.activeOn ? 4 : 0) |
                                     (t.activeHeld ? 8 : 0) | (t.shieldUp ? 16 : 0) | (t.jammed ? 32 : 0) |
                                     (t.hidden ? 64 : 0));
}

std::uint32_t tankDiff(const sim::Tank& t, const sim::Tank* b)
{
    if (!b)
        return kTankAll;
    std::uint32_t m = 0;
    if (t.team != b->team || t.name != b->name || t.rankTier != b->rankTier || !(t.loadout == b->loadout))
        m |= kTankIdentity;
    if (t.score != b->score || t.kills != b->kills || t.deaths != b->deaths || t.captures != b->captures)
        m |= kTankScore;
    if (!same(t.position, b->position))
        m |= kTankPosition;
    if (!same(t.velocity, b->velocity))
        m |= kTankVelocity;
    if (!same(t.hullYaw, b->hullYaw))
        m |= kTankHullYaw;
    if (!same(t.aimYaw, b->aimYaw) || !same(t.aimPitch, b->aimPitch))
        m |= kTankAim;
    if (tankFlags(t) != tankFlags(*b))
        m |= kTankFlags;
    if (!same(t.hitPoints, b->hitPoints))
        m |= kTankHitPoints;
    if (!same(t.charge, b->charge))
        m |= kTankCharge;
    if (!same(t.cooldown[0], b->cooldown[0]) || !same(t.cooldown[1], b->cooldown[1]))
        m |= kTankCooldown;
    if (!same(t.respawnTimer, b->respawnTimer))
        m |= kTankRespawn;
    if (t.ammo != b->ammo)
        m |= kTankAmmo;
    if (!same(t.activeCooldown, b->activeCooldown))
        m |= kTankActiveCooldown;
    if (!same(t.markedTimer, b->markedTimer) || t.markedByTeam != b->markedByTeam || t.markedBy != b->markedBy)
        m |= kTankMark;
    return m;
}

// tankDiff for a compactly sent tank: changes below the grid are no change.
std::uint32_t compactTankDiff(const sim::Tank& t, const sim::Tank* b)
{
    std::uint32_t m = tankDiff(t, b);
    if (!b)
        return m;
    if (sameQ(t.position, b->position, kPositionScale))
        m &= ~kTankPosition;
    if (sameQ(t.velocity, b->velocity, kVelocityScale))
        m &= ~kTankVelocity;
    if (sameQ(t.hullYaw, b->hullYaw, kAngleScale))
        m &= ~kTankHullYaw;
    if (sameQ(t.aimYaw, b->aimYaw, kAngleScale) && sameQ(t.aimPitch, b->aimPitch, kAngleScale))
        m &= ~kTankAim;
    return m;
}

void writeTank(BinaryWriter& out, const sim::Tank& t, std::uint32_t m, const sim::Tank* base)
{
    static const sim::Tank kFresh{};
    const sim::Tank& b = base ? *base : kFresh;
    const bool exact = (m & kTankExact) != 0;

    out.writeVarU64(t.id);
    out.writeVarU64(m);
    if (m & kTankIdentity) {
        out.writeVarI64(t.team);
        out.writeString(t.name.substr(0, kMaxNameLength));
        out.writeU8(t.rankTier);
        out.writeString(t.loadout.chassis);
        out.writeString(t.loadout.main);
        out.writeString(t.loadout.alt);
        out.writeVarU64(t.loadout.passives.size());
        for (const std::string& p : t.loadout.passives)
            out.writeString(p);
        out.writeString(t.loadout.active);
    }
    if (exact) {
        if (m & kTankPosition)
            writeVec3(out, t.position);
        if (m & kTankVelocity)
            writeVec3(out, t.velocity);
        if (m & kTankHullYaw)
            out.writeF32(t.hullYaw);
        if (m & kTankAim) {
            out.writeF32(t.aimYaw);
            out.writeF32(t.aimPitch);
        }
    } else {
        if (m & kTankPosition)
            writeQ(out, t.position, b.position, kPositionScale);
        if (m & kTankVelocity)
            writeQ(out, t.velocity, b.velocity, kVelocityScale);
        if (m & kTankHullYaw)
            writeQ(out, t.hullYaw, b.hullYaw, kAngleScale);
        if (m & kTankAim) {
            writeQ(out, t.aimYaw, b.aimYaw, kAngleScale);
            writeQ(out, t.aimPitch, b.aimPitch, kAngleScale);
        }
    }
    if (m & kTankFlags)
        out.writeU8(tankFlags(t));
    if (m & kTankHitPoints)
        out.writeF32(t.hitPoints);
    if (m & kTankCharge)
        out.writeF32(t.charge);
    if (m & kTankCooldown) {
        out.writeF32(t.cooldown[0]);
        out.writeF32(t.cooldown[1]);
    }
    if (m & kTankRespawn)
        out.writeF32(t.respawnTimer);
    if (m & kTankAmmo) {
        out.writeVarI64(t.ammo[0]);
        out.writeVarI64(t.ammo[1]);
    }
    if (m & kTankActiveCooldown)
        out.writeF32(t.activeCooldown);
    if (m & kTankMark) {
        out.writeF32(t.markedTimer);
        out.writeVarI64(t.markedByTeam);
        out.writeVarU64(t.markedBy);
    }
    if (m & kTankScore) {
        out.writeVarI64(t.score);
        out.writeVarI64(t.kills);
        out.writeVarI64(t.deaths);
        out.writeVarI64(t.captures);
    }
}

bool readTank(BinaryReader& in, sim::Tank& t, std::uint32_t m, const sim::Defs& defs)
{
    if (m & kTankIdentity) {
        t.team = static_cast<int>(in.readVarI64());
        t.name = in.readString(kMaxNameLength);
        t.rankTier = std::min<std::uint8_t>(in.readU8(), kMaxRankTier);
        sim::Loadout l;
        l.chassis = in.readString(kMaxIdLength);
        l.main = in.readString(kMaxIdLength);
        l.alt = in.readString(kMaxIdLength);
        const std::uint64_t passives = in.readVarU64();
        if (!in.ok() || passives > 8)
            return false;
        for (std::uint64_t i = 0; i < passives; ++i)
            l.passives.push_back(in.readString(kMaxIdLength));
        l.active = in.readString(kMaxIdLength);
        if (!in.ok() || !sim::applyLoadout(defs, l, t))
            return false;
    }
    if (m & kTankExact) {
        if (m & kTankPosition)
            t.position = readVec3(in);
        if (m & kTankVelocity)
            t.velocity = readVec3(in);
        if (m & kTankHullYaw)
            t.hullYaw = in.readF32();
        if (m & kTankAim) {
            t.aimYaw = in.readF32();
            t.aimPitch = in.readF32();
        }
    } else {
        if (m & kTankPosition)
            t.position = readQ(in, t.position, kPositionScale);
        if (m & kTankVelocity)
            t.velocity = readQ(in, t.velocity, kVelocityScale);
        if (m & kTankHullYaw)
            t.hullYaw = readQ(in, t.hullYaw, kAngleScale);
        if (m & kTankAim) {
            t.aimYaw = readQ(in, t.aimYaw, kAngleScale);
            t.aimPitch = readQ(in, t.aimPitch, kAngleScale);
        }
    }
    if (m & kTankFlags) {
        const std::uint8_t flags = in.readU8();
        t.grounded = (flags & 1) != 0;
        t.alive = (flags & 2) != 0;
        t.activeOn = (flags & 4) != 0;
        t.activeHeld = (flags & 8) != 0;
        t.shieldUp = (flags & 16) != 0;
        t.jammed = (flags & 32) != 0;
        t.hidden = (flags & 64) != 0;
    }
    if (m & kTankHitPoints)
        t.hitPoints = in.readF32();
    if (m & kTankCharge)
        t.charge = in.readF32();
    if (m & kTankCooldown) {
        t.cooldown[0] = in.readF32();
        t.cooldown[1] = in.readF32();
    }
    if (m & kTankRespawn)
        t.respawnTimer = in.readF32();
    if (m & kTankAmmo) {
        t.ammo[0] = static_cast<int>(in.readVarI64());
        t.ammo[1] = static_cast<int>(in.readVarI64());
    }
    if (m & kTankActiveCooldown)
        t.activeCooldown = in.readF32();
    if (m & kTankMark) {
        t.markedTimer = in.readF32();
        t.markedByTeam = static_cast<int>(in.readVarI64());
        t.markedBy = static_cast<std::uint32_t>(in.readVarU64());
    }
    if (m & kTankScore) {
        t.score = static_cast<int>(in.readVarI64());
        t.kills = static_cast<int>(in.readVarI64());
        t.deaths = static_cast<int>(in.readVarI64());
        t.captures = static_cast<int>(in.readVarI64());
    }
    return in.ok() && t.chassis && t.weapons[0];
}

std::uint32_t projectileDiff(const sim::Projectile& p, const sim::Projectile* b)
{
    if (!b)
        return kProjAll;
    std::uint32_t m = 0;
    if (p.owner != b->owner || p.team != b->team || p.weapon != b->weapon || p.homingTarget != b->homingTarget)
        m |= kProjIdentity;
    if (!same(p.position, b->position))
        m |= kProjPosition;
    if (!same(p.velocity, b->velocity))
        m |= kProjVelocity;
    if (!same(p.timeLeft, b->timeLeft))
        m |= kProjTimeLeft;
    return m;
}

std::uint32_t compactProjectileDiff(const sim::Projectile& p, const sim::Projectile* b)
{
    std::uint32_t m = projectileDiff(p, b);
    if (!b)
        return m;
    if (sameQ(p.position, b->position, kPositionScale))
        m &= ~kProjPosition;
    if (sameQ(p.velocity, b->velocity, kVelocityScale))
        m &= ~kProjVelocity;
    if (sameQ(p.timeLeft, b->timeLeft, kTimeScale))
        m &= ~kProjTimeLeft;
    return m;
}

void writeProjectile(BinaryWriter& out, const sim::Projectile& p, std::uint32_t m, const sim::Projectile* base)
{
    static const sim::Projectile kFresh{};
    const sim::Projectile& b = base ? *base : kFresh;
    out.writeVarU64(p.id);
    out.writeVarU64(m);
    if (m & kProjIdentity) {
        out.writeVarU64(p.owner);
        out.writeVarI64(p.team);
        out.writeVarU64(p.weapon ? p.weapon->index : sim::SimEvent::kNoWeapon);
        out.writeVarU64(p.homingTarget);
    }
    if (m & kProjExact) {
        if (m & kProjPosition)
            writeVec3(out, p.position);
        if (m & kProjVelocity)
            writeVec3(out, p.velocity);
        if (m & kProjTimeLeft)
            out.writeF32(p.timeLeft);
    } else {
        if (m & kProjPosition)
            writeQ(out, p.position, b.position, kPositionScale);
        if (m & kProjVelocity)
            writeQ(out, p.velocity, b.velocity, kVelocityScale);
        if (m & kProjTimeLeft)
            writeQ(out, p.timeLeft, b.timeLeft, kTimeScale);
    }
}

bool readProjectile(BinaryReader& in, sim::Projectile& p, std::uint32_t m, const sim::Defs& defs)
{
    if (m & kProjIdentity) {
        p.owner = static_cast<std::uint32_t>(in.readVarU64());
        p.team = static_cast<int>(in.readVarI64());
        p.weapon = defs.weaponByIndex(static_cast<std::size_t>(in.readVarU64()));
        p.homingTarget = static_cast<std::uint32_t>(in.readVarU64());
        if (!p.weapon)
            return false;
        p.radius = p.weapon->radius;
    }
    if (m & kProjExact) {
        if (m & kProjPosition)
            p.position = readVec3(in);
        if (m & kProjVelocity)
            p.velocity = readVec3(in);
        if (m & kProjTimeLeft)
            p.timeLeft = in.readF32();
    } else {
        if (m & kProjPosition)
            p.position = readQ(in, p.position, kPositionScale);
        if (m & kProjVelocity)
            p.velocity = readQ(in, p.velocity, kVelocityScale);
        if (m & kProjTimeLeft)
            p.timeLeft = readQ(in, p.timeLeft, kTimeScale);
    }
    return in.ok() && p.weapon;
}

std::uint32_t droneDiff(const sim::Drone& d, const sim::Drone* b)
{
    if (!b)
        return kDroneAll;
    std::uint32_t m = 0;
    if (d.owner != b->owner || d.team != b->team || d.def != b->def)
        m |= kDroneIdentity;
    if (!same(d.position, b->position))
        m |= kDronePosition;
    if (!same(d.aimYaw, b->aimYaw))
        m |= kDroneAim;
    if (!same(d.hitPoints, b->hitPoints))
        m |= kDroneHitPoints;
    if (!same(d.timeLeft, b->timeLeft))
        m |= kDroneTimeLeft;
    return m;
}

void writeDrone(BinaryWriter& out, const sim::Drone& d, std::uint32_t m, const sim::Drone*)
{
    out.writeVarU64(d.id);
    out.writeVarU64(m);
    if (m & kDroneIdentity) {
        out.writeVarU64(d.owner);
        out.writeVarI64(d.team);
        out.writeString(d.def ? d.def->id : std::string());
    }
    if (m & kDronePosition)
        writeVec3(out, d.position);
    if (m & kDroneAim)
        out.writeF32(d.aimYaw);
    if (m & kDroneHitPoints)
        out.writeF32(d.hitPoints);
    if (m & kDroneTimeLeft)
        out.writeF32(d.timeLeft);
}

bool readDrone(BinaryReader& in, sim::Drone& d, std::uint32_t m, const sim::Defs& defs)
{
    if (m & kDroneIdentity) {
        d.owner = static_cast<std::uint32_t>(in.readVarU64());
        d.team = static_cast<int>(in.readVarI64());
        d.def = defs.findAccessory(in.readString(kMaxIdLength));
        if (!d.def)
            return false;
        d.weapon = defs.findWeapon(d.def->weapon);
    }
    if (m & kDronePosition)
        d.position = readVec3(in);
    if (m & kDroneAim)
        d.aimYaw = in.readF32();
    if (m & kDroneHitPoints)
        d.hitPoints = in.readF32();
    if (m & kDroneTimeLeft)
        d.timeLeft = in.readF32();
    return in.ok() && d.def;
}

std::uint32_t pickupDiff(const sim::Pickup& p, const sim::Pickup* b)
{
    if (!b)
        return kPickupAll;
    std::uint32_t m = 0;
    if (p.type != b->type)
        m |= kPickupIdentity;
    if (!same(p.position, b->position))
        m |= kPickupPosition;
    return m;
}

void writePickup(BinaryWriter& out, const sim::Pickup& p, std::uint32_t m, const sim::Pickup*)
{
    out.writeVarU64(p.id);
    out.writeVarU64(m);
    if (m & kPickupIdentity)
        out.writeU8(static_cast<std::uint8_t>(p.type));
    if (m & kPickupPosition)
        writeVec3(out, p.position);
}

bool readPickup(BinaryReader& in, sim::Pickup& p, std::uint32_t m)
{
    if (m & kPickupIdentity) {
        const std::uint8_t type = in.readU8();
        if (type > static_cast<std::uint8_t>(sim::PickupType::Ammo))
            return false;
        p.type = static_cast<sim::PickupType>(type);
    }
    if (m & kPickupPosition)
        p.position = readVec3(in);
    return in.ok();
}

// Generic "changed + removed" list encoding for id-sorted entity vectors.
template <class T, class DiffFn, class WriteFn>
void writeEntityList(BinaryWriter& out, const std::vector<T>& current, const std::vector<T>* baseline, DiffFn diff,
                     WriteFn write)
{
    auto findBase = [&](std::uint32_t id) -> const T* {
        if (!baseline)
            return nullptr;
        const auto it = std::lower_bound(baseline->begin(), baseline->end(), id,
                                         [](const T& e, std::uint32_t v) { return e.id < v; });
        return it != baseline->end() && it->id == id ? &*it : nullptr;
    };

    BinaryWriter body;
    std::size_t changed = 0;
    for (const T& e : current) {
        const T* base = findBase(e.id);
        const std::uint32_t m = diff(e, base);
        if (m != 0) {
            write(body, e, m, base);
            ++changed;
        }
    }
    out.writeVarU64(changed);
    out.writeBytes(body.data());

    std::vector<std::uint32_t> removed;
    if (baseline) {
        for (const T& b : *baseline) {
            const bool stillThere = std::binary_search(current.begin(), current.end(), b,
                                                       [](const T& x, const T& y) { return x.id < y.id; });
            if (!stillThere)
                removed.push_back(b.id);
        }
    }
    out.writeVarU64(removed.size());
    for (std::uint32_t id : removed)
        out.writeVarU64(id);
}

template <class T, class ReadFn>
bool readEntityList(BinaryReader& in, std::vector<T>& out, const std::vector<T>* baseline, ReadFn read)
{
    out = baseline ? *baseline : std::vector<T>{};
    const std::uint64_t changed = in.readVarU64();
    if (!in.ok() || changed > kMaxEntities)
        return false;
    for (std::uint64_t i = 0; i < changed; ++i) {
        const auto id = static_cast<std::uint32_t>(in.readVarU64());
        const auto mask = static_cast<std::uint32_t>(in.readVarU64());
        if (!in.ok())
            return false;
        auto it = std::lower_bound(out.begin(), out.end(), id, [](const T& e, std::uint32_t v) { return e.id < v; });
        if (it == out.end() || it->id != id) {
            T fresh{};
            fresh.id = id;
            it = out.insert(it, fresh);
        }
        if (!read(in, *it, mask))
            return false;
    }
    const std::uint64_t removed = in.readVarU64();
    if (!in.ok() || removed > kMaxEntities)
        return false;
    for (std::uint64_t i = 0; i < removed; ++i) {
        const auto id = static_cast<std::uint32_t>(in.readVarU64());
        std::erase_if(out, [&](const T& e) { return e.id == id; });
    }
    return in.ok();
}

void writeEvents(BinaryWriter& out, const std::vector<sim::SimEvent>& events)
{
    out.writeVarU64(events.size());
    for (const sim::SimEvent& e : events) {
        out.writeU8(static_cast<std::uint8_t>(e.type));
        out.writeVarU64(e.a);
        out.writeVarU64(e.b);
        out.writeVarU64(e.index);
        out.writeF32(e.amount);
        writeVec3(out, e.position);
        out.writeU16(e.weapon);
        if (e.type == sim::SimEvent::Type::Beam)
            writeVec3(out, e.end);
    }
}

bool readEvents(BinaryReader& in, std::vector<sim::SimEvent>& events)
{
    const std::uint64_t count = in.readVarU64();
    if (!in.ok() || count > kMaxEntities)
        return false;
    events.resize(static_cast<std::size_t>(count));
    for (sim::SimEvent& e : events) {
        const std::uint8_t type = in.readU8();
        if (type > static_cast<std::uint8_t>(sim::SimEvent::Type::Last))
            return false;
        e.type = static_cast<sim::SimEvent::Type>(type);
        e.a = static_cast<std::uint32_t>(in.readVarU64());
        e.b = static_cast<std::uint32_t>(in.readVarU64());
        e.index = static_cast<std::size_t>(in.readVarU64());
        e.amount = in.readF32();
        e.position = readVec3(in);
        e.weapon = in.readU16();
        if (e.type == sim::SimEvent::Type::Beam)
            e.end = readVec3(in);
    }
    return in.ok();
}

// Match state and flags are tiny but would change every tick (timers), so the
// timers travel in whole seconds and the block is only sent when it differs
// from the baseline.
sim::MatchState quantized(sim::MatchState m)
{
    m.elapsed = std::floor(m.elapsed);
    m.intermissionLeft = std::ceil(m.intermissionLeft);
    return m;
}

std::vector<sim::Flag> quantized(std::vector<sim::Flag> flags)
{
    for (sim::Flag& f : flags)
        f.returnTimer = std::ceil(f.returnTimer);
    return flags;
}

enum : std::uint8_t { kMatchChanged = 1, kFlagsChanged = 2 };

void writeMatch(BinaryWriter& out, const WorldSnapshot& s, const WorldSnapshot* baseline)
{
    const sim::MatchState m = quantized(s.match);
    const std::vector<sim::Flag> flags = quantized(s.flags);
    std::uint8_t mask = 0;
    if (!baseline || !(quantized(baseline->match) == m))
        mask |= kMatchChanged;
    if (!baseline || !(quantized(baseline->flags) == flags))
        mask |= kFlagsChanged;
    out.writeU8(mask);
    if (mask & kMatchChanged) {
        out.writeU8(static_cast<std::uint8_t>(m.phase));
        out.writeVarU64(static_cast<std::uint64_t>(m.elapsed));
        out.writeVarU64(static_cast<std::uint64_t>(std::max(0.0f, m.intermissionLeft)));
        for (int score : m.teamScores)
            out.writeVarI64(score);
        out.writeVarI64(m.winnerTeam);
        out.writeVarU64(m.winnerTank);
        out.writeVarU64(m.number);
    }
    if (mask & kFlagsChanged) {
        out.writeVarU64(flags.size());
        for (const sim::Flag& f : flags) {
            out.writeU8(static_cast<std::uint8_t>(f.team));
            writeVec3(out, f.home);
            writeVec3(out, f.position);
            out.writeU8(static_cast<std::uint8_t>(f.state));
            out.writeVarU64(f.carrier);
            out.writeVarU64(static_cast<std::uint64_t>(std::max(0.0f, f.returnTimer)));
        }
    }
}

bool readMatch(BinaryReader& in, WorldSnapshot& s, const WorldSnapshot* baseline)
{
    if (baseline) {
        s.match = baseline->match;
        s.flags = baseline->flags;
    }
    const std::uint8_t mask = in.readU8();
    if (mask & kMatchChanged) {
        sim::MatchState& m = s.match;
        const std::uint8_t phase = in.readU8();
        if (phase > static_cast<std::uint8_t>(sim::MatchPhase::Intermission))
            return false;
        m.phase = static_cast<sim::MatchPhase>(phase);
        m.elapsed = static_cast<float>(in.readVarU64());
        m.intermissionLeft = static_cast<float>(in.readVarU64());
        for (int& score : m.teamScores)
            score = static_cast<int>(in.readVarI64());
        m.winnerTeam = static_cast<int>(in.readVarI64());
        m.winnerTank = static_cast<std::uint32_t>(in.readVarU64());
        m.number = static_cast<std::uint32_t>(in.readVarU64());
    }
    if (mask & kFlagsChanged) {
        const std::uint64_t count = in.readVarU64();
        if (!in.ok() || count > kMaxFlags)
            return false;
        s.flags.resize(static_cast<std::size_t>(count));
        for (sim::Flag& f : s.flags) {
            f.team = in.readU8();
            f.home = readVec3(in);
            f.position = readVec3(in);
            const std::uint8_t state = in.readU8();
            if (state > static_cast<std::uint8_t>(sim::Flag::State::Dropped) || f.team >= sim::kMaxTeams)
                return false;
            f.state = static_cast<sim::Flag::State>(state);
            f.carrier = static_cast<std::uint32_t>(in.readVarU64());
            f.returnTimer = static_cast<float>(in.readVarU64());
        }
    }
    return in.ok();
}

} // namespace

const sim::Tank* WorldSnapshot::findTank(std::uint32_t id) const
{
    for (const sim::Tank& t : tanks)
        if (t.id == id)
            return &t;
    return nullptr;
}

const sim::Projectile* WorldSnapshot::findProjectile(std::uint32_t id) const
{
    for (const sim::Projectile& p : projectiles)
        if (p.id == id)
            return &p;
    return nullptr;
}

WorldSnapshot captureSnapshot(const sim::World& world, std::vector<sim::SimEvent> events)
{
    WorldSnapshot s;
    s.tick = static_cast<std::uint32_t>(world.tickCount());
    s.tanks = world.tanks();
    std::sort(s.tanks.begin(), s.tanks.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    s.projectiles = world.projectiles();
    std::sort(s.projectiles.begin(), s.projectiles.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    s.drones = world.drones();
    std::sort(s.drones.begin(), s.drones.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    s.pickups = world.pickups();
    std::sort(s.pickups.begin(), s.pickups.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    for (const sim::Target& t : world.targets())
        s.targets.push_back({t.alive, t.hitPoints});
    for (const sim::Mover& m : world.movers())
        s.movers.push_back(m.state);
    s.match = world.match();
    s.flags = world.flags();
    s.events = std::move(events);
    return s;
}

std::vector<std::uint8_t> encodeSnapshot(const SnapshotHeader& header, const WorldSnapshot& snapshot,
                                         const WorldSnapshot* baseline)
{
    BinaryWriter out;
    out.writeU8(static_cast<std::uint8_t>(net::MessageType::Snapshot));
    out.writeU32(header.tick);
    out.writeU32(baseline ? header.baselineTick : 0);
    out.writeU32(header.ackInputSeq);

    // Compact snapshots send exact values only for the client's own tank and projectiles.
    const auto exactFor = [&](std::uint32_t tankId) { return !header.compact || (tankId != 0 && tankId == header.exactTank); };
    const auto tankFields = [&](const sim::Tank& t, const sim::Tank* b) -> std::uint32_t {
        const bool exact = exactFor(t.id);
        const std::uint32_t m = exact ? tankDiff(t, b) : compactTankDiff(t, b);
        return m != 0 && exact ? m | kTankExact : m;
    };
    const auto projectileFields = [&](const sim::Projectile& p, const sim::Projectile* b) -> std::uint32_t {
        const bool exact = exactFor(p.owner);
        const std::uint32_t m = exact ? projectileDiff(p, b) : compactProjectileDiff(p, b);
        return m != 0 && exact ? m | kProjExact : m;
    };
    writeEntityList(out, snapshot.tanks, baseline ? &baseline->tanks : nullptr, tankFields, writeTank);
    writeEntityList(out, snapshot.projectiles, baseline ? &baseline->projectiles : nullptr, projectileFields,
                    writeProjectile);
    writeEntityList(out, snapshot.drones, baseline ? &baseline->drones : nullptr, droneDiff, writeDrone);
    writeEntityList(out, snapshot.pickups, baseline ? &baseline->pickups : nullptr, pickupDiff, writePickup);

    // Targets: (index, state) for every target that differs from the baseline.
    BinaryWriter targets;
    std::size_t changed = 0;
    for (std::size_t i = 0; i < snapshot.targets.size(); ++i) {
        const bool differs = !baseline || i >= baseline->targets.size() || !(baseline->targets[i] == snapshot.targets[i]);
        if (differs) {
            targets.writeVarU64(i);
            targets.writeBool(snapshot.targets[i].alive);
            targets.writeF32(snapshot.targets[i].hitPoints);
            ++changed;
        }
    }
    out.writeVarU64(snapshot.targets.size());
    out.writeVarU64(changed);
    out.writeBytes(targets.data());

    // Movers the same way.
    BinaryWriter movers;
    changed = 0;
    for (std::size_t i = 0; i < snapshot.movers.size(); ++i) {
        if (!baseline || i >= baseline->movers.size() || !(baseline->movers[i] == snapshot.movers[i])) {
            movers.writeVarU64(i);
            movers.writeU32(snapshot.movers[i].startTick);
            movers.writeBool(snapshot.movers[i].running);
            ++changed;
        }
    }
    out.writeVarU64(snapshot.movers.size());
    out.writeVarU64(changed);
    out.writeBytes(movers.data());

    writeMatch(out, snapshot, baseline);
    writeEvents(out, snapshot.events);
    return out.data();
}

std::optional<SnapshotHeader> peekSnapshotHeader(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (in.readU8() != static_cast<std::uint8_t>(net::MessageType::Snapshot))
        return std::nullopt;
    SnapshotHeader h;
    h.tick = in.readU32();
    h.baselineTick = in.readU32();
    h.ackInputSeq = in.readU32();
    if (!in.ok())
        return std::nullopt;
    return h;
}

std::optional<WorldSnapshot> decodeSnapshot(std::span<const std::uint8_t> packet, const WorldSnapshot* baseline,
                                            const sim::Defs& defs)
{
    BinaryReader in(packet);
    if (in.readU8() != static_cast<std::uint8_t>(net::MessageType::Snapshot))
        return std::nullopt;
    WorldSnapshot s;
    s.tick = in.readU32();
    const std::uint32_t baselineTick = in.readU32();
    in.readU32(); // ackInputSeq (see peekSnapshotHeader)
    if (!in.ok())
        return std::nullopt;
    if (baselineTick != 0 && (!baseline || baseline->tick != baselineTick))
        return std::nullopt;
    if (baselineTick == 0)
        baseline = nullptr;

    const bool tanksOk = readEntityList(in, s.tanks, baseline ? &baseline->tanks : nullptr,
                                        [&](BinaryReader& r, sim::Tank& t, std::uint32_t m) {
                                            return readTank(r, t, m, defs);
                                        });
    const bool projectilesOk =
        tanksOk && readEntityList(in, s.projectiles, baseline ? &baseline->projectiles : nullptr,
                                  [&](BinaryReader& r, sim::Projectile& p, std::uint32_t m) {
                                      return readProjectile(r, p, m, defs);
                                  });
    const bool dronesOk =
        projectilesOk && readEntityList(in, s.drones, baseline ? &baseline->drones : nullptr,
                                        [&](BinaryReader& r, sim::Drone& d, std::uint32_t m) {
                                            return readDrone(r, d, m, defs);
                                        });
    const bool pickupsOk = dronesOk && readEntityList(in, s.pickups, baseline ? &baseline->pickups : nullptr,
                                                      [](BinaryReader& r, sim::Pickup& p, std::uint32_t m) {
                                                          return readPickup(r, p, m);
                                                      });
    if (!pickupsOk)
        return std::nullopt;

    const std::uint64_t targetCount = in.readVarU64();
    const std::uint64_t changed = in.readVarU64();
    if (!in.ok() || targetCount > kMaxEntities || changed > targetCount)
        return std::nullopt;
    s.targets.assign(static_cast<std::size_t>(targetCount), TargetState{});
    if (baseline)
        std::copy_n(baseline->targets.begin(), std::min(baseline->targets.size(), s.targets.size()),
                    s.targets.begin());
    for (std::uint64_t i = 0; i < changed; ++i) {
        const std::uint64_t index = in.readVarU64();
        const bool alive = in.readBool();
        const float hp = in.readF32();
        if (!in.ok() || index >= targetCount)
            return std::nullopt;
        s.targets[static_cast<std::size_t>(index)] = {alive, hp};
    }

    const std::uint64_t moverCount = in.readVarU64();
    const std::uint64_t moversChanged = in.readVarU64();
    if (!in.ok() || moverCount > kMaxEntities || moversChanged > moverCount)
        return std::nullopt;
    s.movers.assign(static_cast<std::size_t>(moverCount), sim::MoverState{});
    if (baseline)
        std::copy_n(baseline->movers.begin(), std::min(baseline->movers.size(), s.movers.size()), s.movers.begin());
    for (std::uint64_t i = 0; i < moversChanged; ++i) {
        const std::uint64_t index = in.readVarU64();
        sim::MoverState state;
        state.startTick = in.readU32();
        state.running = in.readBool();
        if (!in.ok() || index >= moverCount)
            return std::nullopt;
        s.movers[static_cast<std::size_t>(index)] = state;
    }

    if (!readMatch(in, s, baseline) || !readEvents(in, s.events) || !in.atEnd())
        return std::nullopt;
    return s;
}

} // namespace tg::game
