#pragma once

// World snapshots sent from server to clients, delta-compressed against the
// newest snapshot the client has acknowledged.
//
// Each entity list is written as "changed or new entities" (with a bitmask of
// the fields that differ from the baseline) plus "ids removed since the
// baseline". With no baseline every field of every entity is written.

#include "core/BinaryStream.h"
#include "sim/Defs.h"
#include "sim/World.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace tg::game {

struct TargetState {
    bool alive = true;
    float hitPoints = 0.0f;
    bool operator==(const TargetState&) const = default;
};

struct WorldSnapshot {
    std::uint32_t tick = 0;
    std::vector<sim::Tank> tanks;             // sorted by id
    std::vector<sim::Projectile> projectiles; // sorted by id
    std::vector<sim::Drone> drones;           // sorted by id
    std::vector<sim::Pickup> pickups;         // sorted by id
    std::vector<TargetState> targets;         // by map target index
    std::vector<sim::MoverState> movers;      // by mover index; changes only when one starts, stops or is blocked
    sim::MatchState match;                    // sent whole every time (a few bytes)
    std::vector<sim::Flag> flags;             // capture the flag only; sent whole
    std::vector<sim::SimEvent> events;        // since the previous snapshot (not delta encoded)

    [[nodiscard]] const sim::Tank* findTank(std::uint32_t id) const;
    [[nodiscard]] const sim::Projectile* findProjectile(std::uint32_t id) const;
};

// Captures the world's current state. Events are supplied by the caller
// (the server accumulates them between snapshots).
WorldSnapshot captureSnapshot(const sim::World& world, std::vector<sim::SimEvent> events);

struct SnapshotHeader {
    std::uint32_t tick = 0;
    std::uint32_t baselineTick = 0; // 0 = full snapshot
    std::uint32_t ackInputSeq = 0;  // newest input of this client the server has applied
    // Not sent: how to encode. Compact sends positions, motion and angles as
    // fixed-point deltas, except for exactTank's own tank and projectiles.
    bool compact = false;
    std::uint32_t exactTank = 0;
};

// Writes a complete Snapshot message (type byte included).
std::vector<std::uint8_t> encodeSnapshot(const SnapshotHeader& header, const WorldSnapshot& snapshot,
                                         const WorldSnapshot* baseline);

// Reads the header only, so the caller can find the baseline it names.
std::optional<SnapshotHeader> peekSnapshotHeader(std::span<const std::uint8_t> packet);

// Decodes a Snapshot message. `baseline` must be the snapshot named by
// header.baselineTick (nullptr for a full snapshot). Chassis and weapon ids are
// resolved through `defs`; unknown ids fail the decode.
std::optional<WorldSnapshot> decodeSnapshot(std::span<const std::uint8_t> packet, const WorldSnapshot* baseline,
                                            const sim::Defs& defs);

} // namespace tg::game
