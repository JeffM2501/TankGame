#include "game/Snapshot.h"

#include "net/Messages.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace tg::game
{

namespace
{

// Tank field bits.
enum : std::uint32_t
{
    TANK_IDENTITY = 1u << 0, // team, name, loadout
    TANK_POSITION = 1u << 1,
    TANK_VELOCITY = 1u << 2,
    TANK_HULL_YAW = 1u << 3,
    TANK_AIM = 1u << 4,
    TANK_FLAGS = 1u << 5, // grounded, alive, activeOn, activeHeld, shieldUp, jammed, hidden
    TANK_HIT_POINTS = 1u << 6,
    TANK_CHARGE = 1u << 7,
    TANK_COOLDOWN = 1u << 8,
    TANK_RESPAWN = 1u << 9,
    TANK_AMMO = 1u << 10,
    TANK_ACTIVE_COOLDOWN = 1u << 11,
    TANK_MARK = 1u << 12,
    TANK_SCORE = 1u << 13, // score, kills, deaths, captures
    TANK_ALL = (1u << 14) - 1,
};

// Projectile field bits.
enum : std::uint32_t
{
    PROJ_IDENTITY = 1u << 0, // owner, team, weapon, homing target
    PROJ_POSITION = 1u << 1,
    PROJ_VELOCITY = 1u << 2,
    PROJ_TIME_LEFT = 1u << 3,
    PROJ_ALL = (1u << 4) - 1,
};

// Drone field bits.
enum : std::uint32_t
{
    DRONE_IDENTITY = 1u << 0, // owner, team, accessory
    DRONE_POSITION = 1u << 1,
    DRONE_AIM = 1u << 2,
    DRONE_HIT_POINTS = 1u << 3,
    DRONE_TIME_LEFT = 1u << 4,
    DRONE_ALL = (1u << 5) - 1,
};

// Pickup field bits.
enum : std::uint32_t
{
    PICKUP_IDENTITY = 1u << 0, // type
    PICKUP_POSITION = 1u << 1,
    PICKUP_ALL = (1u << 2) - 1,
};

// Compact encoding, used for the snapshots a server sends its clients:
// positions, velocities, angles and projectile lifetimes of everything except
// the client's own tank and projectiles go as fixed-point deltas from the
// baseline (or from a default-constructed entity when there is none). The
// scales are powers of two, so a decoded value lies exactly on the grid and
// server and client quantize the baseline the same way. Entities sent with
// the "exact" bit carry full floats: client prediction needs those bit-exact.
enum : std::uint32_t
{
    TANK_EXACT = 1u << 14,
    PROJ_EXACT = 1u << 4,
};
constexpr float POSITION_SCALE = 256.0f; // 4 mm
constexpr float VELOCITY_SCALE = 256.0f; // 4 mm/s
constexpr float ANGLE_SCALE = 4096.0f;   // 0.25 mrad
constexpr float TIME_SCALE = 512.0f;     // 2 ms

constexpr std::size_t MAX_ENTITIES = 4096;
constexpr std::size_t MAX_ID_LENGTH = 32;
constexpr std::size_t MAX_NAME_LENGTH = 32;
constexpr std::uint8_t MAX_RANK_TIER = 5; // Diamond
constexpr std::size_t MAX_FLAGS = 8;

// Bitwise comparison: a field is "unchanged" only if it is exactly equal.
bool Same(float a, float b)
{
    return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b);
}

bool Same(const glm::vec3& a, const glm::vec3& b)
{
    return Same(a.x, b.x) && Same(a.y, b.y) && Same(a.z, b.z);
}

void WriteVec3(BinaryWriter& out, const glm::vec3& v)
{
    out.WriteF32(v.x);
    out.WriteF32(v.y);
    out.WriteF32(v.z);
}

glm::vec3 ReadVec3(BinaryReader& in)
{
    glm::vec3 v;
    v.x = in.ReadF32();
    v.y = in.ReadF32();
    v.z = in.ReadF32();
    return v;
}

constexpr std::int64_t GRID_LIMIT = 1 << 23; // grid values stay exact in a float

std::int64_t Quantize(float v, float scale)
{
    constexpr double LIMIT = GRID_LIMIT;
    if (!std::isfinite(v))
    {
        return 0;
    }
    return std::llround(std::clamp(static_cast<double>(v) * scale, -LIMIT, LIMIT));
}

bool SameQ(float a, float b, float scale)
{
    return Quantize(a, scale) == Quantize(b, scale);
}

bool SameQ(const glm::vec3& a, const glm::vec3& b, float scale)
{
    return SameQ(a.x, b.x, scale) && SameQ(a.y, b.y, scale) && SameQ(a.z, b.z, scale);
}

void WriteQ(BinaryWriter& out, float v, float base, float scale)
{
    out.WriteVarI64(Quantize(v, scale) - Quantize(base, scale));
}

float ReadQ(BinaryReader& in, float current, float scale)
{
    // No real step is longer than the grid; one from a bad server could overflow the sum.
    const std::int64_t step = std::clamp(in.ReadVarI64(), -2 * GRID_LIMIT, 2 * GRID_LIMIT);
    return static_cast<float>(std::clamp(Quantize(current, scale) + step, -GRID_LIMIT, GRID_LIMIT)) / scale;
}

void WriteQ(BinaryWriter& out, const glm::vec3& v, const glm::vec3& base, float scale)
{
    WriteQ(out, v.x, base.x, scale);
    WriteQ(out, v.y, base.y, scale);
    WriteQ(out, v.z, base.z, scale);
}

glm::vec3 ReadQ(BinaryReader& in, const glm::vec3& current, float scale)
{
    glm::vec3 v;
    v.x = ReadQ(in, current.x, scale);
    v.y = ReadQ(in, current.y, scale);
    v.z = ReadQ(in, current.z, scale);
    return v;
}

std::uint8_t TankFlags(const sim::Tank& t)
{
    return static_cast<std::uint8_t>((t.grounded ? 1 : 0) | (t.alive ? 2 : 0) | (t.activeOn ? 4 : 0) |
                                     (t.activeHeld ? 8 : 0) | (t.shieldUp ? 16 : 0) | (t.jammed ? 32 : 0) |
                                     (t.hidden ? 64 : 0) | (t.waiting ? 128 : 0));
}

std::uint32_t TankDiff(const sim::Tank& t, const sim::Tank* b)
{
    if (!b)
    {
        return TANK_ALL;
    }
    std::uint32_t m = 0;
    if (t.team != b->team || t.name != b->name || t.rankTier != b->rankTier || !(t.loadout == b->loadout))
    {
        m |= TANK_IDENTITY;
    }
    if (t.score != b->score || t.kills != b->kills || t.deaths != b->deaths || t.captures != b->captures)
    {
        m |= TANK_SCORE;
    }
    if (!Same(t.position, b->position))
    {
        m |= TANK_POSITION;
    }
    if (!Same(t.velocity, b->velocity))
    {
        m |= TANK_VELOCITY;
    }
    if (!Same(t.hullYaw, b->hullYaw))
    {
        m |= TANK_HULL_YAW;
    }
    if (!Same(t.aimYaw, b->aimYaw) || !Same(t.aimPitch, b->aimPitch))
    {
        m |= TANK_AIM;
    }
    if (TankFlags(t) != TankFlags(*b))
    {
        m |= TANK_FLAGS;
    }
    if (!Same(t.hitPoints, b->hitPoints))
    {
        m |= TANK_HIT_POINTS;
    }
    if (!Same(t.charge, b->charge))
    {
        m |= TANK_CHARGE;
    }
    if (!Same(t.cooldown[0], b->cooldown[0]) || !Same(t.cooldown[1], b->cooldown[1]))
    {
        m |= TANK_COOLDOWN;
    }
    if (!Same(t.respawnTimer, b->respawnTimer))
    {
        m |= TANK_RESPAWN;
    }
    if (t.ammo != b->ammo)
    {
        m |= TANK_AMMO;
    }
    if (!Same(t.activeCooldown, b->activeCooldown))
    {
        m |= TANK_ACTIVE_COOLDOWN;
    }
    if (!Same(t.markedTimer, b->markedTimer) || t.markedByTeam != b->markedByTeam || t.markedBy != b->markedBy)
    {
        m |= TANK_MARK;
    }
    return m;
}

// TankDiff for a compactly sent tank: changes below the grid are no change.
std::uint32_t CompactTankDiff(const sim::Tank& t, const sim::Tank* b)
{
    std::uint32_t m = TankDiff(t, b);
    if (!b)
    {
        return m;
    }
    if (SameQ(t.position, b->position, POSITION_SCALE))
    {
        m &= ~TANK_POSITION;
    }
    if (SameQ(t.velocity, b->velocity, VELOCITY_SCALE))
    {
        m &= ~TANK_VELOCITY;
    }
    if (SameQ(t.hullYaw, b->hullYaw, ANGLE_SCALE))
    {
        m &= ~TANK_HULL_YAW;
    }
    if (SameQ(t.aimYaw, b->aimYaw, ANGLE_SCALE) && SameQ(t.aimPitch, b->aimPitch, ANGLE_SCALE))
    {
        m &= ~TANK_AIM;
    }
    return m;
}

void WriteTank(BinaryWriter& out, const sim::Tank& t, std::uint32_t m, const sim::Tank* base)
{
    static const sim::Tank FRESH{};
    const sim::Tank& b = base ? *base : FRESH;
    const bool exact = (m & TANK_EXACT) != 0;

    out.WriteVarU64(t.id);
    out.WriteVarU64(m);
    if (m & TANK_IDENTITY)
    {
        out.WriteVarI64(t.team);
        out.WriteString(t.name.substr(0, MAX_NAME_LENGTH));
        out.WriteU8(t.rankTier);
        out.WriteString(t.loadout.chassis);
        out.WriteString(t.loadout.main);
        out.WriteString(t.loadout.alt);
        out.WriteVarU64(t.loadout.passives.size());
        for (const std::string& p : t.loadout.passives)
        {
            out.WriteString(p);
        }
        out.WriteString(t.loadout.active);
    }
    if (exact)
    {
        if (m & TANK_POSITION)
        {
            WriteVec3(out, t.position);
        }
        if (m & TANK_VELOCITY)
        {
            WriteVec3(out, t.velocity);
        }
        if (m & TANK_HULL_YAW)
        {
            out.WriteF32(t.hullYaw);
        }
        if (m & TANK_AIM)
        {
            out.WriteF32(t.aimYaw);
            out.WriteF32(t.aimPitch);
        }
    }
    else
    {
        if (m & TANK_POSITION)
        {
            WriteQ(out, t.position, b.position, POSITION_SCALE);
        }
        if (m & TANK_VELOCITY)
        {
            WriteQ(out, t.velocity, b.velocity, VELOCITY_SCALE);
        }
        if (m & TANK_HULL_YAW)
        {
            WriteQ(out, t.hullYaw, b.hullYaw, ANGLE_SCALE);
        }
        if (m & TANK_AIM)
        {
            WriteQ(out, t.aimYaw, b.aimYaw, ANGLE_SCALE);
            WriteQ(out, t.aimPitch, b.aimPitch, ANGLE_SCALE);
        }
    }
    if (m & TANK_FLAGS)
    {
        out.WriteU8(TankFlags(t));
    }
    if (m & TANK_HIT_POINTS)
    {
        out.WriteF32(t.hitPoints);
    }
    if (m & TANK_CHARGE)
    {
        out.WriteF32(t.charge);
    }
    if (m & TANK_COOLDOWN)
    {
        out.WriteF32(t.cooldown[0]);
        out.WriteF32(t.cooldown[1]);
    }
    if (m & TANK_RESPAWN)
    {
        out.WriteF32(t.respawnTimer);
    }
    if (m & TANK_AMMO)
    {
        out.WriteVarI64(t.ammo[0]);
        out.WriteVarI64(t.ammo[1]);
    }
    if (m & TANK_ACTIVE_COOLDOWN)
    {
        out.WriteF32(t.activeCooldown);
    }
    if (m & TANK_MARK)
    {
        out.WriteF32(t.markedTimer);
        out.WriteVarI64(t.markedByTeam);
        out.WriteVarU64(t.markedBy);
    }
    if (m & TANK_SCORE)
    {
        out.WriteVarI64(t.score);
        out.WriteVarI64(t.kills);
        out.WriteVarI64(t.deaths);
        out.WriteVarI64(t.captures);
    }
}

bool ReadTank(BinaryReader& in, sim::Tank& t, std::uint32_t m, const sim::Defs& defs)
{
    if (m & TANK_IDENTITY)
    {
        t.team = static_cast<int>(in.ReadVarI64());
        t.name = in.ReadString(MAX_NAME_LENGTH);
        t.rankTier = std::min<std::uint8_t>(in.ReadU8(), MAX_RANK_TIER);
        sim::Loadout l;
        l.chassis = in.ReadString(MAX_ID_LENGTH);
        l.main = in.ReadString(MAX_ID_LENGTH);
        l.alt = in.ReadString(MAX_ID_LENGTH);
        const std::uint64_t passives = in.ReadVarU64();
        if (!in.Ok() || passives > 8)
        {
            return false;
        }
        for (std::uint64_t i = 0; i < passives; ++i)
        {
            l.passives.push_back(in.ReadString(MAX_ID_LENGTH));
        }
        l.active = in.ReadString(MAX_ID_LENGTH);
        if (!in.Ok() || !sim::ApplyLoadout(defs, l, t))
        {
            return false;
        }
    }
    if (m & TANK_EXACT)
    {
        if (m & TANK_POSITION)
        {
            t.position = ReadVec3(in);
        }
        if (m & TANK_VELOCITY)
        {
            t.velocity = ReadVec3(in);
        }
        if (m & TANK_HULL_YAW)
        {
            t.hullYaw = in.ReadF32();
        }
        if (m & TANK_AIM)
        {
            t.aimYaw = in.ReadF32();
            t.aimPitch = in.ReadF32();
        }
    }
    else
    {
        if (m & TANK_POSITION)
        {
            t.position = ReadQ(in, t.position, POSITION_SCALE);
        }
        if (m & TANK_VELOCITY)
        {
            t.velocity = ReadQ(in, t.velocity, VELOCITY_SCALE);
        }
        if (m & TANK_HULL_YAW)
        {
            t.hullYaw = ReadQ(in, t.hullYaw, ANGLE_SCALE);
        }
        if (m & TANK_AIM)
        {
            t.aimYaw = ReadQ(in, t.aimYaw, ANGLE_SCALE);
            t.aimPitch = ReadQ(in, t.aimPitch, ANGLE_SCALE);
        }
    }
    if (m & TANK_FLAGS)
    {
        const std::uint8_t flags = in.ReadU8();
        t.grounded = (flags & 1) != 0;
        t.alive = (flags & 2) != 0;
        t.activeOn = (flags & 4) != 0;
        t.activeHeld = (flags & 8) != 0;
        t.shieldUp = (flags & 16) != 0;
        t.jammed = (flags & 32) != 0;
        t.hidden = (flags & 64) != 0;
        t.waiting = (flags & 128) != 0;
    }
    if (m & TANK_HIT_POINTS)
    {
        t.hitPoints = in.ReadF32();
    }
    if (m & TANK_CHARGE)
    {
        t.charge = in.ReadF32();
    }
    if (m & TANK_COOLDOWN)
    {
        t.cooldown[0] = in.ReadF32();
        t.cooldown[1] = in.ReadF32();
    }
    if (m & TANK_RESPAWN)
    {
        t.respawnTimer = in.ReadF32();
    }
    if (m & TANK_AMMO)
    {
        t.ammo[0] = static_cast<int>(in.ReadVarI64());
        t.ammo[1] = static_cast<int>(in.ReadVarI64());
    }
    if (m & TANK_ACTIVE_COOLDOWN)
    {
        t.activeCooldown = in.ReadF32();
    }
    if (m & TANK_MARK)
    {
        t.markedTimer = in.ReadF32();
        t.markedByTeam = static_cast<int>(in.ReadVarI64());
        t.markedBy = static_cast<std::uint32_t>(in.ReadVarU64());
    }
    if (m & TANK_SCORE)
    {
        t.score = static_cast<int>(in.ReadVarI64());
        t.kills = static_cast<int>(in.ReadVarI64());
        t.deaths = static_cast<int>(in.ReadVarI64());
        t.captures = static_cast<int>(in.ReadVarI64());
    }
    return in.Ok() && t.chassis && t.weapons[0];
}

std::uint32_t ProjectileDiff(const sim::Projectile& p, const sim::Projectile* b)
{
    if (!b)
    {
        return PROJ_ALL;
    }
    std::uint32_t m = 0;
    if (p.owner != b->owner || p.team != b->team || p.weapon != b->weapon || p.homingTarget != b->homingTarget)
    {
        m |= PROJ_IDENTITY;
    }
    if (!Same(p.position, b->position))
    {
        m |= PROJ_POSITION;
    }
    if (!Same(p.velocity, b->velocity))
    {
        m |= PROJ_VELOCITY;
    }
    if (!Same(p.timeLeft, b->timeLeft))
    {
        m |= PROJ_TIME_LEFT;
    }
    return m;
}

std::uint32_t CompactProjectileDiff(const sim::Projectile& p, const sim::Projectile* b)
{
    std::uint32_t m = ProjectileDiff(p, b);
    if (!b)
    {
        return m;
    }
    if (SameQ(p.position, b->position, POSITION_SCALE))
    {
        m &= ~PROJ_POSITION;
    }
    if (SameQ(p.velocity, b->velocity, VELOCITY_SCALE))
    {
        m &= ~PROJ_VELOCITY;
    }
    if (SameQ(p.timeLeft, b->timeLeft, TIME_SCALE))
    {
        m &= ~PROJ_TIME_LEFT;
    }
    return m;
}

void WriteProjectile(BinaryWriter& out, const sim::Projectile& p, std::uint32_t m, const sim::Projectile* base)
{
    static const sim::Projectile FRESH{};
    const sim::Projectile& b = base ? *base : FRESH;
    out.WriteVarU64(p.id);
    out.WriteVarU64(m);
    if (m & PROJ_IDENTITY)
    {
        out.WriteVarU64(p.owner);
        out.WriteVarI64(p.team);
        out.WriteVarU64(p.weapon ? p.weapon->index : sim::SimEvent::NO_WEAPON);
        out.WriteVarU64(p.homingTarget);
    }
    if (m & PROJ_EXACT)
    {
        if (m & PROJ_POSITION)
        {
            WriteVec3(out, p.position);
        }
        if (m & PROJ_VELOCITY)
        {
            WriteVec3(out, p.velocity);
        }
        if (m & PROJ_TIME_LEFT)
        {
            out.WriteF32(p.timeLeft);
        }
    }
    else
    {
        if (m & PROJ_POSITION)
        {
            WriteQ(out, p.position, b.position, POSITION_SCALE);
        }
        if (m & PROJ_VELOCITY)
        {
            WriteQ(out, p.velocity, b.velocity, VELOCITY_SCALE);
        }
        if (m & PROJ_TIME_LEFT)
        {
            WriteQ(out, p.timeLeft, b.timeLeft, TIME_SCALE);
        }
    }
}

bool ReadProjectile(BinaryReader& in, sim::Projectile& p, std::uint32_t m, const sim::Defs& defs)
{
    if (m & PROJ_IDENTITY)
    {
        p.owner = static_cast<std::uint32_t>(in.ReadVarU64());
        p.team = static_cast<int>(in.ReadVarI64());
        p.weapon = defs.WeaponByIndex(static_cast<std::size_t>(in.ReadVarU64()));
        p.homingTarget = static_cast<std::uint32_t>(in.ReadVarU64());
        if (!p.weapon)
        {
            return false;
        }
        p.radius = p.weapon->radius;
    }
    if (m & PROJ_EXACT)
    {
        if (m & PROJ_POSITION)
        {
            p.position = ReadVec3(in);
        }
        if (m & PROJ_VELOCITY)
        {
            p.velocity = ReadVec3(in);
        }
        if (m & PROJ_TIME_LEFT)
        {
            p.timeLeft = in.ReadF32();
        }
    }
    else
    {
        if (m & PROJ_POSITION)
        {
            p.position = ReadQ(in, p.position, POSITION_SCALE);
        }
        if (m & PROJ_VELOCITY)
        {
            p.velocity = ReadQ(in, p.velocity, VELOCITY_SCALE);
        }
        if (m & PROJ_TIME_LEFT)
        {
            p.timeLeft = ReadQ(in, p.timeLeft, TIME_SCALE);
        }
    }
    return in.Ok() && p.weapon;
}

std::uint32_t DroneDiff(const sim::Drone& d, const sim::Drone* b)
{
    if (!b)
    {
        return DRONE_ALL;
    }
    std::uint32_t m = 0;
    if (d.owner != b->owner || d.team != b->team || d.def != b->def)
    {
        m |= DRONE_IDENTITY;
    }
    if (!Same(d.position, b->position))
    {
        m |= DRONE_POSITION;
    }
    if (!Same(d.aimYaw, b->aimYaw))
    {
        m |= DRONE_AIM;
    }
    if (!Same(d.hitPoints, b->hitPoints))
    {
        m |= DRONE_HIT_POINTS;
    }
    if (!Same(d.timeLeft, b->timeLeft))
    {
        m |= DRONE_TIME_LEFT;
    }
    return m;
}

void WriteDrone(BinaryWriter& out, const sim::Drone& d, std::uint32_t m, const sim::Drone*)
{
    out.WriteVarU64(d.id);
    out.WriteVarU64(m);
    if (m & DRONE_IDENTITY)
    {
        out.WriteVarU64(d.owner);
        out.WriteVarI64(d.team);
        out.WriteString(d.def ? d.def->id : std::string());
    }
    if (m & DRONE_POSITION)
    {
        WriteVec3(out, d.position);
    }
    if (m & DRONE_AIM)
    {
        out.WriteF32(d.aimYaw);
    }
    if (m & DRONE_HIT_POINTS)
    {
        out.WriteF32(d.hitPoints);
    }
    if (m & DRONE_TIME_LEFT)
    {
        out.WriteF32(d.timeLeft);
    }
}

bool ReadDrone(BinaryReader& in, sim::Drone& d, std::uint32_t m, const sim::Defs& defs)
{
    if (m & DRONE_IDENTITY)
    {
        d.owner = static_cast<std::uint32_t>(in.ReadVarU64());
        d.team = static_cast<int>(in.ReadVarI64());
        d.def = defs.FindAccessory(in.ReadString(MAX_ID_LENGTH));
        if (!d.def)
        {
            return false;
        }
        d.weapon = defs.FindWeapon(d.def->weapon);
    }
    if (m & DRONE_POSITION)
    {
        d.position = ReadVec3(in);
    }
    if (m & DRONE_AIM)
    {
        d.aimYaw = in.ReadF32();
    }
    if (m & DRONE_HIT_POINTS)
    {
        d.hitPoints = in.ReadF32();
    }
    if (m & DRONE_TIME_LEFT)
    {
        d.timeLeft = in.ReadF32();
    }
    return in.Ok() && d.def;
}

std::uint32_t PickupDiff(const sim::Pickup& p, const sim::Pickup* b)
{
    if (!b)
    {
        return PICKUP_ALL;
    }
    std::uint32_t m = 0;
    if (p.type != b->type)
    {
        m |= PICKUP_IDENTITY;
    }
    if (!Same(p.position, b->position))
    {
        m |= PICKUP_POSITION;
    }
    return m;
}

void WritePickup(BinaryWriter& out, const sim::Pickup& p, std::uint32_t m, const sim::Pickup*)
{
    out.WriteVarU64(p.id);
    out.WriteVarU64(m);
    if (m & PICKUP_IDENTITY)
    {
        out.WriteU8(static_cast<std::uint8_t>(p.type));
    }
    if (m & PICKUP_POSITION)
    {
        WriteVec3(out, p.position);
    }
}

bool ReadPickup(BinaryReader& in, sim::Pickup& p, std::uint32_t m)
{
    if (m & PICKUP_IDENTITY)
    {
        const std::uint8_t type = in.ReadU8();
        if (type > static_cast<std::uint8_t>(sim::PickupType::AMMO))
        {
            return false;
        }
        p.type = static_cast<sim::PickupType>(type);
    }
    if (m & PICKUP_POSITION)
    {
        p.position = ReadVec3(in);
    }
    return in.Ok();
}

// Generic "changed + removed" list encoding for id-sorted entity vectors.
template <class T, class DiffFn, class WriteFn>
void WriteEntityList(BinaryWriter& out, const std::vector<T>& current, const std::vector<T>* baseline, DiffFn diff,
                     WriteFn write)
{
    auto findBase = [&](std::uint32_t id) -> const T*
    {
        if (!baseline)
        {
            return nullptr;
        }
        const auto it = std::lower_bound(baseline->begin(), baseline->end(), id,
                                         [](const T& e, std::uint32_t v)
                                         {
                                             return e.id < v;
                                         });
        return it != baseline->end() && it->id == id ? &*it : nullptr;
    };

    BinaryWriter body;
    std::size_t changed = 0;
    for (const T& e : current)
    {
        const T* base = findBase(e.id);
        const std::uint32_t m = diff(e, base);
        if (m != 0)
        {
            write(body, e, m, base);
            ++changed;
        }
    }
    out.WriteVarU64(changed);
    out.WriteBytes(body.GetData());

    std::vector<std::uint32_t> removed;
    if (baseline)
    {
        for (const T& b : *baseline)
        {
            const bool stillThere = std::binary_search(current.begin(), current.end(), b,
                                                       [](const T& x, const T& y)
                                                       {
                                                           return x.id < y.id;
                                                       });
            if (!stillThere)
            {
                removed.push_back(b.id);
            }
        }
    }
    out.WriteVarU64(removed.size());
    for (std::uint32_t id : removed)
    {
        out.WriteVarU64(id);
    }
}

template <class T, class ReadFn>
bool ReadEntityList(BinaryReader& in, std::vector<T>& out, const std::vector<T>* baseline, ReadFn read)
{
    out = baseline ? *baseline : std::vector<T>{};
    const std::uint64_t changed = in.ReadVarU64();
    if (!in.Ok() || changed > MAX_ENTITIES)
    {
        return false;
    }
    for (std::uint64_t i = 0; i < changed; ++i)
    {
        const auto id = static_cast<std::uint32_t>(in.ReadVarU64());
        const auto mask = static_cast<std::uint32_t>(in.ReadVarU64());
        if (!in.Ok())
        {
            return false;
        }
        auto it = std::lower_bound(out.begin(), out.end(), id,
                                   [](const T& e, std::uint32_t v)
                                   {
                                       return e.id < v;
                                   });
        if (it == out.end() || it->id != id)
        {
            T fresh{};
            fresh.id = id;
            it = out.insert(it, fresh);
        }
        if (!read(in, *it, mask))
        {
            return false;
        }
    }
    const std::uint64_t removed = in.ReadVarU64();
    if (!in.Ok() || removed > MAX_ENTITIES)
    {
        return false;
    }
    for (std::uint64_t i = 0; i < removed; ++i)
    {
        const auto id = static_cast<std::uint32_t>(in.ReadVarU64());
        std::erase_if(out,
                      [&](const T& e)
                      {
                          return e.id == id;
                      });
    }
    return in.Ok();
}

void WriteEvents(BinaryWriter& out, const std::vector<sim::SimEvent>& events)
{
    out.WriteVarU64(events.size());
    for (const sim::SimEvent& e : events)
    {
        out.WriteU8(static_cast<std::uint8_t>(e.type));
        out.WriteVarU64(e.a);
        out.WriteVarU64(e.b);
        out.WriteVarU64(e.index);
        out.WriteF32(e.amount);
        WriteVec3(out, e.position);
        out.WriteU16(e.weapon);
        if (e.type == sim::SimEvent::Type::BEAM)
        {
            WriteVec3(out, e.end);
        }
    }
}

bool ReadEvents(BinaryReader& in, std::vector<sim::SimEvent>& events)
{
    const std::uint64_t count = in.ReadVarU64();
    if (!in.Ok() || count > MAX_ENTITIES)
    {
        return false;
    }
    events.resize(static_cast<std::size_t>(count));
    for (sim::SimEvent& e : events)
    {
        const std::uint8_t type = in.ReadU8();
        if (type > static_cast<std::uint8_t>(sim::SimEvent::Type::LAST))
        {
            return false;
        }
        e.type = static_cast<sim::SimEvent::Type>(type);
        e.a = static_cast<std::uint32_t>(in.ReadVarU64());
        e.b = static_cast<std::uint32_t>(in.ReadVarU64());
        e.index = static_cast<std::size_t>(in.ReadVarU64());
        e.amount = in.ReadF32();
        e.position = ReadVec3(in);
        e.weapon = in.ReadU16();
        if (e.type == sim::SimEvent::Type::BEAM)
        {
            e.end = ReadVec3(in);
        }
    }
    return in.Ok();
}

// Match state and flags are tiny but would change every tick (timers), so the
// timers travel in whole seconds and the block is only sent when it differs
// from the baseline.
sim::MatchState Quantized(sim::MatchState m)
{
    m.elapsed = std::floor(m.elapsed);
    m.intermissionLeft = std::ceil(m.intermissionLeft);
    return m;
}

std::vector<sim::Flag> Quantized(std::vector<sim::Flag> flags)
{
    for (sim::Flag& f : flags)
    {
        f.returnTimer = std::ceil(f.returnTimer);
    }
    return flags;
}

enum : std::uint8_t
{
    MATCH_CHANGED = 1,
    FLAGS_CHANGED = 2
};

void WriteMatch(BinaryWriter& out, const WorldSnapshot& s, const WorldSnapshot* baseline)
{
    const sim::MatchState m = Quantized(s.match);
    const std::vector<sim::Flag> flags = Quantized(s.flags);
    std::uint8_t mask = 0;
    if (!baseline || !(Quantized(baseline->match) == m))
    {
        mask |= MATCH_CHANGED;
    }
    if (!baseline || !(Quantized(baseline->flags) == flags))
    {
        mask |= FLAGS_CHANGED;
    }
    out.WriteU8(mask);
    if (mask & MATCH_CHANGED)
    {
        out.WriteU8(static_cast<std::uint8_t>(m.phase));
        out.WriteVarU64(static_cast<std::uint64_t>(m.elapsed));
        out.WriteVarU64(static_cast<std::uint64_t>(std::max(0.0f, m.intermissionLeft)));
        for (int score : m.teamScores)
        {
            out.WriteVarI64(score);
        }
        out.WriteVarI64(m.winnerTeam);
        out.WriteVarU64(m.winnerTank);
        out.WriteVarU64(m.number);
    }
    if (mask & FLAGS_CHANGED)
    {
        out.WriteVarU64(flags.size());
        for (const sim::Flag& f : flags)
        {
            out.WriteU8(static_cast<std::uint8_t>(f.team));
            WriteVec3(out, f.home);
            WriteVec3(out, f.position);
            out.WriteU8(static_cast<std::uint8_t>(f.state));
            out.WriteVarU64(f.carrier);
            out.WriteVarU64(static_cast<std::uint64_t>(std::max(0.0f, f.returnTimer)));
        }
    }
}

bool ReadMatch(BinaryReader& in, WorldSnapshot& s, const WorldSnapshot* baseline)
{
    if (baseline)
    {
        s.match = baseline->match;
        s.flags = baseline->flags;
    }
    const std::uint8_t mask = in.ReadU8();
    if (mask & MATCH_CHANGED)
    {
        sim::MatchState& m = s.match;
        const std::uint8_t phase = in.ReadU8();
        if (phase > static_cast<std::uint8_t>(sim::MatchPhase::INTERMISSION))
        {
            return false;
        }
        m.phase = static_cast<sim::MatchPhase>(phase);
        m.elapsed = static_cast<float>(in.ReadVarU64());
        m.intermissionLeft = static_cast<float>(in.ReadVarU64());
        for (int& score : m.teamScores)
        {
            score = static_cast<int>(in.ReadVarI64());
        }
        m.winnerTeam = static_cast<int>(in.ReadVarI64());
        m.winnerTank = static_cast<std::uint32_t>(in.ReadVarU64());
        m.number = static_cast<std::uint32_t>(in.ReadVarU64());
    }
    if (mask & FLAGS_CHANGED)
    {
        const std::uint64_t count = in.ReadVarU64();
        if (!in.Ok() || count > MAX_FLAGS)
        {
            return false;
        }
        s.flags.resize(static_cast<std::size_t>(count));
        for (sim::Flag& f : s.flags)
        {
            f.team = in.ReadU8();
            f.home = ReadVec3(in);
            f.position = ReadVec3(in);
            const std::uint8_t state = in.ReadU8();
            if (state > static_cast<std::uint8_t>(sim::Flag::State::DROPPED) || f.team >= sim::MAX_TEAMS)
            {
                return false;
            }
            f.state = static_cast<sim::Flag::State>(state);
            f.carrier = static_cast<std::uint32_t>(in.ReadVarU64());
            f.returnTimer = static_cast<float>(in.ReadVarU64());
        }
    }
    return in.Ok();
}

} // namespace

