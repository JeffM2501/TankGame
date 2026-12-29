#include "sim/WeaponOverrides.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <stdexcept>
#include <variant>

namespace tg::sim
{

namespace
{

constexpr unsigned Bit(WeaponType type)
{
    return 1u << static_cast<unsigned>(type);
}
constexpr unsigned PROJECTILE = Bit(WeaponType::PROJECTILE);
constexpr unsigned HITSCAN = Bit(WeaponType::HITSCAN);
constexpr unsigned SHIELD = Bit(WeaponType::SHIELD);
constexpr unsigned AREA = Bit(WeaponType::AREA);
constexpr unsigned ANY_TYPE = PROJECTILE | HITSCAN | SHIELD | AREA;

struct Field
{
    const char* name;
    std::variant<float WeaponDef::*, int WeaponDef::*, bool WeaponDef::*> member;
    float min, max; // what the simulation and the snapshots can take
    unsigned types; // the weapon types that use it
};

const Field FIELDS[] = {
    {"chargeCost", &WeaponDef::chargeCost, 0.0f, 1000.0f, ANY_TYPE},
    {"specialAmmo", &WeaponDef::specialAmmo, 0.0f, 1000.0f, ANY_TYPE},
    {"cooldown", &WeaponDef::cooldown, 0.0f, 60.0f, ANY_TYPE},
    {"damage", &WeaponDef::damage, 0.0f, 10000.0f, PROJECTILE | HITSCAN},
    {"speed", &WeaponDef::speed, 1.0f, 500.0f, PROJECTILE},
    {"lifetime", &WeaponDef::lifetime, 0.05f, 20.0f, PROJECTILE},
    {"radius", &WeaponDef::radius, 0.01f, 3.0f, PROJECTILE},
    {"gravity", &WeaponDef::gravity, 0.0f, 10.0f, PROJECTILE},
    {"pellets", &WeaponDef::pellets, 1.0f, 32.0f, PROJECTILE},
    {"spread", &WeaponDef::spread, 0.0f, 45.0f, PROJECTILE},
    {"splashRadius", &WeaponDef::splashRadius, 0.0f, 50.0f, PROJECTILE},
    {"splashDamage", &WeaponDef::splashDamage, 0.0f, 10000.0f, PROJECTILE},
    {"explodeOnExpire", &WeaponDef::explodeOnExpire, 0.0f, 1.0f, PROJECTILE},
    {"homing", &WeaponDef::homing, 0.0f, 720.0f, PROJECTILE},
    {"lockRange", &WeaponDef::lockRange, 0.0f, 1000.0f, PROJECTILE},
    {"lockCone", &WeaponDef::lockCone, 0.0f, 180.0f, PROJECTILE},
    {"range", &WeaponDef::range, 1.0f, 1000.0f, HITSCAN},
    {"designate", &WeaponDef::designate, 0.0f, 60.0f, HITSCAN},
    {"heal", &WeaponDef::heal, 0.0f, 10000.0f, HITSCAN | AREA},
    {"arc", &WeaponDef::arc, 1.0f, 360.0f, SHIELD},
    {"areaRadius", &WeaponDef::areaRadius, 0.0f, 100.0f, AREA},
};

} // namespace

std::vector<WeaponOverride> ParseWeaponOverrides(const Json& json)
{
    if (!json.is_object())
    {
        throw std::runtime_error("weapons must be an object of weapon ids");
    }
    std::vector<WeaponOverride> overrides;
    for (const auto& [weapon, fields] : json.items())
    {
        if (!fields.is_object())
        {
            throw std::runtime_error("weapon '" + weapon + "' must be an object of values");
        }
        for (const auto& [field, value] : fields.items())
        {
            // A switch takes true or false, everything else a number.
            if (!value.is_number() && !value.is_boolean())
            {
                throw std::runtime_error("weapon '" + weapon + "': " + field + " can't be changed, or isn't a number");
            }
            if (value.is_boolean() != (field == "explodeOnExpire"))
            {
                throw std::runtime_error("weapon '" + weapon + "': " + field +
                                         (value.is_boolean() ? " must be a number" : " must be true or false"));
            }
            overrides.push_back(
                {weapon, field, value.is_boolean() ? (value.get<bool>() ? 1.0f : 0.0f) : value.get<float>()});
        }
    }
    return overrides;
}

std::string ApplyWeaponOverrides(Defs& defs, std::span<const WeaponOverride> overrides)
{
    for (const WeaponOverride& o : overrides)
    {
        const auto weapon = defs.weapons.find(o.weapon);
        if (weapon == defs.weapons.end())
        {
            return "unknown weapon '" + o.weapon + "'";
        }
        const std::string where = "weapon '" + o.weapon + "': ";
        const auto field = std::find_if(std::begin(FIELDS), std::end(FIELDS),
                                        [&](const Field& f)
                                        {
                                            return o.field == f.name;
                                        });
        if (field == std::end(FIELDS))
        {
            return where + "'" + o.field + "' isn't a value a room can change";
        }
        WeaponDef& def = weapon->second;
        if ((field->types & Bit(def.type)) == 0)
        {
            return where + o.field + " does nothing on this type of weapon";
        }
        if (!(o.value >= field->min && o.value <= field->max)) // NaN fails too
        {
            return where + std::format("{} must be {} to {}", o.field, field->min, field->max);
        }
        if (!std::holds_alternative<float WeaponDef::*>(field->member) && o.value != std::floor(o.value))
        {
            return where + o.field + " must be a whole number";
        }
        std::visit(
            [&]<class T>(T WeaponDef::*member)
            {
                def.*member = static_cast<T>(o.value);
            },
            field->member);
    }
    return {};
}

} // namespace tg::sim
