#pragma once

// Glue between the wire format (net/) and the simulation (sim/).

#include "core/Hash.h"
#include "net/Messages.h"
#include "sim/MapBinary.h"
#include "sim/World.h"

#include <filesystem>
#include <optional>

namespace tg::game {

inline constexpr std::uint8_t kSnapshotInterval = 2;        // 30 snapshots/s at 60 ticks/s
inline constexpr std::uint32_t kInterpolationDelayTicks = 6; // render remote entities 100 ms in the past

// Inputs are quantized before both prediction and sending, so the client
// predicts with exactly what the server will simulate.
net::InputFrame quantize(const sim::TankInput& input);
sim::TankInput toTankInput(const net::InputFrame& frame);

net::WireLoadout toWire(const sim::Loadout& loadout);
sim::Loadout fromWire(const net::WireLoadout& loadout);

// Hash of everything client and server must agree on: the defs files and the
// compiled map, whose manifest carries the hash of every model it places.
std::optional<ContentHash> hashGameContent(const std::filesystem::path& dataDir, const sim::Defs& defs,
                                           const sim::CompiledMap& map);

} // namespace tg::game