const sim::Tank* WorldSnapshot::FindTank(std::uint32_t id) const
{
    for (const sim::Tank& t : tanks)
    {
        if (t.id == id)
        {
            return &t;
        }
    }
    return nullptr;
}

const sim::Projectile* WorldSnapshot::FindProjectile(std::uint32_t id) const
{
    for (const sim::Projectile& p : projectiles)
    {
        if (p.id == id)
        {
            return &p;
        }
    }
    return nullptr;
}

WorldSnapshot CaptureSnapshot(const sim::World& world, std::vector<sim::SimEvent> events)
{
    WorldSnapshot s;
    s.tick = static_cast<std::uint32_t>(world.TickCount());
    s.tanks = world.Tanks();
    std::sort(s.tanks.begin(), s.tanks.end(),
              [](const auto& a, const auto& b)
              {
                  return a.id < b.id;
              });
    s.projectiles = world.Projectiles();
    std::sort(s.projectiles.begin(), s.projectiles.end(),
              [](const auto& a, const auto& b)
              {
                  return a.id < b.id;
              });
    s.drones = world.Drones();
    std::sort(s.drones.begin(), s.drones.end(),
              [](const auto& a, const auto& b)
              {
                  return a.id < b.id;
              });
    s.pickups = world.Pickups();
    std::sort(s.pickups.begin(), s.pickups.end(),
              [](const auto& a, const auto& b)
              {
                  return a.id < b.id;
              });
    for (const sim::Target& t : world.Targets())
    {
        s.targets.push_back({t.alive, t.hitPoints});
    }
    for (const sim::Mover& m : world.Movers())
    {
        s.movers.push_back(m.state);
    }
    s.match = world.Match();
    s.flags = world.Flags();
    s.events = std::move(events);
    return s;
}

