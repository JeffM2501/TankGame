#include "sim/Defs.h"

#include "core/Json.h"

namespace tg::sim {

const ChassisDef* Defs::findChassis(const std::string& id) const
{
    const auto it = chassis.find(id);
    return it == chassis.end() ? nullptr : &it->second;
}

const WeaponDef* Defs::findWeapon(const std::string& id) const
{
    const auto it = weapons.find(id);
    return it == weapons.end() ? nullptr : &it->second;
}

namespace {

ChassisDef parseChassis(const std::string& id, const Json& j)
{
    ChassisDef d;
    d.id = id;
    d.topSpeed = j.at("topSpeed").get<float>();
    d.reverseFactor = jsonGetOr(j, "reverseFactor", d.reverseFactor);
    d.turnRate = j.at("turnRate").get<float>();
    d.capacitor = j.at("capacitor").get<float>();
    d.recharge = j.at("recharge").get<float>();
    d.hitPoints = j.at("hitPoints").get<float>();
    d.respawnTime = j.at("respawnTime").get<float>();
    d.passiveSlots = jsonGetOr(j, "passiveSlots", 0);
    d.activeSlots = jsonGetOr(j, "activeSlots", 0);
    d.flexSlots = jsonGetOr(j, "flexSlots", 0);
    d.hitbox = j.at("hitbox").get<glm::vec3>();
    d.collisionRadius = j.at("collisionRadius").get<float>();
    d.turretPivot = j.at("turretPivot").get<glm::vec3>();
    d.muzzleLength = j.at("muzzleLength").get<float>();
    d.model = jsonGetOr<std::string>(j, "model", "");
    return d;
}

WeaponDef parseWeapon(const std::string& id, const Json& j)
{
    WeaponDef d;
    d.id = id;
    d.chargeCost = j.at("chargeCost").get<float>();
    d.specialAmmo = jsonGetOr(j, "specialAmmo", 0);
    d.damage = j.at("damage").get<float>();
    d.projectileSpeed = j.at("projectileSpeed").get<float>();
    d.lifetime = j.at("lifetime").get<float>();
    d.cooldown = j.at("cooldown").get<float>();
    d.projectileRadius = jsonGetOr(j, "projectileRadius", d.projectileRadius);
    return d;
}

} // namespace

std::optional<Defs> loadDefs(const std::filesystem::path& dataDir, std::string* error)
{
    const auto defsDir = dataDir / "defs";
    const auto chassisJson = loadJsonFile(defsDir / "chassis.json", error);
    const auto weaponsJson = chassisJson ? loadJsonFile(defsDir / "weapons.json", error) : std::nullopt;
    const auto movementJson = weaponsJson ? loadJsonFile(defsDir / "movement.json", error) : std::nullopt;
    if (!movementJson)
        return std::nullopt;

    Defs defs;
    std::string current;
    try {
        for (const auto& [id, j] : chassisJson->at("chassis").items()) {
            current = "chassis '" + id + "'";
            defs.chassis.emplace(id, parseChassis(id, j));
        }
        for (const auto& [id, j] : weaponsJson->at("weapons").items()) {
            current = "weapon '" + id + "'";
            defs.weapons.emplace(id, parseWeapon(id, j));
        }
        current = "movement";
        defs.movement.gravity = movementJson->at("gravity").get<float>();
        defs.movement.jumpSpeed = movementJson->at("jumpSpeed").get<float>();
        defs.movement.stepHeight = movementJson->at("stepHeight").get<float>();
    } catch (const Json::exception& e) {
        if (error)
            *error = "defs: " + current + ": " + e.what();
        return std::nullopt;
    }
    return defs;
}

} // namespace tg::sim
