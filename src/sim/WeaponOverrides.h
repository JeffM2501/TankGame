#pragma once

// A room's own weapon values: numbers that replace those of defs/weapons.json
// in that room only. The server config names them ("weapons" in a room, see
// game/RoomManager.h); the Welcome carries them to the clients, which predict
// and describe the weapons with the same numbers.
//
//   "weapons": { "cannon": { "damage": 60, "speed": 140 }, "mortar": { "gravity": 0.5 } }
//
// Any number of a weapon can be changed, and explodeOnExpire; not what it is
// (type, slots, lock) nor its name and colours.

#include "core/Json.h"
#include "sim/Defs.h"

#include <span>
#include <string>
#include <vector>

namespace tg::sim
{

struct WeaponOverride
{
    std::string weapon; // its id
    std::string field;  // as in defs/weapons.json
    float value = 0.0f; // true and false are 1 and 0

    bool operator==(const WeaponOverride&) const = default;
};

// Reads a "weapons" object; throws std::runtime_error if it isn't one. The
// names and values are checked when they are applied.
[[nodiscard]] std::vector<WeaponOverride> ParseWeaponOverrides(const Json& json);

// Puts the overrides into `defs`. Returns an empty string, or why not: an
// unknown weapon or field, a field its type doesn't use, or a value out of
// range (they come from the network too). `defs` may then be half changed.
[[nodiscard]] std::string ApplyWeaponOverrides(Defs& defs, std::span<const WeaponOverride> overrides);

} // namespace tg::sim
