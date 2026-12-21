#pragma once

// Data-driven gameplay definitions loaded from data/defs/*.json.
// Numbers are first drafts, meant to be tuned in playtests.

#include <glm/vec3.hpp>

#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace tg::sim {

struct ChassisDef {
    std::string id;
    float topSpeed = 15.0f;       // m/s forward
    float reverseFactor = 0.6f;   // fraction of topSpeed when reversing
    float turnRate = 90.0f;       // degrees per second
    float capacitor = 100.0f;     // joules
    float recharge = 15.0f;       // joules per second
    float hitPoints = 100.0f;
    float respawnTime = 5.0f;     // seconds
    int passiveSlots = 0;
    int activeSlots = 0;
    int flexSlots = 0;            // slots that take either passive or active
    glm::vec3 hitbox{3.0f, 1.6f, 4.2f};    // full width, height, length (m)
    float collisionRadius = 1.8f;          // movement collider (cylinder)
    glm::vec3 turretPivot{0.0f, 1.4f, 0.0f}; // relative to hull origin (bottom centre)
    float muzzleLength = 2.6f;             // pivot -> barrel tip
    std::string model;                     // path relative to data/
};

struct WeaponDef {
    std::string id;
    float chargeCost = 10.0f;     // joules per shot
    int specialAmmo = 0;          // 0 = unlimited
    float damage = 25.0f;
    float projectileSpeed = 80.0f; // m/s
    float lifetime = 1.5f;         // seconds before the shot expires
    float cooldown = 0.25f;        // seconds between shots
    float projectileRadius = 0.15f;
};

struct MovementDef {
    float gravity = 20.0f;     // m/s^2
    float jumpSpeed = 8.0f;    // m/s initial upward speed
    float stepHeight = 0.35f;  // ledges this high are climbed without jumping
};

struct Defs {
    std::map<std::string, ChassisDef> chassis;
    std::map<std::string, WeaponDef> weapons;
    MovementDef movement;

    [[nodiscard]] const ChassisDef* findChassis(const std::string& id) const;
    [[nodiscard]] const WeaponDef* findWeapon(const std::string& id) const;
};

// Loads defs/chassis.json, defs/weapons.json and defs/movement.json from dataDir.
std::optional<Defs> loadDefs(const std::filesystem::path& dataDir, std::string* error = nullptr);

} // namespace tg::sim
