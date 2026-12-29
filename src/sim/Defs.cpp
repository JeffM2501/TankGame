#include "sim/Defs.h"

#include "core/Json.h"
#include "script/Program.h"
#include "sim/Map.h"
#include "sim/ModelSetup.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <format>
#include <set>
#include <stdexcept>

namespace tg::sim
{

Defs& Defs::operator=(const Defs& other)
{
    if (this != &other)
    {
        chassis = other.chassis;
        setupFiles = other.setupFiles;
        weapons = other.weapons;
        accessories = other.accessories;
        defaultLoadouts = other.defaultLoadouts;
        presets = other.presets;
        visuals = other.visuals;
        movement = other.movement;
        pickups = other.pickups;
        match = other.match;
        modeScripts = other.modeScripts;
        Reindex(); // the lists point into our own maps
    }
    return *this;
}

void Defs::Reindex()
{
    weaponList.clear();
    for (auto& [id, w] : weapons)
    {
        w.index = static_cast<std::uint16_t>(weaponList.size());
        weaponList.push_back(&w);
    }
    accessoryList.clear();
    for (auto& [id, a] : accessories)
    {
        a.index = static_cast<std::uint16_t>(accessoryList.size());
        accessoryList.push_back(&a);
    }
}

const ChassisDef* Defs::FindChassis(const std::string& id) const
{
    const auto it = chassis.find(id);
    return it == chassis.end() ? nullptr : &it->second;
}

const WeaponDef* Defs::FindWeapon(const std::string& id) const
{
    const auto it = weapons.find(id);
    return it == weapons.end() ? nullptr : &it->second;
}

const AccessoryDef* Defs::FindAccessory(const std::string& id) const
{
    const auto it = accessories.find(id);
    return it == accessories.end() ? nullptr : &it->second;
}

const WeaponDef* Defs::WeaponByIndex(std::size_t index) const
{
    return index < weaponList.size() ? weaponList[index] : nullptr;
}

Loadout Defs::DefaultLoadout(const std::string& chassisId) const
{
    if (const auto it = defaultLoadouts.find(chassisId); it != defaultLoadouts.end())
    {
        return it->second;
    }
    Loadout l;
    l.chassis = chassisId;
    for (const auto& [id, w] : weapons)
    {
        const auto slot = w.slots.find(chassisId);
        if (slot != w.slots.end() && slot->second == WeaponSlot::MAIN && l.main.empty())
        {
            l.main = id;
        }
    }
    return l;
}

std::string ValidateLoadout(const Defs& defs, const Loadout& l)
{
    const ChassisDef* chassis = defs.FindChassis(l.chassis);
    if (!chassis)
    {
        return "unknown chassis '" + l.chassis + "'";
    }

    auto checkWeapon = [&](const std::string& id, WeaponSlot slot, const char* what) -> std::string
    {
        const WeaponDef* w = defs.FindWeapon(id);
        if (!w)
        {
            return std::string("unknown ") + what + " weapon '" + id + "'";
        }
        const auto it = w->slots.find(l.chassis);
        if (it == w->slots.end() || it->second != slot)
        {
            return w->name + " can't be the " + what + " weapon on a " + l.chassis + " chassis";
        }
        return {};
    };
    if (l.main.empty())
    {
        return "a main weapon is required";
    }
    if (auto e = checkWeapon(l.main, WeaponSlot::MAIN, "main"); !e.empty())
    {
        return e;
    }
    if (!l.alt.empty())
    {
        if (auto e = checkWeapon(l.alt, WeaponSlot::ALT, "alternate"); !e.empty())
        {
            return e;
        }
    }

    std::set<std::string> seen;
    for (const std::string& id : l.passives)
    {
        const AccessoryDef* a = defs.FindAccessory(id);
        if (!a)
        {
            return "unknown accessory '" + id + "'";
        }
        if (a->slot != AccessorySlot::PASSIVE)
        {
            return a->name + " is not a passive accessory";
        }
        if (!seen.insert(id).second)
        {
            return a->name + " is fitted twice";
        }
    }
    int actives = 0;
    if (!l.active.empty())
    {
        const AccessoryDef* a = defs.FindAccessory(l.active);
        if (!a)
        {
            return "unknown accessory '" + l.active + "'";
        }
        if (a->slot != AccessorySlot::ACTIVE)
        {
            return a->name + " is not an active accessory";
        }
        actives = 1;
    }
    const int passives = static_cast<int>(l.passives.size());
    const int flexNeeded = std::max(0, passives - chassis->passiveSlots) + std::max(0, actives - chassis->activeSlots);
    if (flexNeeded > chassis->flexSlots)
    {
        return "too many accessories for a " + l.chassis + " chassis";
    }
    return {};
}

namespace
{

ChassisDef ParseChassis(const std::string& id, const Json& j)
{
    ChassisDef d;
    d.id = id;
    d.topSpeed = j.at("topSpeed").get<float>();
    d.reverseFactor = JsonGetOr(j, "reverseFactor", d.reverseFactor);
    d.turnRate = j.at("turnRate").get<float>();
    d.capacitor = j.at("capacitor").get<float>();
    d.recharge = j.at("recharge").get<float>();
    d.hitPoints = j.at("hitPoints").get<float>();
    d.respawnTime = j.at("respawnTime").get<float>();
    d.passiveSlots = JsonGetOr(j, "passiveSlots", 0);
    d.activeSlots = JsonGetOr(j, "activeSlots", 0);
    d.flexSlots = JsonGetOr(j, "flexSlots", 0);
    d.hitbox = j.at("hitbox").get<glm::vec3>();
    d.collisionRadius = j.at("collisionRadius").get<float>();
    d.turretPivot = JsonGetOr(j, "turretPivot", d.turretPivot); // the model's sidecar may set these (LoadDefs)
    d.muzzleLength = JsonGetOr(j, "muzzleLength", d.muzzleLength);
    return d;
}

template <class E>
E ParseEnum(const Json& j, const char* key, std::initializer_list<std::pair<const char*, E>> values, E fallback)
{
    const auto it = j.find(key);
    if (it == j.end())
    {
        return fallback;
    }
    const std::string s = it->get<std::string>();
    for (const auto& [name, value] : values)
    {
        if (s == name)
        {
            return value;
        }
    }
    throw std::runtime_error(std::string("bad ") + key + " '" + s + "'");
}

WeaponDef ParseWeapon(const std::string& id, const Json& j)
{
    WeaponDef d;
    d.id = id;
    d.name = JsonGetOr<std::string>(j, "name", id);
    d.type = ParseEnum(j, "type",
                       {{"projectile", WeaponType::PROJECTILE},
                        {"hitscan", WeaponType::HITSCAN},
                        {"shield", WeaponType::SHIELD},
                        {"area", WeaponType::AREA}},
                       WeaponType::PROJECTILE);
    for (const auto& [chassis, slot] : j.at("slots").items())
    {
        const std::string s = slot.get<std::string>();
        if (s != "main" && s != "alt")
        {
            throw std::runtime_error("slot for '" + chassis + "' must be main or alt");
        }
        d.slots[chassis] = s == "main" ? WeaponSlot::MAIN : WeaponSlot::ALT;
    }
    d.chargeCost = j.at("chargeCost").get<float>();
    d.specialAmmo = JsonGetOr(j, "specialAmmo", 0);
    d.cooldown = j.at("cooldown").get<float>();
    d.damage = JsonGetOr(j, "damage", d.damage);
    d.speed = JsonGetOr(j, "speed", d.speed);
    d.lifetime = JsonGetOr(j, "lifetime", d.lifetime);
    d.radius = JsonGetOr(j, "radius", d.radius);
    d.gravity = JsonGetOr(j, "gravity", d.gravity);
    d.pellets = std::max(1, JsonGetOr(j, "pellets", d.pellets));
    d.spread = JsonGetOr(j, "spread", d.spread);
    d.splashRadius = JsonGetOr(j, "splashRadius", d.splashRadius);
    d.splashDamage = JsonGetOr(j, "splashDamage", d.splashDamage);
    d.explodeOnExpire = JsonGetOr(j, "explodeOnExpire", d.explodeOnExpire);
    d.homing = JsonGetOr(j, "homing", d.homing);
    d.lock = ParseEnum(j, "lock", {{"designated", LockMode::DESIGNATED}, {"any", LockMode::ANY}}, LockMode::NONE);
    d.lockRange = JsonGetOr(j, "lockRange", d.lockRange);
    d.lockCone = JsonGetOr(j, "lockCone", d.lockCone);
    d.range = JsonGetOr(j, "range", d.range);
    d.designate = JsonGetOr(j, "designate", d.designate);
    if (j.contains("casing"))
    {
        const Json& c = j.at("casing");
        d.casingSize = JsonGetOr(c, "size", 0.22f);
        d.casingColor = JsonGetOr(c, "color", d.casingColor);
        d.casingMetal = JsonGetOr(c, "metal", d.casingMetal);
        if (d.casingSize <= 0.0f)
        {
            throw std::runtime_error("casing size must be above 0");
        }
    }
    d.heal = JsonGetOr(j, "heal", d.heal);
    d.arc = JsonGetOr(j, "arc", d.arc);
    d.areaRadius = JsonGetOr(j, "areaRadius", d.areaRadius);
    d.color = JsonGetOr(j, "color", d.color);
    return d;
}

AccessoryDef ParseAccessory(const std::string& id, const Json& j)
{
    AccessoryDef d;
    d.id = id;
    d.name = JsonGetOr<std::string>(j, "name", id);
    d.slot = ParseEnum(j, "slot", {{"passive", AccessorySlot::PASSIVE}, {"active", AccessorySlot::ACTIVE}},
                       AccessorySlot::PASSIVE);
    d.effect = ParseEnum(j, "effect",
                         {{"shield", AccessoryEffect::SHIELD},
                          {"turbo", AccessoryEffect::TURBO},
                          {"jumpjets", AccessoryEffect::JUMP_JETS},
                          {"sensors", AccessoryEffect::SENSORS},
                          {"zoom", AccessoryEffect::ZOOM},
                          {"jamming", AccessoryEffect::JAMMING},
                          {"drone", AccessoryEffect::DRONE}},
                         AccessoryEffect::NONE);
    if ((d.slot == AccessorySlot::ACTIVE) != (d.effect != AccessoryEffect::NONE))
    {
        throw std::runtime_error("active accessories need an effect (and passive ones none)");
    }
    d.speedMultiplier = JsonGetOr(j, "speedMultiplier", d.speedMultiplier);
    d.capacitorMultiplier = JsonGetOr(j, "capacitorMultiplier", d.capacitorMultiplier);
    d.rechargeMultiplier = JsonGetOr(j, "rechargeMultiplier", d.rechargeMultiplier);
    d.hitPointsMultiplier = JsonGetOr(j, "hitPointsMultiplier", d.hitPointsMultiplier);
    d.ammoMultiplier = JsonGetOr(j, "ammoMultiplier", d.ammoMultiplier);
    d.pickupRadiusMultiplier = JsonGetOr(j, "pickupRadiusMultiplier", d.pickupRadiusMultiplier);
    d.drain = JsonGetOr(j, "drain", d.drain);
    d.activationCost = JsonGetOr(j, "activationCost", d.activationCost);
    d.cooldown = JsonGetOr(j, "cooldown", d.cooldown);
    d.thrust = JsonGetOr(j, "thrust", d.thrust);
    d.maxRiseSpeed = JsonGetOr(j, "maxRiseSpeed", d.maxRiseSpeed);
    d.radius = JsonGetOr(j, "radius", d.radius);
    d.damageMultiplier = JsonGetOr(j, "damageMultiplier", d.damageMultiplier);
    d.fovMultiplier = JsonGetOr(j, "fovMultiplier", d.fovMultiplier);
    d.lifetime = JsonGetOr(j, "lifetime", d.lifetime);
    d.hitPoints = JsonGetOr(j, "hitPoints", d.hitPoints);
    d.range = JsonGetOr(j, "range", d.range);
    d.weapon = JsonGetOr<std::string>(j, "weapon", "");
    return d;
}

Loadout ParseLoadout(const Json& j, std::string chassis)
{
    Loadout l;
    l.chassis = JsonGetOr(j, "chassis", std::move(chassis));
    l.main = j.at("main").get<std::string>();
    l.alt = JsonGetOr<std::string>(j, "alt", "");
    l.passives = JsonGetOr(j, "passives", std::vector<std::string>{});
    l.active = JsonGetOr<std::string>(j, "active", "");
    return l;
}

TankVisuals ParseVisuals(const Json& j, std::string& current)
{
    TankVisuals v;
    auto modelName = [](const Json& e, const char* key)
    {
        std::string name = e.at(key).get<std::string>();
        if (!IsValidPrefabName(name))
        {
            throw std::runtime_error(std::string("invalid ") + key + " '" + name + "'");
        }
        return name;
    };
    for (const auto& [name, e] : j.at("mounts").items())
    {
        current = "visuals: mount '" + name + "'";
        if (!IsValidPointName(name))
        {
            throw std::runtime_error("invalid point name");
        }
        MountDef m;
        const std::string node = e.at("node").get<std::string>();
        m.node = node == "hull"     ? MountNode::HULL
                 : node == "turret" ? MountNode::TURRET
                 : node == "barrel" ? MountNode::BARREL
                                    : throw std::runtime_error("node must be hull, turret or barrel");
        m.scale = JsonGetOr(e, "scale", m.scale);
        if (!(m.scale > 0.0f))
        {
            throw std::runtime_error("scale must be positive");
        }
        v.mounts.emplace(name, m);
    }
    for (const char* weapon : {"main", "alt"})
    {
        if (!v.mounts.contains(weapon))
        {
            throw std::runtime_error(std::string("visuals: no \"") + weapon + "\" mount");
        }
    }
    for (const auto& [id, e] : j.at("chassis").items())
    {
        current = "visuals: chassis '" + id + "'";
        ChassisVisual c;
        c.hull = modelName(e, "hull");
        c.scale = JsonGetOr(e, "scale", c.scale);
        c.yaw = JsonGetOr(e, "yaw", c.yaw);
        if (!(c.scale > 0.0f))
        {
            throw std::runtime_error("scale must be positive");
        }
        v.chassis.emplace(id, std::move(c));
    }
    auto parts = [&](const char* group, std::map<std::string, PartVisual>& out, bool accessory)
    {
        for (const auto& [id, e] : j.at(group).items())
        {
            current = std::string("visuals: ") + group + " '" + id + "'";
            PartVisual p;
            p.model = modelName(e, "part");
            p.scale = JsonGetOr(e, "scale", p.scale);
            if (!(p.scale > 0.0f))
            {
                throw std::runtime_error("scale must be positive");
            }
            if (accessory)
            {
                if (const auto ex = e.find("exhausts"); ex != e.end())
                {
                    for (const Json& x : *ex)
                    {
                        PartExhaust exhaust;
                        exhaust.at = x.at("at").get<glm::vec3>();
                        if (x.contains("dir"))
                        {
                            exhaust.dir = x.at("dir").get<glm::vec3>();
                        }
                        if (!(glm::length(exhaust.dir) > 1e-4f))
                        {
                            throw std::runtime_error("exhaust dir must not be zero");
                        }
                        exhaust.dir = glm::normalize(exhaust.dir);
                        exhaust.mount = JsonGetOr<std::string>(x, "mount", "");
                        if (!exhaust.mount.empty())
                        {
                            const auto m = v.mounts.find(exhaust.mount);
                            if (m == v.mounts.end())
                            {
                                throw std::runtime_error("exhaust on unknown mount '" + exhaust.mount + "'");
                            }
                            if (m->second.node != MountNode::HULL)
                            {
                                throw std::runtime_error("exhaust mount '" + exhaust.mount + "' must be on the hull");
                            }
                        }
                        p.exhausts.push_back(exhaust);
                    }
                }
                p.mounts = e.at("mounts").get<std::vector<std::string>>();
                if (p.mounts.empty())
                {
                    throw std::runtime_error("no mounts");
                }
                for (const std::string& m : p.mounts)
                {
                    if (!v.mounts.contains(m) || m == "main" || m == "alt")
                    {
                        throw std::runtime_error("unknown mount '" + m + "'");
                    }
                }
            }
            out.emplace(id, std::move(p));
        }
    };
    parts("weapons", v.weapons, false);
    parts("accessories", v.accessories, true);
    if (j.contains("pickups"))
    {
        for (const auto& [type, e] : j.at("pickups").items())
        {
            current = "visuals: pickup '" + type + "'";
            if (type != "armor" && type != "ammo")
            {
                throw std::runtime_error("pickup type must be armor or ammo");
            }
            PartVisual p;
            p.model = modelName(e, "model");
            p.scale = JsonGetOr(e, "scale", p.scale);
            if (!(p.scale > 0.0f))
            {
                throw std::runtime_error("scale must be positive");
            }
            v.pickups.emplace(type, std::move(p));
        }
    }
    auto model = [&](const Json& e)
    {
        PartVisual p;
        p.model = modelName(e, "model");
        p.scale = JsonGetOr(e, "scale", p.scale);
        if (!(p.scale > 0.0f))
        {
            throw std::runtime_error("scale must be positive");
        }
        return p;
    };
    if (j.contains("projectiles"))
    {
        for (const auto& [weapon, e] : j.at("projectiles").items())
        {
            current = "visuals: projectile '" + weapon + "'";
            PartVisual p = model(e);
            if (e.contains("trail"))
            {
                const Json& t = e.at("trail");
                p.trail.on = true;
                p.trail.at = JsonGetOr(t, "at", p.trail.at);
                p.trail.color = JsonGetOr(t, "color", p.trail.color);
                p.trail.scale = JsonGetOr(t, "scale", p.trail.scale);
                if (!(p.trail.scale > 0.0f))
                {
                    throw std::runtime_error("trail scale must be positive");
                }
            }
            v.projectiles.emplace(weapon, std::move(p));
        }
    }
    for (const auto& [key, out] :
         {std::pair<const char*, PartVisual*>{"drone", &v.drone}, {"flag", &v.flag}, {"marker", &v.marker}})
    {
        if (j.contains(key))
        {
            current = std::string("visuals: ") + key;
            *out = model(j.at(key));
        }
    }
    return v;
}

} // namespace

MapMaterials ParseMapMaterials(const Json& j, const std::filesystem::path& dataDir, std::string& current)
{
    MapMaterials out;
    out.fallback = j.at("fallback").get<std::string>();
    auto texture = [&](const Json& t, const char* key)
    {
        std::string name = JsonGetOr<std::string>(t, key, "");
        if (name.empty())
        {
            return name;
        }
        if (!IsValidPrefabName(name))
        {
            throw std::runtime_error(std::string("invalid ") + key + " texture '" + name + "'");
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(dataDir / "textures" / (name + ".png"), ec))
        {
            throw std::runtime_error(std::string("no texture '") + name + "' (data/textures/" + name + ".png)");
        }
        return name;
    };
    for (const auto& [name, e] : j.at("materials").items())
    {
        current = "materials: '" + name + "'";
        MapMaterialDef m;
        if (e.contains("color"))
        {
            const auto c = e.at("color").get<std::vector<float>>();
            if (c.size() != 3)
            {
                throw std::runtime_error("color must be [r, g, b]");
            }
            m.color = {c[0], c[1], c[2]};
        }
        m.grid = JsonGetOr(e, "grid", m.grid);
        m.metallic = JsonGetOr(e, "metallic", m.metallic);
        m.roughness = JsonGetOr(e, "roughness", m.roughness);
        if (m.grid < 0.0f || m.metallic < 0.0f || m.metallic > 1.0f || m.roughness < 0.0f || m.roughness > 1.0f)
        {
            throw std::runtime_error("grid must be 0 or more, metallic and roughness 0-1");
        }
        if (e.contains("textures"))
        {
            const Json& t = e.at("textures");
            m.albedo = texture(t, "albedo");
            m.normal = texture(t, "normal");
            m.roughnessMap = texture(t, "roughness");
            m.metallicMap = texture(t, "metallic");
            const std::string mapping = JsonGetOr<std::string>(t, "mapping", "tile");
            if (mapping != "tile" && mapping != "face")
            {
                throw std::runtime_error("mapping must be tile or face");
            }
            m.faceMapped = mapping == "face";
            m.tile = JsonGetOr(t, "tile", m.tile);
            if (!(m.tile > 0.0f))
            {
                throw std::runtime_error("tile must be positive");
            }
        }
        out.materials.emplace(name, std::move(m));
    }
    current = "materials";
    for (const std::string& needed : {out.fallback, std::string("ground"), std::string("target")})
    {
        if (!out.materials.contains(needed))
        {
            throw std::runtime_error("no material '" + needed + "'");
        }
    }
    return out;
}

std::string WriteMapMaterials(const MapMaterials& materials)
{
    const auto num = [](float v)
    {
        return std::format("{}", v);
    };
    const auto str = [](const std::string& s)
    {
        return Json(s).dump();
    };
    std::string out = "// How map shapes look (sim/MapMaterials.h). A shape's \"material\" names one of\n"
                      "// these; a name that isn't here looks like the \"fallback\". \"ground\" is the\n"
                      "// ground and \"target\" is what shooting targets look like. Materials only\n"
                      "// change how things are drawn. The editor's Materials panel edits this file.\n"
                      "//\n"
                      "//   \"color\":     [r, g, b], a display (sRGB) colour, 0-1; it multiplies the\n"
                      "//                albedo texture (default white)\n"
                      "//   \"grid\":      metres between grid lines, drawn without textures (0: none)\n"
                      "//   \"metallic\", \"roughness\": 0-1 (defaults 0 and 1); they multiply the\n"
                      "//                metallic and roughness textures\n"
                      "//   \"textures\":  { \"albedo\", \"normal\", \"roughness\", \"metallic\": names under\n"
                      "//                data/textures without \".png\" (each optional);\n"
                      "//                \"mapping\": \"tile\" (default: repeats every \"tile\" metres, in\n"
                      "//                world space, so any size of shape looks right) or \"face\"\n"
                      "//                (stretches once across each face of the shape) }\n"
                      "//\n"
                      "{\n"
                      "  \"fallback\": " +
                      str(materials.fallback) +
                      ",\n"
                      "  \"materials\": {\n";
    const MapMaterialDef plain;
    std::size_t left = materials.materials.size();
    for (const auto& [name, m] : materials.materials)
    {
        std::vector<std::string> fields;
        if (m.color != plain.color)
        {
            fields.push_back("\"color\": [" + num(m.color.x) + ", " + num(m.color.y) + ", " + num(m.color.z) + "]");
        }
        if (m.grid != plain.grid && !m.Textured())
        {
            fields.push_back("\"grid\": " + num(m.grid));
        }
        if (m.metallic != plain.metallic)
        {
            fields.push_back("\"metallic\": " + num(m.metallic));
        }
        if (m.roughness != plain.roughness)
        {
            fields.push_back("\"roughness\": " + num(m.roughness));
        }
        if (m.Textured())
        {
            std::vector<std::string> t;
            for (const auto& [key, value] : {std::pair<const char*, const std::string*>{"albedo", &m.albedo},
                                             {"normal", &m.normal},
                                             {"roughness", &m.roughnessMap},
                                             {"metallic", &m.metallicMap}})
            {
                if (!value->empty())
                {
                    t.push_back(std::string("\"") + key + "\": " + str(*value));
                }
            }
            if (m.faceMapped)
            {
                t.push_back("\"mapping\": \"face\"");
            }
            else if (m.tile != plain.tile)
            {
                t.push_back("\"tile\": " + num(m.tile));
            }
            std::string joined;
            for (std::size_t i = 0; i < t.size(); ++i)
            {
                joined += (i == 0 ? "" : i % 2 == 0 ? ",\n      " : ", ") + t[i];
            }
            fields.push_back("\"textures\": {\n      " + joined + " }");
        }
        out += "    " + str(name) + ": {";
        for (std::size_t i = 0; i < fields.size(); ++i)
        {
            out += (i == 0 ? " " : ", ") + fields[i];
        }
        out += fields.empty() ? "}" : " }";
        out += --left > 0 ? ",\n" : "\n";
    }
    out += "  }\n}\n";
    return out;
}

const MapMaterialDef& MapMaterials::Find(const std::string& name) const
{
    static const MapMaterialDef PLAIN{glm::vec3(0.66f, 0.55f, 0.40f), 1.0f}; // with no defs loaded
    if (const auto it = materials.find(name); it != materials.end())
    {
        return it->second;
    }
    const auto it = materials.find(fallback);
    return it != materials.end() ? it->second : PLAIN;
}

const std::vector<std::filesystem::path>& DefsFiles()
{
    static const std::vector<std::filesystem::path> files = {
        "defs/chassis.json",  "defs/weapons.json", "defs/accessories.json", "defs/loadouts.json",
        "defs/movement.json", "defs/modes.json",   "defs/visuals.json",     "defs/materials.json",
    };
    return files;
}

const char* ModeId(GameMode mode)
{
    switch (mode)
    {
    case GameMode::FREE_FOR_ALL:
        return "ffa";
    case GameMode::TEAM_DEATHMATCH:
        return "tdm";
    case GameMode::CAPTURE_THE_FLAG:
        return "ctf";
    case GameMode::LOBBY:
        return "lobby";
    }
    return "?";
}

const char* ModeName(GameMode mode)
{
    switch (mode)
    {
    case GameMode::FREE_FOR_ALL:
        return "Free-for-all";
    case GameMode::TEAM_DEATHMATCH:
        return "Team deathmatch";
    case GameMode::CAPTURE_THE_FLAG:
        return "Capture the flag";
    case GameMode::LOBBY:
        return "Lobby";
    }
    return "?";
}

std::optional<GameMode> ParseMode(const std::string& id)
{
    for (int i = 0; i < GAME_MODE_COUNT; ++i)
    {
        if (id == ModeId(static_cast<GameMode>(i)))
        {
            return static_cast<GameMode>(i);
        }
    }
    return std::nullopt;
}

const char* TeamName(int team)
{
    static const char* const names[MAX_TEAMS] = {"Red", "Blue", "Green", "Yellow"};
    return team >= 0 && team < MAX_TEAMS ? names[team] : "?";
}

std::optional<Defs> LoadDefs(const std::filesystem::path& dataDir, std::string* error)
{
    std::vector<Json> files;
    for (const auto& file : DefsFiles())
    {
        auto json = LoadJsonFile(dataDir / file, error);
        if (!json)
        {
            return std::nullopt;
        }
        files.push_back(std::move(*json));
    }
    const Json& chassisJson = files[0];
    const Json& weaponsJson = files[1];
    const Json& accessoriesJson = files[2];
    const Json& loadoutsJson = files[3];
    const Json& movementJson = files[4];
    const Json& modesJson = files[5];
    const Json& visualsJson = files[6];
    const Json& materialsJson = files[7];

    Defs defs;
    std::string current;
    try
    {
        defs.visuals = ParseVisuals(visualsJson, current);
        defs.materials = ParseMapMaterials(materialsJson, dataDir, current);
        for (const auto& [id, j] : chassisJson.at("chassis").items())
        {
            current = "chassis '" + id + "'";
            ChassisDef chassis = ParseChassis(id, j);
            const auto visual = defs.visuals.chassis.find(id);
            if (visual == defs.visuals.chassis.end())
            {
                throw std::runtime_error("no visual (defs/visuals.json)");
            }
            ChassisVisual& look = visual->second;
            chassis.model = "models/" + look.hull + ".glb";
            // The turret pivot and muzzle: from the model's sidecar points, else the JSON.
            const ModelPoint* turret = nullptr;
            const ModelPoint* muzzle = nullptr;
            std::optional<ModelSetup> setup;
            {
                std::string why;
                setup = LoadModelSetup(dataDir / chassis.model, &why);
                if (!setup)
                {
                    throw std::runtime_error(why);
                }
                const std::filesystem::path sidecar = ModelSetupFile(chassis.model);
                std::error_code ec;
                if (std::filesystem::exists(dataDir / sidecar, ec))
                {
                    defs.setupFiles.push_back(sidecar);
                }
                turret = setup->FindPoint("turret");
                muzzle = setup->FindPoint("muzzle");
            }
            // The mount points, in kit space (a mount the sidecar lacks holds no part).
            for (const auto& [mount, def] : defs.visuals.mounts)
            {
                if (const ModelPoint* p = setup->FindPoint(mount))
                {
                    look.points[mount] = p->position;
                }
            }
            look.treads = setup->treads;
            look.wheels = setup->wheels;
            if (turret)
            {
                chassis.turretPivot = look.ToTank(turret->position);
            }
            else if (!j.contains("turretPivot"))
            {
                throw std::runtime_error("no turretPivot (nor a \"turret\" point in its model's sidecar)");
            }
            if (muzzle && turret)
            {
                chassis.muzzleLength = glm::length(look.ToTank(muzzle->position) - look.ToTank(turret->position));
            }
            else if (muzzle)
            {
                throw std::runtime_error("its model's sidecar has a \"muzzle\" point but no \"turret\" point");
            }
            else if (!j.contains("muzzleLength"))
            {
                throw std::runtime_error(
                    "no muzzleLength (nor \"turret\" and \"muzzle\" points in its model's sidecar)");
            }
            if (!(chassis.muzzleLength > 0.0f) || chassis.muzzleLength > 20.0f)
            {
                throw std::runtime_error("the muzzle must be 0-20 m from the turret pivot");
            }
            // The pivots the turret turns and the main weapon pitches about, in kit space.
            look.turretPivot = look.ToKit(chassis.turretPivot);
            const auto main = look.points.find("main");
            look.barrelPivot = main != look.points.end() ? main->second : look.turretPivot;
            defs.chassis.emplace(id, std::move(chassis));
        }
        for (const auto& [id, j] : weaponsJson.at("weapons").items())
        {
            current = "weapon '" + id + "'";
            defs.weapons.emplace(id, ParseWeapon(id, j));
        }
        for (const auto& [id, j] : accessoriesJson.at("accessories").items())
        {
            current = "accessory '" + id + "'";
            defs.accessories.emplace(id, ParseAccessory(id, j));
        }
        defs.Reindex();

        current = "movement";
        defs.movement.gravity = movementJson.at("gravity").get<float>();
        defs.movement.stepHeight = movementJson.at("stepHeight").get<float>();
        defs.movement.maxSlope = JsonGetOr(movementJson, "maxSlope", defs.movement.maxSlope);
        if (const auto p = movementJson.find("pickups"); p != movementJson.end())
        {
            PickupRules& r = defs.pickups;
            r.radius = JsonGetOr(*p, "radius", r.radius);
            r.dropLifetime = JsonGetOr(*p, "dropLifetime", r.dropLifetime);
            if (const auto a = p->find("armor"); a != p->end())
            {
                r.armorDropChance = JsonGetOr(*a, "dropChance", r.armorDropChance);
                r.armorAmount = JsonGetOr(*a, "amount", r.armorAmount);
            }
            if (const auto a = p->find("ammo"); a != p->end())
            {
                r.ammoDropChance = JsonGetOr(*a, "dropChance", r.ammoDropChance);
                r.ammoAmount = JsonGetOr(*a, "amount", r.ammoAmount);
            }
        }

        current = "modes";
        MatchRules& m = defs.match;
        m.intermission = JsonGetOr(modesJson, "intermission", m.intermission);
        if (const auto c = modesJson.find("ctf"); c != modesJson.end())
        {
            m.flagRadius = JsonGetOr(*c, "flagRadius", m.flagRadius);
        }
        if (const auto l = modesJson.find("limits"); l != modesJson.end())
        {
            for (const auto& [id, j] : l->items())
            {
                current = "modes: limits '" + id + "'";
                const auto mode = ParseMode(id);
                if (!mode)
                {
                    throw std::runtime_error("unknown mode");
                }
                ModeLimits& limits = m.limits[static_cast<int>(*mode)];
                limits.scoreLimit = JsonGetOr(j, "score", limits.scoreLimit);
                limits.timeLimit = JsonGetOr(j, "minutes", limits.timeLimit / 60.0f) * 60.0f;
            }
        }

        for (const auto& [chassis, j] : loadoutsJson.at("defaults").items())
        {
            current = "default loadout '" + chassis + "'";
            defs.defaultLoadouts[chassis] = ParseLoadout(j, chassis);
        }
        for (const auto& [id, j] : loadoutsJson.at("presets").items())
        {
            current = "preset '" + id + "'";
            LoadoutPreset p{id, JsonGetOr<std::string>(j, "name", id), ParseLoadout(j, "")};
            defs.presets.emplace(id, std::move(p));
        }
    }
    catch (const std::exception& e)
    {
        if (error)
        {
            *error = "defs: " + current + ": " + e.what();
        }
        return std::nullopt;
    }

    // Cross-checks: shipped builds must be legal, drone guns must exist.
    auto fail = [&](const std::string& what) -> std::optional<Defs>
    {
        if (error)
        {
            *error = "defs: " + what;
        }
        return std::nullopt;
    };
    for (const auto& [chassis, l] : defs.defaultLoadouts)
    {
        if (auto e = ValidateLoadout(defs, l); !e.empty())
        {
            return fail("default loadout '" + chassis + "': " + e);
        }
    }
    for (const auto& [id, p] : defs.presets)
    {
        if (auto e = ValidateLoadout(defs, p.loadout); !e.empty())
        {
            return fail("preset '" + id + "': " + e);
        }
    }
    // Every weapon and accessory has a look, and every look is for one.
    for (const auto& [id, w] : defs.weapons)
    {
        if (!defs.visuals.weapons.contains(id))
        {
            return fail("weapon '" + id + "' has no visual (defs/visuals.json)");
        }
    }
    for (const auto& [id, a] : defs.accessories)
    {
        if (!defs.visuals.accessories.contains(id))
        {
            return fail("accessory '" + id + "' has no visual (defs/visuals.json)");
        }
    }
    for (const auto& [id, v] : defs.visuals.chassis)
    {
        if (!defs.chassis.contains(id))
        {
            return fail("visuals: unknown chassis '" + id + "'");
        }
    }
    for (const auto& [id, v] : defs.visuals.weapons)
    {
        if (!defs.weapons.contains(id))
        {
            return fail("visuals: unknown weapon '" + id + "'");
        }
    }
    for (const auto& [id, v] : defs.visuals.accessories)
    {
        if (!defs.accessories.contains(id))
        {
            return fail("visuals: unknown accessory '" + id + "'");
        }
    }
    for (const auto& [id, v] : defs.visuals.projectiles)
    {
        const WeaponDef* w = defs.FindWeapon(id);
        if (!w)
        {
            return fail("visuals: projectile for unknown weapon '" + id + "'");
        }
        if (w->type != WeaponType::PROJECTILE)
        {
            return fail("visuals: projectile for '" + id + "', which doesn't fire projectiles");
        }
    }
    for (const auto& [id, a] : defs.accessories)
    {
        if (a.effect == AccessoryEffect::DRONE && !defs.FindWeapon(a.weapon))
        {
            return fail("accessory '" + id + "': unknown weapon '" + a.weapon + "'");
        }
    }
    // The modes' rules, as scripts.
    script::CheckOptions check;
    check.imports = script::ImportsFrom(dataDir);
    for (int mode = 0; mode < GAME_MODE_COUNT; ++mode)
    {
        const auto file = script::ScriptPath(dataDir, std::string("modes/") + ModeId(static_cast<GameMode>(mode)));
        script::CompileResult compiled = script::CompileFile(file, {}, check);
        if (!compiled.program)
        {
            std::string why = "mode script " + file.generic_string() + ":";
            for (std::size_t i = 0; i < compiled.diagnostics.size() && i < 10; ++i)
            {
                why += "\n  " + compiled.diagnostics[i].Text();
            }
            return fail(why);
        }
        defs.modeScripts[static_cast<std::size_t>(mode)] =
            std::make_shared<const script::Program>(std::move(*compiled.program));
    }
    return defs;
}

} // namespace tg::sim