std::vector<std::uint8_t> EncodeSnapshot(const SnapshotHeader& header, const WorldSnapshot& snapshot,
                                         const WorldSnapshot* baseline)
{
    BinaryWriter out;
    out.WriteU8(static_cast<std::uint8_t>(net::MessageType::SNAPSHOT));
    out.WriteU32(header.tick);
    out.WriteU32(baseline ? header.baselineTick : 0);
    out.WriteU32(header.ackInputSeq);

    // Compact snapshots send exact values only for the client's own tank and projectiles.
    const auto exactFor = [&](std::uint32_t tankId)
    {
        return !header.compact || (tankId != 0 && tankId == header.exactTank);
    };
    const auto tankFields = [&](const sim::Tank& t, const sim::Tank* b) -> std::uint32_t
    {
        const bool exact = exactFor(t.id);
        const std::uint32_t m = exact ? TankDiff(t, b) : CompactTankDiff(t, b);
        return m != 0 && exact ? m | TANK_EXACT : m;
    };
    const auto projectileFields = [&](const sim::Projectile& p, const sim::Projectile* b) -> std::uint32_t
    {
        const bool exact = exactFor(p.owner);
        const std::uint32_t m = exact ? ProjectileDiff(p, b) : CompactProjectileDiff(p, b);
        return m != 0 && exact ? m | PROJ_EXACT : m;
    };
    WriteEntityList(out, snapshot.tanks, baseline ? &baseline->tanks : nullptr, tankFields, WriteTank);
    WriteEntityList(out, snapshot.projectiles, baseline ? &baseline->projectiles : nullptr, projectileFields,
                    WriteProjectile);
    WriteEntityList(out, snapshot.drones, baseline ? &baseline->drones : nullptr, DroneDiff, WriteDrone);
    WriteEntityList(out, snapshot.pickups, baseline ? &baseline->pickups : nullptr, PickupDiff, WritePickup);

    // Targets: (index, state) for every target that differs from the baseline.
    BinaryWriter targets;
    std::size_t changed = 0;
    for (std::size_t i = 0; i < snapshot.targets.size(); ++i)
    {
        const bool differs =
            !baseline || i >= baseline->targets.size() || !(baseline->targets[i] == snapshot.targets[i]);
        if (differs)
        {
            targets.WriteVarU64(i);
            targets.WriteBool(snapshot.targets[i].alive);
            targets.WriteF32(snapshot.targets[i].hitPoints);
            ++changed;
        }
    }
    out.WriteVarU64(snapshot.targets.size());
    out.WriteVarU64(changed);
    out.WriteBytes(targets.GetData());

    // Movers the same way.
    BinaryWriter movers;
    changed = 0;
    for (std::size_t i = 0; i < snapshot.movers.size(); ++i)
    {
        if (!baseline || i >= baseline->movers.size() || !(baseline->movers[i] == snapshot.movers[i]))
        {
            movers.WriteVarU64(i);
            movers.WriteU32(snapshot.movers[i].startTick);
            movers.WriteBool(snapshot.movers[i].running);
            ++changed;
        }
    }
    out.WriteVarU64(snapshot.movers.size());
    out.WriteVarU64(changed);
    out.WriteBytes(movers.GetData());

    WriteMatch(out, snapshot, baseline);
    WriteEvents(out, snapshot.events);
    return out.GetData();
}

