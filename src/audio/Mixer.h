#pragma once

// The software mixer behind Audio, apart from the audio device so it can be
// tested: one-shot voices and looping voices (engines), each on a bus
// (effects, engines, interface) with its own volume, summed to stereo and
// soft-limited. A fixed number of voices: when the one-shots are all busy,
// a new sound takes the place of the quietest if it is louder, and is
// dropped otherwise.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace tg::audio {

inline constexpr int kSampleRate = 48000;

enum class Bus : std::uint8_t { Effects, Engines, Interface, Count };

// Mono samples at kSampleRate.
struct SoundBuffer {
    std::vector<float> samples;
    [[nodiscard]] float seconds() const { return static_cast<float>(samples.size()) / kSampleRate; }
};

class Mixer {
public:
    static constexpr std::size_t kMaxVoices = 48; // one-shots
    static constexpr std::size_t kMaxLoops = 8;   // engines

    // Starts a one-shot; false when it was dropped (silent, or quieter than
    // every voice playing with all of them busy).
    bool play(const SoundBuffer* sound, float left, float right, float pitch, Bus bus);
    // Keeps a looping voice going under `key` (a tank id); its gains and pitch
    // glide to these values. Loops not set again before the next endLoops()
    // fade out. False when all loops are taken by others.
    bool setLoop(std::uint32_t key, const SoundBuffer* sound, float left, float right, float pitch);
    // Fades out the loops not set since the last call.
    void endLoops();

    void setMaster(float volume);
    void setBusVolume(Bus bus, float volume);
    [[nodiscard]] float busVolume(Bus bus) const { return m_bus[static_cast<std::size_t>(bus)]; }

    // Adds `frames` stereo frames (interleaved) to silence in `out`.
    void mix(std::span<float> out);

    [[nodiscard]] std::size_t voiceCount() const { return m_voices.size(); }
    [[nodiscard]] std::size_t loopCount() const { return m_loops.size(); }

private:
    struct Voice {
        const SoundBuffer* sound = nullptr;
        double position = 0.0;
        float pitch = 1.0f;
        float left = 1.0f, right = 1.0f;
        Bus bus = Bus::Effects;
    };
    struct Loop {
        std::uint32_t key = 0;
        const SoundBuffer* sound = nullptr;
        double position = 0.0;
        float pitch = 1.0f, targetPitch = 1.0f;
        float left = 0.0f, right = 0.0f; // start silent and fade in
        float targetLeft = 0.0f, targetRight = 0.0f;
        bool touched = true;
    };
    std::vector<Voice> m_voices;
    std::vector<Loop> m_loops;
    float m_master = 0.8f;
    float m_bus[static_cast<std::size_t>(Bus::Count)] = {1.0f, 1.0f, 1.0f};
};

} // namespace tg::audio
