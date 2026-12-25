#include "sim/Defs.h"

#include "core/Json.h"
#include "script/Program.h"
#include "sim/Map.h"
#include "sim/ModelSetup.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <set>
#include <stdexcept>

namespace tg::sim {

Defs& Defs::operator=(const Defs& other)
{
    if (this != &other) {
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
        reindex(); // the lists point into our own maps
    }
    return *this;
}

void Defs::reindex()
{
    weaponList.clear();
    for (auto& [id, w] : weapons) {
        w.index = static_cast<std::uint16_t>(weaponList.size());
        weaponList.push_back(&w);
    }
    accessoryList.clear();
    for (auto& [id, a] : accessories) {
        a.index = static_cast<std::uint16_t>(accessoryList.size());
        accessoryList.push_back(&a);
    }
}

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

const AccessoryDef* Defs::findAccessory(const std::string& id) const
{
    const auto it = accessories.find(id);
    return it == accessories.end() ? nullptr : &it->second;
}

const WeaponDef* Defs::weaponByIndex(std::size_t index) const
{
    return index < weaponList.size() ? weaponList[index] : nullptr;
}

Loadout Defs::defaultLoadout(const std::string& chassisId) const
{
    if (const auto it = defaultLoadouts.find(chassisId); it != defaultLoadouts.end())
        return it->second;
    Loadout l;
    l.chassis = chassisId;
    for (const auto& [id, w] : weapons) {
        const auto slot = w.slots.find(chassisId);
        if (slot != w.slots.end() && slot->second == WeaponSlot::Main && l.main.empty())
            l.main = id;
    }
    return l;
}

std::string validateLoadout(const Defs& defs, const Loadout& l)
{
    const ChassisDef* chassis = defs.findChassis(l.chassis);
    if (!chassis)
        return "unknown chassis '" + l.chassis + "'";

    auto checkWeapon = [&](const std::string& id, WeaponSlot slot, const char* what) -> std::string {
        const WeaponDef* w = defs.findWeapon(id);
        if (!w)
            return std::string("unknown ") + what + " weapon '" + id + "'";
        const auto it = w->slots.find(l.chassis);
        if (it == w->slots.end() || it->second != slot)
            return w->name + " can't be the " + what + " weapon on a " + l.chassis + " chassis";
        return {};
    };
    if (l.main.empty())
        return "a main weapon is required";
    if (auto e = checkWeapon(l.main, WeaponSlot::Main, "main"); !e.empty())
        return e;
    if (!l.alt.empty())
        if (auto e = checkWeapon(l.alt, WeaponSlot::Alt, "alternate"); !e.empty())
            return e;

    std::set<std::string> seen;
    for (const std::string& id : l.passives) {
        const AccessoryDef* a = defs.findAccessory(id);
        if (!a)
            return "unknown accessory '" + id + "'";
        if (a->slot != AccessorySlot::Passive)
            return a->name + " is not a passive accessory";
        if (!seen.insert(id).second)
            return a->name + " is fitted twice";
    }
    int actives = 0;
    if (!l.active.empty()) {
        const AccessoryDef* a = defs.findAccessory(l.active);
        if (!a)
            return "unknown accessory '" + l.active + "'";
        if (a->slot != AccessorySlot::Active)
            return a->name + " is not an active accessory";
        actives = 1;
    }
    const int passives = static_cast<int>(l.passives.size());
    const int flexNeeded = std::max(0, passives - chassis->passiveSlots) + std::max(0, actives - chassis->activeSlots);
    if (flexNeeded > chassis->flexSlots)
        return "too many accessories for a " + l.chassis + " chassis";
    return {};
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
    d.turretPivot = jsonGetOr(j, "turretPivot", d.turretPivot); // the model's sidecar may set these (loadDefs)
    d.muzzleLength = jsonGetOr(j, "muzzleLength", d.muzzleLength);
    return d;
}

template <class E>
E parseEnum(const Json& j, const char* key, std::initializer_list<std::pair<const char*, E>> values, E fallback)
{
    const auto it = j.find(key);
    if (it == j.end())
        return fallback;
    const std::string s = it->get<std::string>();
    for (const auto& [name, value] : values)
        if (s == name)
            return value;
    throw std::runtime_error(std::string("bad ") + key + " '" + s + "'");
}

WeaponDef parseWeapon(const std::string& id, const Json& j)
{
    WeaponDef d;
    d.id = id;
    d.name = jsonGetOr<std::string>(j, "name", id);
    d.type = parseEnum(j, "type",
                       {{"projectile", WeaponType::Projectile},
                        {"hitscan", WeaponType::Hitscan},
                        {"shield", WeaponType::Shield},
                        {"area", WeaponType::Area}},
                       WeaponType::Projectile);
    for (const auto& [chassis, slot] : j.at("slots").items()) {
        const std::string s = slot.get<std::string>();
        if (s != "main" && s != "alt")
            throw std::runtime_error("slot for '" + chassis + "' must be main or alt");
        d.slots[chassis] = s == "main" ? WeaponSlot::Main : WeaponSlot::Alt;
    }
    d.chargeCost = j.at("chargeCost").get<float>();
    d.specialAmmo = jsonGetOr(j, "specialAmmo", 0);
    d.cooldown = j.at("cooldown").get<float>();
    d.damage = jsonGetOr(j, "damage", d.damage);
    d.speed = jsonGetOr(j, "speed", d.speed);
    d.lifetime = jsonGetOr(j, "lifetime", d.lifetime);
    d.radius = jsonGetOr(j, "radius", d.radius);
    d.gravity = jsonGetOr(j, "gravity", d.gravity);
    d.pellets = std::max(1, jsonGetOr(j, "pellets", d.pellets));
    d.spread = jsonGetOr(j, "spread", d.spread);
    d.splashRadius = jsonGetOr(j, "splashRadius", d.splashRadius);
    d.splashDamage = jsonGetOr(j, "splashDamage", d.splashDamage);
    d.explodeOnExpire = jsonGetOr(j, "explodeOnExpire", d.explodeOnExpire);
    d.homing = jsonGetOr(j, "homing", d.homing);
    d.lock = parseEnum(j, "lock", {{"designated", LockMode::Designated}, {"any", LockMode::Any}}, LockMode::None);
    d.lockRange = jsonGetOr(j, "lockRange", d.lockRange);
    d.lockCone = jsonGetOr(j, "lockCone", d.lockCone);
    d.range = jsonGetOr(j, "range", d.range);
    d.designate = jsonGetOr(j, "designate", d.designate);
    d.heal = jsonGetOr(j, "heal", d.heal);
    d.arc = jsonGetOr(j, "arc", d.arc);
    d.areaRadius = jsonGetOr(j, "areaRadius", d.areaRadius);
    d.color = jsonGetOr(j, "color", d.color);
    return d;
}

AccessoryDef parseAccessory(const std::string& id, const Json& j)
{
    AccessoryDef d;
    d.id = id;
    d.name = jsonGetOr<std::string>(j, "name", id);
    d.slot = parseEnum(j, "slot", {{"passive", AccessorySlot::Passive}, {"active", AccessorySlot::Active}},
                       AccessorySlot::Passive);
    d.effect = parseEnum(j, "effect",
                         {{"shield", AccessoryEffect::Shield},
                          {"turbo", AccessoryEffect::Turbo},
                          {"jumpjets", AccessoryEffect::JumpJets},
                          {"sensors", AccessoryEffect::Sensors},
                          {"zoom", AccessoryEffect::Zoom},
                          {"jamming", AccessoryEffect::Jamming},
                          {"drone", AccessoryEffect::Drone}},
                         AccessoryEffect::None);
    if ((d.slot == AccessorySlot::Active) != (d.effect != AccessoryEffect::None))
        throw std::runtime_error("active accessories need an effect (and passive ones none)");
    d.speedMultiplier = jsonGetOr(j, "speedMultiplier", d.speedMultiplier);
    d.capacitorMultiplier = jsonGetOr(j, "capacitorMultiplier", d.capacitorMultiplier);
    d.rechargeMultiplier = jsonGetOr(j, "rechargeMultiplier", d.rechargeMultiplier);
    d.hitPointsMultiplier = jsonGetOr(j, "hitPointsMultiplier", d.hitPointsMultiplier);
    d.ammoMultiplier = jsonGetOr(j, "ammoMultiplier", d.ammoMultiplier);
    d.pickupRadiusMultiplier = jsonGetOr(j, "pickupRadiusMultiplier", d.pickupRadiusMultiplier);
    d.drain = jsonGetOr(j, "drain", d.drain);
    d.activationCost = jsonGetOr(j, "activationCost", d.activationCost);
    d.cooldown = jsonGetOr(j, "cooldown", d.cooldown);
    d.thrust = jsonGetOr(j, "thrust", d.thrust);
    d.maxRiseSpeed = jsonGetOr(j, "maxRiseSpeed", d.maxRiseSpeed);
    d.radius = jsonGetOr(j, "radius", d.radius);
    d.damageMultiplier = jsonGetOr(j, "damageMultiplier", d.damageMultiplier);
    d.fovMultiplier = jsonGetOr(j, "fovMultiplier", d.fovMultiplier);
    d.lifetime = jsonGetOr(j, "lifetime", d.lifetime);
    d.hitPoints = jsonGetOr(j, "hitPoints", d.hitPoints);
    d.range = jsonGetOr(j, "range", d.range);
    d.weapon = jsonGetOr<std::string>(j, "weapon", "");
    return d;
}

Loadout parseLoadout(const Json& j, std::string chassis)
{
    Loadout l;
    l.chassis = jsonGetOr(j, "chassis", std::move(chassis));
    l.main = j.at("main").get<std::string>();
    l.alt = jsonGetOr<std::string>(j, "alt", "");
    l.passives = jsonGetOr(j, "passives", std::vector<std::string>{});
    l.active = jsonGetOr<std::string>(j, "active", "");
    return l;
}

TankVisuals parseVisuals(const Json& j, std::string& current)
{
    TankVisuals v;
    auto modelName = [](const Json& e, const char* key) {
        std::string name = e.at(key).get<std::string>();
        if (!isValidPrefabName(name))
            throw std::runtime_error(std::string("invalid ") + key + " '" + name + "'");
        return name;
    };
    for (const auto& [name, e] : j.at("mounts").items()) {
        current = "visuals: mount '" + name + "'";
        if (!isValidPointName(name))
            throw std::runtime_error("invalid point name");
        MountDef m;
        const std::string node = e.at("node").get<std::string>();
        m.node = node == "hull"     ? MountNode::Hull
                 : node == "turret" ? MountNode::Turret
                 : node == "barrel" ? MountNode::Barrel
                                    : throw std::runtime_error("node must be hull, turret or barrel");
        m.scale = jsonGetOr(e, "scale", m.scale);
        if (!(m.scale > 0.0f))
            throw std::runtime_error("scale must be positive");
        v.mounts.emplace(name, m);
    }
    for (const char* weapon : {"main", "alt"})
        if (!v.mounts.contains(weapon))
            throw std::runtime_error(std::string("visuals: no \"") + weapon + "\" mount");
    for (const auto& [id, e] : j.at("chassis").items()) {
        current = "visuals: chassis '" + id + "'";
        ChassisVisual c;
        c.hull = modelName(e, "hull");
        c.scale = jsonGetOr(e, "scale", c.scale);
        c.yaw = jsonGetOr(e, "yaw", c.yaw);
        if (!(c.scale > 0.0f))
            throw std::runtime_error("scale must be positive");
        v.chassis.emplace(id, std::move(c));
    }
    auto parts = [&](const char* group, std::map<std::string, PartVisual>& out, bool accessory) {
        for (const auto& [id, e] : j.at(group).items()) {
            current = std::string("visuals: ") + group + " '" + id + "'";
            PartVisual p;
            p.model = modelName(e, "part");
            p.scale = jsonGetOr(e, "scale", p.scale);
            if (!(p.scale > 0.0f))
                throw std::runtime_error("scale must be positive");
            if (accessory) {
                p.mounts = e.at("mounts").get<std::vector<std::string>>();
                if (p.mounts.empty())
                    throw std::runtime_error("no mounts");
                for (const std::string& m : p.mounts)
                    if (!v.mounts.contains(m) || m == "main" || m == "alt")
                        throw std::runtime_error("unknown mount '" + m + "'");
            }
            out.emplace(id, std::move(p));
        }
    };
    parts("weapons", v.weapons, false);
    parts("accessories", v.accessories, true);
    return v;
}

} // namespace

