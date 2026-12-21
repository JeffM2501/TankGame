#pragma once

// Basic positional sound effects: a small software mixer on an SDL3 audio
// stream. The sounds are synthesized at start-up (placeholders until real
// assets exist), so there are no sound files to ship.
//
// One-shot sounds are panned and attenuated from the listener's position
// when they start. The local tank's engine is a continuous voice whose pitch
// and level follow its speed.

#include <glm/vec3.hpp>

#include <cstdint>
#include <memory>
#include <string>

namespace tg::audio {

enum class Sound : std::uint8_t {
    Cannon,
    Laser,
    Missile,
    Mortar,
    Shotgun,
    Heal,
    Explosion,
    Hit,      // a shell striking a tank
    Impact,   // a shell striking the ground or a wall
    Deflect,  // shield block
    Pickup,
    Deploy,   // drone turret
    FlagTaken,
    FlagReturned,
    FlagCaptured,
    MatchStart,
    Count,
};

class Audio {
public:
    Audio();
    ~Audio();
    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;

    // Opens the default playback device. On failure the game carries on silently.
    bool init(std::string* error);
    void shutdown();
    [[nodiscard]] bool active() const;

    // Camera position and look direction (only its horizontal part is used).
    void setListener(const glm::vec3& position, const glm::vec3& forward);
    // A sound at a point in the world.
    void play(Sound sound, const glm::vec3& position, float volume = 1.0f, float pitch = 1.0f);
    // A sound with no position (announcements, the player's own feedback).
    void play2D(Sound sound, float volume = 1.0f, float pitch = 1.0f);
    // Local tank engine: speed 0..1 of top speed; off while destroyed.
    void setEngine(bool running, float speed);
    void setMasterVolume(float volume);

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace tg::audio
