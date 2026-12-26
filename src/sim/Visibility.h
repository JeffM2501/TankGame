#pragma once

// Who knows about whom. The server decides, per viewing tank, which enemies it
// can see (drawn in the world with full state) and which tanks are on its radar,
// so that later the server can send each client only what it should know.
//
// Rules (see PLAN.md, Phase 5):
// - Seen: an enemy in line of sight from the viewer's turret or third-person
//   camera, kept for a short grace period after it ducks out of sight.
// - Radar: teammates; enemies seen by the viewer or by a live teammate; enemies
//   marked by the viewer's team; enemies inside the viewer's Enhanced Sensors;
//   flag carriers; enemies that fired in the last couple of seconds.
// - Jamming hides a tank and its teammates near the jammer from enemy spotting
//   and sensors (an enemy that sees them directly still does). A jammed viewer's
//   radar keeps only teammates, what it sees itself and flag carriers.
//
// Deterministic: results depend only on the world and the update sequence.

#include "sim/World.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace tg::sim {

inline constexpr float kSightGrace = 0.3f;        // seconds a target stays seen after cover
inline constexpr float kFireRevealTime = 2.0f;    // seconds a shooter stays on enemy radar
inline constexpr float kShotHearingRange = 60.0f; // metres
inline constexpr float kSightRange = 800.0f;      // the client's far plane

// Why a tank is on a viewer's radar (a bit set).
enum ContactFlags : std::uint8_t {
    kContactSeen = 1,     // in the viewer's own line of sight
    kContactTeammate = 2,
    kContactSpotted = 4,  // seen by a teammate
    kContactMarked = 8,   // marked by the viewer's Target Designator team
    kContactSensed = 16,  // inside the viewer's Enhanced Sensors
    kContactCarrier = 32, // carrying a flag
    kContactFired = 64,   // fired recently
};

struct RadarContact {
    std::uint32_t id = 0;
    std::uint8_t flags = 0;
};

struct CameraPose {
    glm::vec3 position{0.0f};
    glm::vec3 direction{0.0f, 0.0f, 1.0f};
};

// The third-person camera the client uses: behind and above the turret, pulled
// in when a wall is in the way. Shared so the server's sight checks match it.
CameraPose thirdPersonCamera(const World& world, const Tank& tank);

// The points on a tank that count for line of sight: the hitbox centre and
// top, the middle of each side, its eight corners (inset a little), the
// turret pivot and the barrel's tip. Seeing any one of them sees the tank.
std::vector<glm::vec3> sightPoints(const Tank& tank);

// True if a listener at `listener` hears a shot fired at `shot`.
bool hearsShot(const glm::vec3& listener, const glm::vec3& shot);

class Visibility {
public:
    // Advances by `dt` seconds. `events` are the world's events since the last
    // update (shots reveal their shooter). Call at the snapshot rate.
    void update(const World& world, std::span<const SimEvent> events, float dt);
    void clear();

    // True if the viewer knows the target in full: itself, a teammate, or an
    // enemy it sees. False for unknown ids.
    [[nodiscard]] bool visible(std::uint32_t viewer, std::uint32_t target) const;
    // The target's ContactFlags on the viewer's radar, 0 if not on it.
    [[nodiscard]] std::uint8_t contact(std::uint32_t viewer, std::uint32_t target) const;
    // Every tank on the viewer's radar, by id (the viewer itself is not listed).
    [[nodiscard]] std::span<const RadarContact> radar(std::uint32_t viewer) const;
    // True if the tank fired within kFireRevealTime.
    [[nodiscard]] bool revealed(std::uint32_t tank) const;
    // True if the viewer has line of sight to a point (from either eye, as of
    // the last update). Used for projectiles, drones and events.
    [[nodiscard]] bool seesPoint(const World& world, std::uint32_t viewer, const glm::vec3& point) const;

private:
    struct Timer {
        std::uint32_t id = 0;
        float left = 0.0f;
    };
    struct Viewer {
        std::uint32_t id = 0;
        glm::vec3 eyes[2]{};
        std::vector<Timer> sight;          // enemies seen recently, by id
        std::vector<std::uint32_t> known;  // visible(): self, teammates, seen enemies, sorted
        std::vector<RadarContact> contacts; // sorted by id
    };

    [[nodiscard]] const Viewer* find(std::uint32_t id) const;

    std::vector<Viewer> m_viewers; // in the world's tank order
    std::vector<Timer> m_fired;
};

} // namespace tg::sim
