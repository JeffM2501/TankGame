#pragma once

// Interest management: cuts the world snapshot down to what one client may know
// (PLAN.md, Phase 5), so a modified client can't see through walls.
//
// - Tanks: every tank is listed (the roster: name, team, build, score, alive).
//   Enemies the client can't see are flagged hidden, with no position, motion
//   or health. Capacitor charge, cooldowns and ammo go only to their owner.
// - Projectiles: the client's team's, and any in its line of sight.
// - Drones: the client's team's, and any in its line of sight.
// - Pickups, targets, match state and flags: public.
// - Events: those involving the client or its team, those whose position is in
//   its line of sight, shots and explosions within hearing range, and the
//   always-public ones (kills for the kill list, flags, targets, the match).

#include "game/Snapshot.h"
#include "net/Messages.h"
#include "sim/Visibility.h"
#include "sim/World.h"

#include <cstdint>

namespace tg::game {

// `full` must be captureSnapshot() of `world` at its current tick, and
// `visibility` updated at that tick.
WorldSnapshot filterSnapshot(const WorldSnapshot& full, const sim::World& world, const sim::Visibility& visibility,
                             std::uint32_t viewerTank);

// What the client of `viewerTank` may know of a tank: its whole state for
// itself; without private stats for those it sees (and teammates); else just
// the roster entry, flagged hidden.
sim::Tank filterTank(const sim::Tank& tank, std::uint32_t viewerTank, bool visible);

// The client's radar: every contact Visibility gives it, with quantized ground
// positions and headings. `visibility` must be updated at the world's tick.
net::RadarUpdate buildRadar(const sim::World& world, const sim::Visibility& visibility, std::uint32_t viewerTank);

// Back from radar units to the ground plane (y = 0) and radians.
glm::vec3 radarPosition(const net::RadarContact& contact);
float radarHeading(const net::RadarContact& contact);

} // namespace tg::game
