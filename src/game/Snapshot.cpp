#include "game/Snapshot.h"

#include "net/Messages.h"

#include <algorithm>
#include <bit>

namespace tg::game {

namespace {

// Tank field bits.
enum : std::uint32_t {
    kTankIdentity = 1u << 0, // chassis, weapon, team
    kTankPosition = 1u << 1,
    kTankVelocity = 1u << 2,
    kTankHullYaw = 1u << 3,
    kTankAim = 1u << 4,
    kTankFlags = 1u << 5, // grounded, alive
    kTankHitPoints = 1u << 6,
    kTankCharge = 1u << 7,
    kTankCooldown = 1u << 8,
    kTankRespawn = 1u << 9,
    kTankAll = (1u << 10) - 1,
};

// Projectile field bits.
enum : std::uint32_t {
    kProjIdentity = 1u << 0, // owner, damage, radius
    kProjPosition = 1u << 1,
    kProjVelocity = 1u << 2,
    kProjTimeLeft = 1u << 3,
    kProjAll = (1u << 4) - 1,
};

constexpr std::size_t kMaxEntities = 4096;
constexpr std::size_t kMaxIdLength = 32;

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

std::uint32_t tankDiff(const sim::Tank& t, const sim::Tank* b)
{
    if (!b)
        return kTankAll;
    std::uint32_t m = 0;
    if (t.chassis != b->chassis || t.mainWeapon != b->mainWeapon || t.team != b->team)
        m |= kTankIdentity;
    if (!same(t.position, b->position))
        m |= kTankPosition;
    if (!same(t.velocity, b->velocity))
        m |= kTankVelocity;
    if (!same(t.hullYaw, b->hullYaw))
        m |= kTankHullYaw;
    if (!same(t.aimYaw, b->aimYaw) || !same(t.aimPitch, b->aimPitch))
        m |= kTankAim;
    if (t.grounded != b->grounded || t.alive != b->alive)
        m |= kTankFlags;
    if (!same(t.hitPoints, b->hitPoints))
        m |= kTankHitPoints;
    if (!same(t.charge, b->charge))
        m |= kTankCharge;
    if (!same(t.fireCooldown, b->fireCooldown))
        m |= kTankCooldown;
    if (!same(t.respawnTimer, b->respawnTimer))
        m |= kTankRespawn;
    return m;
}

void writeTank(BinaryWriter& out, const sim::Tank& t, std::uint32_t m)
{
    out.writeVarU64(t.id);
    out.writeVarU64(m);
    if (m & kTankIdentity) {
        out.writeString(t.chassis->id);
        out.writeString(t.mainWeapon->id);
        out.writeVarI64(t.team);
    }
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
    if (m & kTankFlags)
        out.writeU8(static_cast<std::uint8_t>((t.grounded ? 1 : 0) | (t.alive ? 2 : 0)));
    if (m & kTankHitPoints)
        out.writeF32(t.hitPoints);
    if (m & kTankCharge)
        out.writeF32(t.charge);
    if (m & kTankCooldown)
        out.writeF32(t.fireCooldown);
    if (m & kTankRespawn)
        out.writeF32(t.respawnTimer);
}

bool readTank(BinaryReader& in, sim::Tank& t, std::uint32_t m, const sim::Defs& defs)
{
    if (m & kTankIdentity) {
        t.chassis = defs.findChassis(in.readString(kMaxIdLength));
        t.mainWeapon = defs.findWeapon(in.readString(kMaxIdLength));
        t.team = static_cast<int>(in.readVarI64());
    }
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
    if (m & kTankFlags) {
        const std::uint8_t flags = in.readU8();
        t.grounded = (flags & 1) != 0;
        t.alive = (flags & 2) != 0;
    }
    if (m & kTankHitPoints)
        t.hitPoints = in.readF32();
    if (m & kTankCharge)
        t.charge = in.readF32();
    if (m & kTankCooldown)
        t.fireCooldown = in.readF32();
    if (m & kTankRespawn)
        t.respawnTimer = in.readF32();
    return in.ok() && t.chassis && t.mainWeapon;
}

std::uint32_t projectileDiff(const sim::Projectile& p, const sim::Projectile* b)
{
    if (!b)
        return kProjAll;
    std::uint32_t m = 0;
    if (p.owner != b->owner || !same(p.damage, b->damage) || !same(p.radius, b->radius))
        m |= kProjIdentity;
    if (!same(p.position, b->position))
        m |= kProjPosition;
    if (!same(p.velocity, b->velocity))
        m |= kProjVelocity;
    if (!same(p.timeLeft, b->timeLeft))
        m |= kProjTimeLeft;
    return m;
}

void writeProjectile(BinaryWriter& out, const sim::Projectile& p, std::uint32_t m)
{
    out.writeVarU64(p.id);
    out.writeVarU64(m);
    if (m & kProjIdentity) {
        out.writeVarU64(p.owner);
        out.writeF32(p.damage);
        out.writeF32(p.radius);
    }
    if (m & kProjPosition)
        writeVec3(out, p.position);
    if (m & kProjVelocity)
        writeVec3(out, p.velocity);
    if (m & kProjTimeLeft)
        out.writeF32(p.timeLeft);
}

void readProjectile(BinaryReader& in, sim::Projectile& p, std::uint32_t m)
{
    if (m & kProjIdentity) {
        p.owner = static_cast<std::uint32_t>(in.readVarU64());
        p.damage = in.readF32();
        p.radius = in.readF32();
    }
    if (m & kProjPosition)
        p.position = readVec3(in);
    if (m & kProjVelocity)
        p.velocity = readVec3(in);
    if (m & kProjTimeLeft)
        p.timeLeft = in.readF32();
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
        const std::uint32_t m = diff(e, findBase(e.id));
        if (m != 0) {
            write(body, e, m);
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
        if (type > static_cast<std::uint8_t>(sim::SimEvent::Type::TargetRespawned))
            return false;
        e.type = static_cast<sim::SimEvent::Type>(type);
        e.a = static_cast<std::uint32_t>(in.readVarU64());
        e.b = static_cast<std::uint32_t>(in.readVarU64());
        e.index = static_cast<std::size_t>(in.readVarU64());
        e.amount = in.readF32();
        e.position = readVec3(in);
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
    for (const sim::Target& t : world.targets())
        s.targets.push_back({t.alive, t.hitPoints});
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

    writeEntityList(out, snapshot.tanks, baseline ? &baseline->tanks : nullptr, tankDiff, writeTank);
    writeEntityList(out, snapshot.projectiles, baseline ? &baseline->projectiles : nullptr, projectileDiff,
                    writeProjectile);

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
                                  [](BinaryReader& r, sim::Projectile& p, std::uint32_t m) {
                                      readProjectile(r, p, m);
                                      return r.ok();
                                  });
    if (!projectilesOk)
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

    if (!readEvents(in, s.events) || !in.atEnd())
        return std::nullopt;
    return s;
}

} // namespace tg::game