const std::vector<std::filesystem::path>& defsFiles()
{
    static const std::vector<std::filesystem::path> files = {
        "defs/chassis.json", "defs/weapons.json",  "defs/accessories.json",
        "defs/loadouts.json", "defs/movement.json", "defs/modes.json",
        "defs/visuals.json",
    };
    return files;
}

const char* modeId(GameMode mode)
{
    switch (mode) {
    case GameMode::FreeForAll:
        return "ffa";
    case GameMode::TeamDeathmatch:
        return "tdm";
    case GameMode::CaptureTheFlag:
        return "ctf";
    case GameMode::Lobby:
        return "lobby";
    }
    return "?";
}

const char* modeName(GameMode mode)
{
    switch (mode) {
    case GameMode::FreeForAll:
        return "Free-for-all";
    case GameMode::TeamDeathmatch:
        return "Team deathmatch";
    case GameMode::CaptureTheFlag:
        return "Capture the flag";
    case GameMode::Lobby:
        return "Lobby";
    }
    return "?";
}

std::optional<GameMode> parseMode(const std::string& id)
{
    for (int i = 0; i < kGameModeCount; ++i)
        if (id == modeId(static_cast<GameMode>(i)))
            return static_cast<GameMode>(i);
    return std::nullopt;
}

const char* teamName(int team)
{
    static const char* const names[kMaxTeams] = {"Red", "Blue", "Green", "Yellow"};
    return team >= 0 && team < kMaxTeams ? names[team] : "?";
}