std::optional<SnapshotHeader> PeekSnapshotHeader(std::span<const std::uint8_t> packet)
{
    BinaryReader in(packet);
    if (in.ReadU8() != static_cast<std::uint8_t>(net::MessageType::SNAPSHOT))
    {
        return std::nullopt;
    }
    SnapshotHeader h;
    h.tick = in.ReadU32();
    h.baselineTick = in.ReadU32();
    h.ackInputSeq = in.ReadU32();
    if (!in.Ok())
    {
        return std::nullopt;
    }
    return h;
}

std::optional<WorldSnapshot> DecodeSnapshot(std::span<const std::uint8_t> packet, const WorldSnapshot* baseline,
                                            const sim::Defs& defs)
{
    BinaryReader in(packet);
    if (in.ReadU8() != static_cast<std::uint8_t>(net::MessageType::SNAPSHOT))
    {
        return std::nullopt;
    }
    WorldSnapshot s;
    s.tick = in.ReadU32();
    const std::uint32_t baselineTick = in.ReadU32();
    in.ReadU32(); // ackInputSeq (see PeekSnapshotHeader)
    if (!in.Ok())
    {
        return std::nullopt;
    }
    if (baselineTick != 0 && (!baseline || baseline->tick != baselineTick))
    {
        return std::nullopt;
    }
    if (baselineTick == 0)
    {
        baseline = nullptr;
    }

    const bool tanksOk = ReadEntityList(in, s.tanks, baseline ? &baseline->tanks : nullptr,
                                        [&](BinaryReader& r, sim::Tank& t, std::uint32_t m)
                                        {
                                            return ReadTank(r, t, m, defs);
                                        });
    const bool projectilesOk = tanksOk && ReadEntityList(in, s.projectiles, baseline ? &baseline->projectiles : nullptr,
                                                         [&](BinaryReader& r, sim::Projectile& p, std::uint32_t m)
                                                         {
                                                             return ReadProjectile(r, p, m, defs);
                                                         });
    const bool dronesOk = projectilesOk && ReadEntityList(in, s.drones, baseline ? &baseline->drones : nullptr,
                                                          [&](BinaryReader& r, sim::Drone& d, std::uint32_t m)
                                                          {
                                                              return ReadDrone(r, d, m, defs);
                                                          });
    const bool pickupsOk = dronesOk && ReadEntityList(in, s.pickups, baseline ? &baseline->pickups : nullptr,
                                                      [](BinaryReader& r, sim::Pickup& p, std::uint32_t m)
                                                      {
                                                          return ReadPickup(r, p, m);
                                                      });
    if (!pickupsOk)
    {
        return std::nullopt;
    }

    const std::uint64_t targetCount = in.ReadVarU64();
    const std::uint64_t changed = in.ReadVarU64();
    if (!in.Ok() || targetCount > MAX_ENTITIES || changed > targetCount)
    {
        return std::nullopt;
    }
    s.targets.assign(static_cast<std::size_t>(targetCount), TargetState{});
    if (baseline)
    {
        std::copy_n(baseline->targets.begin(), std::min(baseline->targets.size(), s.targets.size()), s.targets.begin());
    }
    for (std::uint64_t i = 0; i < changed; ++i)
    {
        const std::uint64_t index = in.ReadVarU64();
        const bool alive = in.ReadBool();
        const float hp = in.ReadF32();
        if (!in.Ok() || index >= targetCount)
        {
            return std::nullopt;
        }
        s.targets[static_cast<std::size_t>(index)] = {alive, hp};
    }

    const std::uint64_t moverCount = in.ReadVarU64();
    const std::uint64_t moversChanged = in.ReadVarU64();
    if (!in.Ok() || moverCount > MAX_ENTITIES || moversChanged > moverCount)
    {
        return std::nullopt;
    }
    s.movers.assign(static_cast<std::size_t>(moverCount), sim::MoverState{});
    if (baseline)
    {
        std::copy_n(baseline->movers.begin(), std::min(baseline->movers.size(), s.movers.size()), s.movers.begin());
    }
    for (std::uint64_t i = 0; i < moversChanged; ++i)
    {
        const std::uint64_t index = in.ReadVarU64();
        sim::MoverState state;
        state.startTick = in.ReadU32();
        state.running = in.ReadBool();
        if (!in.Ok() || index >= moverCount)
        {
            return std::nullopt;
        }
        s.movers[static_cast<std::size_t>(index)] = state;
    }

    if (!ReadMatch(in, s, baseline) || !ReadEvents(in, s.events) || !in.AtEnd())
    {
        return std::nullopt;
    }
    return s;
}

} // namespace tg::game
