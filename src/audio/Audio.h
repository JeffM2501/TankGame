#pragma once

// Positional sound effects and engine loops on an SDL3 audio stream. The
// recordings (data/sounds, listed in sounds.json) are decoded at start-up;
// the mixing is the Mixer's (three buses: effects, engines, interface).
//
// One-shot sounds are panned and attenuated from the listener's position
// when they start. Engines are loops that follow their tanks: the local
// tank's from the middle, the nearest few others' from where they are, with
// pitch and level rising with speed.

#include "audio/Mixer.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace tg::audio
{

enum class Sound : std::uint8_t
{
    CANNON,
    LASER,
    MISSILE,
    MORTAR,
    SHOTGUN,
    HEAL,
    EXPLOSION,
    HIT,     // a shell striking a tank
    IMPACT,  // a shell striking the ground or a wall
    DEFLECT, // shield block
    PICKUP,
    DEPLOY, // drone turret
    FLAG_TAKEN,
    FLAG_RETURNED,
    FLAG_CAPTURED,
    MATCH_START,
    UI_CLICK, // a menu button
    COUNT,
};

// The sound's name in sounds.json.
std::string_view SoundName(Sound sound);

// A tank whose engine may be heard.
struct EngineSource
{
    std::uint32_t id = 0;
    std::string_view chassis; // its engine loop, by chassis name
    glm::vec3 position{0.0f};
    float speed = 0.0f; // 0..1 of top speed
    bool local = false; // the player's own: heard from the middle
};

class Audio
{
public:
    Audio();
    ~Audio();
    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;

    // Loads the sounds from `soundsDir` and opens the default playback
    // device. On failure the game carries on silently.
    bool Init(const std::filesystem::path& soundsDir, std::string* error);
    void Shutdown();
    [[nodiscard]] bool Active() const;

    // Camera position and look direction (only its horizontal part is used).
    void SetListener(const glm::vec3& position, const glm::vec3& forward);
    // A sound at a point in the world.
    void Play(Sound sound, const glm::vec3& position, float volume = 1.0f, float pitch = 1.0f);
    // A sound with no position (announcements, the player's own feedback).
    void Play2D(Sound sound, float volume = 1.0f, float pitch = 1.0f);
    // The engines to hear this frame (the nearest are kept); those left out fade away.
    void SetEngines(std::span<const EngineSource> engines);
    // 0-1 each (the master over all three buses).
    void SetVolumes(float master, float effects, float engines, float ui);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace tg::audio