std::optional<Defs> loadDefs(const std::filesystem::path& dataDir, std::string* error)
{
    std::vector<Json> files;
    for (const auto& file : defsFiles()) {
        auto json = loadJsonFile(dataDir / file, error);
        if (!json)
            return std::nullopt;
        files.push_back(std::move(*json));
    }
    const Json& chassisJson = files[0];
    const Json& weaponsJson = files[1];
    const Json& accessoriesJson = files[2];
    const Json& loadoutsJson = files[3];
    const Json& movementJson = files[4];
    const Json& modesJson = files[5];
    const Json& visualsJson = files[6];

    Defs defs;
    std::string current;
    try {
        defs.visuals = parseVisuals(visualsJson, current);
        for (const auto& [id, j] : chassisJson.at("chassis").items()) {
            current = "chassis '" + id + "'";
            ChassisDef chassis = parseChassis(id, j);
            const auto visual = defs.visuals.chassis.find(id);
            if (visual == defs.visuals.chassis.end())
                throw std::runtime_error("no visual (defs/visuals.json)");
            ChassisVisual& look = visual->second;
            chassis.model = "models/" + look.hull + ".glb";
            // The turret pivot and muzzle: from the model's sidecar points, else the JSON.
            const ModelPoint* turret = nullptr;
            const ModelPoint* muzzle = nullptr;
            std::optional<ModelSetup> setup;
            {
                std::string why;
                setup = loadModelSetup(dataDir / chassis.model, &why);
                if (!setup)
                    throw std::runtime_error(why);
                const std::filesystem::path sidecar = modelSetupFile(chassis.model);
                std::error_code ec;
                if (std::filesystem::exists(dataDir / sidecar, ec))
                    defs.setupFiles.push_back(sidecar);
                turret = setup->findPoint("turret");
                muzzle = setup->findPoint("muzzle");
            }
            // The mount points, in kit space (a mount the sidecar lacks holds no part).
            for (const auto& [mount, def] : defs.visuals.mounts)
                if (const ModelPoint* p = setup->findPoint(mount))
                    look.points[mount] = p->position;
            look.treads = setup->treads;
            look.wheels = setup->wheels;
            if (turret)
                chassis.turretPivot = look.toTank(turret->position);
            else if (!j.contains("turretPivot"))
                throw std::runtime_error("no turretPivot (nor a \"turret\" point in its model's sidecar)");
            if (muzzle && turret)
                chassis.muzzleLength = glm::length(look.toTank(muzzle->position) - look.toTank(turret->position));
            else if (muzzle)
                throw std::runtime_error("its model's sidecar has a \"muzzle\" point but no \"turret\" point");
            else if (!j.contains("muzzleLength"))
                throw std::runtime_error("no muzzleLength (nor \"turret\" and \"muzzle\" points in its model's sidecar)");
            if (!(chassis.muzzleLength > 0.0f) || chassis.muzzleLength > 20.0f)
                throw std::runtime_error("the muzzle must be 0-20 m from the turret pivot");
            // The pivots the turret turns and the main weapon pitches about, in kit space.
            look.turretPivot = look.toKit(chassis.turretPivot);
            const auto main = look.points.find("main");
            look.barrelPivot = main != look.points.end() ? main->second : look.turretPivot;
            defs.chassis.emplace(id, std::move(chassis));
        }
        for (const auto& [id, j] : weaponsJson.at("weapons").items()) {
            current = "weapon '" + id + "'";
            defs.weapons.emplace(id, parseWeapon(id, j));
        }
        for (const auto& [id, j] : accessoriesJson.at("accessories").items()) {
            current = "accessory '" + id + "'";
            defs.accessories.emplace(id, parseAccessory(id, j));
        }
        defs.reindex();

        current = "movement";
        defs.movement.gravity = movementJson.at("gravity").get<float>();
        defs.movement.stepHeight = movementJson.at("stepHeight").get<float>();
        defs.movement.maxSlope = jsonGetOr(movementJson, "maxSlope", defs.movement.maxSlope);
        if (const auto p = movementJson.find("pickups"); p != movementJson.end()) {
            PickupRules& r = defs.pickups;
            r.radius = jsonGetOr(*p, "radius", r.radius);
            r.dropLifetime = jsonGetOr(*p, "dropLifetime", r.dropLifetime);
            if (const auto a = p->find("armor"); a != p->end()) {
                r.armorDropChance = jsonGetOr(*a, "dropChance", r.armorDropChance);
                r.armorAmount = jsonGetOr(*a, "amount", r.armorAmount);
            }
            if (const auto a = p->find("ammo"); a != p->end()) {
                r.ammoDropChance = jsonGetOr(*a, "dropChance", r.ammoDropChance);
                r.ammoAmount = jsonGetOr(*a, "amount", r.ammoAmount);
            }
        }

        current = "modes";
        MatchRules& m = defs.match;
        m.intermission = jsonGetOr(modesJson, "intermission", m.intermission);
        if (const auto c = modesJson.find("ctf"); c != modesJson.end()) {
            m.flagRadius = jsonGetOr(*c, "flagRadius", m.flagRadius);
        }
        if (const auto l = modesJson.find("limits"); l != modesJson.end()) {
            for (const auto& [id, j] : l->items()) {
                current = "modes: limits '" + id + "'";
                const auto mode = parseMode(id);
                if (!mode)
                    throw std::runtime_error("unknown mode");
                ModeLimits& limits = m.limits[static_cast<int>(*mode)];
                limits.scoreLimit = jsonGetOr(j, "score", limits.scoreLimit);
                limits.timeLimit = jsonGetOr(j, "minutes", limits.timeLimit / 60.0f) * 60.0f;
            }
        }

        for (const auto& [chassis, j] : loadoutsJson.at("defaults").items()) {
            current = "default loadout '" + chassis + "'";
            defs.defaultLoadouts[chassis] = parseLoadout(j, chassis);
        }
        for (const auto& [id, j] : loadoutsJson.at("presets").items()) {
            current = "preset '" + id + "'";
            LoadoutPreset p{id, jsonGetOr<std::string>(j, "name", id), parseLoadout(j, "")};
            defs.presets.emplace(id, std::move(p));
        }
    } catch (const std::exception& e) {
        if (error)
            *error = "defs: " + current + ": " + e.what();
        return std::nullopt;
    }

    // Cross-checks: shipped builds must be legal, drone guns must exist.
    auto fail = [&](const std::string& what) -> std::optional<Defs> {
        if (error)
            *error = "defs: " + what;
        return std::nullopt;
    };
    for (const auto& [chassis, l] : defs.defaultLoadouts)
        if (auto e = validateLoadout(defs, l); !e.empty())
            return fail("default loadout '" + chassis + "': " + e);
    for (const auto& [id, p] : defs.presets)
        if (auto e = validateLoadout(defs, p.loadout); !e.empty())
            return fail("preset '" + id + "': " + e);
    // Every weapon and accessory has a look, and every look is for one.
    for (const auto& [id, w] : defs.weapons)
        if (!defs.visuals.weapons.contains(id))
            return fail("weapon '" + id + "' has no visual (defs/visuals.json)");
    for (const auto& [id, a] : defs.accessories)
        if (!defs.visuals.accessories.contains(id))
            return fail("accessory '" + id + "' has no visual (defs/visuals.json)");
    for (const auto& [id, v] : defs.visuals.chassis)
        if (!defs.chassis.contains(id))
            return fail("visuals: unknown chassis '" + id + "'");
    for (const auto& [id, v] : defs.visuals.weapons)
        if (!defs.weapons.contains(id))
            return fail("visuals: unknown weapon '" + id + "'");
    for (const auto& [id, v] : defs.visuals.accessories)
        if (!defs.accessories.contains(id))
            return fail("visuals: unknown accessory '" + id + "'");
    for (const auto& [id, a] : defs.accessories)
        if (a.effect == AccessoryEffect::Drone && !defs.findWeapon(a.weapon))
            return fail("accessory '" + id + "': unknown weapon '" + a.weapon + "'");
    // The modes' rules, as scripts.
    for (int mode = 0; mode < kGameModeCount; ++mode) {
        const auto file = script::scriptPath(dataDir, std::string("modes/") + modeId(static_cast<GameMode>(mode)));
        script::CompileResult compiled = script::compileFile(file);
        if (!compiled.program) {
            std::string why = "mode script " + file.generic_string() + ":";
            for (std::size_t i = 0; i < compiled.diagnostics.size() && i < 10; ++i)
                why += "\n  " + compiled.diagnostics[i].text();
            return fail(why);
        }
        defs.modeScripts[static_cast<std::size_t>(mode)] = std::make_shared<const script::Program>(std::move(*compiled.program));
    }
    return defs;
}

} // namespace tg::sim
