#include "audio/Audio.h"

#include <SDL3/SDL.h>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <mutex>
#include <vector>

namespace tg::audio {

namespace {

constexpr int kSampleRate = 48000;
constexpr std::size_t kMaxVoices = 48;
constexpr float kReferenceDistance = 8.0f; // full volume up to here
constexpr float kRolloffDistance = 25.0f;  // then half volume every this much further, roughly
constexpr float kMaxDistance = 260.0f;     // inaudible beyond
constexpr float kPi = glm::pi<float>();

// --- Synthesis helpers -------------------------------------------------------

struct Noise {
    std::uint32_t state = 0x9E3779B9u;
    float next()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<float>(state >> 8) / static_cast<float>(1u << 23) - 1.0f; // -1..1
    }
};

// One-pole low-pass filter; `cutoff` in Hz.
struct LowPass {
    float y = 0.0f;
    float process(float x, float cutoff)
    {
        const float a = 1.0f - std::exp(-2.0f * kPi * cutoff / kSampleRate);
        y += a * (x - y);
        return y;
    }
};

using Generator = std::function<float(float t, Noise& noise)>;

std::vector<float> synth(float seconds, const Generator& gen)
{
    std::vector<float> out(static_cast<std::size_t>(seconds * kSampleRate));
    Noise noise;
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = gen(static_cast<float>(i) / kSampleRate, noise);
    // Short fade-out so nothing clicks at the end.
    const std::size_t fade = std::min<std::size_t>(out.size(), kSampleRate / 200);
    for (std::size_t i = 0; i < fade; ++i)
        out[out.size() - 1 - i] *= static_cast<float>(i) / static_cast<float>(fade);
    return out;
}

// A sine whose frequency glides exponentially from f0 to f1 over `duration`.
struct Sweep {
    float phase = 0.0f;
    float next(float t, float f0, float f1, float duration)
    {
        const float f = f0 * std::pow(f1 / f0, std::min(t / duration, 1.0f));
        phase += 2.0f * kPi * f / kSampleRate;
        return std::sin(phase);
    }
};

// Notes played one after another, each with a quick attack and decay.
std::vector<float> chime(std::initializer_list<float> notes, float noteLength, float decay)
{
    const std::vector<float> freqs(notes);
    const float total = noteLength * static_cast<float>(freqs.size()) + 0.35f;
    return synth(total, [&](float t, Noise&) {
        float v = 0.0f;
        for (std::size_t n = 0; n < freqs.size(); ++n) {
            const float start = noteLength * static_cast<float>(n);
            if (t < start)
                break;
            const float u = t - start;
            const float env = std::min(1.0f, u * 200.0f) * std::exp(-u * decay);
            v += env * (std::sin(2.0f * kPi * freqs[n] * u) + 0.3f * std::sin(4.0f * kPi * freqs[n] * u));
        }
        return 0.35f * v;
    });
}

std::array<std::vector<float>, static_cast<std::size_t>(Sound::Count)> makeSounds()
{
    std::array<std::vector<float>, static_cast<std::size_t>(Sound::Count)> s;
    auto at = [&](Sound id) -> std::vector<float>& { return s[static_cast<std::size_t>(id)]; };

    {   // Cannon: a low thump under a short burst of filtered noise.
        Sweep sweep;
        LowPass lp;
        at(Sound::Cannon) = synth(0.45f, [&](float t, Noise& n) {
            const float body = sweep.next(t, 140.0f, 45.0f, 0.25f) * std::exp(-t * 9.0f);
            const float blast = lp.process(n.next(), 1800.0f) * std::exp(-t * 16.0f);
            return 0.8f * body + 1.2f * blast;
        });
    }
    {   // Laser: a falling, slightly buzzy zap.
        Sweep a, b;
        at(Sound::Laser) = synth(0.28f, [&](float t, Noise&) {
            const float v = a.next(t, 2200.0f, 380.0f, 0.22f) + 0.35f * b.next(t, 3300.0f, 570.0f, 0.22f);
            return 0.45f * v * std::exp(-t * 11.0f);
        });
    }
    {   // Missile: rising whoosh.
        Sweep tone;
        LowPass lp;
        at(Sound::Missile) = synth(0.7f, [&](float t, Noise& n) {
            const float env = std::min(1.0f, t * 12.0f) * std::exp(-t * 3.5f);
            const float x = n.next();
            const float hiss = (x - lp.process(x, 900.0f)) * 0.8f; // high-passed noise
            return env * (hiss + 0.3f * tone.next(t, 280.0f, 620.0f, 0.6f));
        });
    }
    {   // Mortar: deep hollow pop.
        Sweep sweep;
        LowPass lp;
        at(Sound::Mortar) = synth(0.5f, [&](float t, Noise& n) {
            return 0.9f * sweep.next(t, 220.0f, 60.0f, 0.12f) * std::exp(-t * 8.0f) +
                   0.5f * lp.process(n.next(), 600.0f) * std::exp(-t * 12.0f);
        });
    }
    {   // Shotgun: wide, bright blast.
        LowPass lp;
        Sweep sweep;
        at(Sound::Shotgun) = synth(0.35f, [&](float t, Noise& n) {
            return 1.4f * lp.process(n.next(), 4000.0f) * std::exp(-t * 15.0f) +
                   0.5f * sweep.next(t, 180.0f, 70.0f, 0.15f) * std::exp(-t * 12.0f);
        });
    }
    at(Sound::Heal) = chime({660.0f, 880.0f, 990.0f}, 0.07f, 9.0f);
    {   // Explosion: long rumbling noise with a sub-bass drop.
        LowPass lp1, lp2;
        Sweep sub;
        at(Sound::Explosion) = synth(1.3f, [&](float t, Noise& n) {
            const float cutoff = 2500.0f * std::exp(-t * 3.0f) + 150.0f;
            const float rumble = lp2.process(lp1.process(n.next(), cutoff), cutoff);
            return std::min(1.0f, t * 400.0f) *
                   (2.2f * rumble * std::exp(-t * 2.8f) + 0.8f * sub.next(t, 90.0f, 28.0f, 0.8f) * std::exp(-t * 3.5f));
        });
    }
    {   // Hit: metallic clang (inharmonic partials) with a click.
        at(Sound::Hit) = synth(0.3f, [&](float t, Noise& n) {
            const float ring = std::sin(2.0f * kPi * 820.0f * t) + 0.7f * std::sin(2.0f * kPi * 1370.0f * t) +
                               0.4f * std::sin(2.0f * kPi * 2210.0f * t);
            return 0.35f * ring * std::exp(-t * 16.0f) + 0.6f * n.next() * std::exp(-t * 80.0f);
        });
    }
    {   // Impact: dull thud.
        LowPass lp;
        at(Sound::Impact) = synth(0.22f, [&](float t, Noise& n) {
            return 1.3f * lp.process(n.next(), 900.0f) * std::exp(-t * 22.0f);
        });
    }
    {   // Deflect: bright ring.
        Sweep sweep;
        at(Sound::Deflect) = synth(0.3f, [&](float t, Noise&) {
            return 0.45f * sweep.next(t, 1500.0f, 900.0f, 0.3f) * std::exp(-t * 10.0f);
        });
    }
    at(Sound::Pickup) = chime({880.0f, 1320.0f}, 0.06f, 14.0f);
    at(Sound::Deploy) = chime({330.0f, 440.0f}, 0.08f, 10.0f);
    at(Sound::FlagTaken) = chime({523.0f, 659.0f, 784.0f}, 0.1f, 6.0f);
    at(Sound::FlagReturned) = chime({784.0f, 523.0f}, 0.12f, 6.0f);
    at(Sound::FlagCaptured) = chime({523.0f, 659.0f, 784.0f, 1046.0f}, 0.12f, 4.0f);
    at(Sound::MatchStart) = chime({392.0f, 523.0f}, 0.15f, 5.0f);
    return s;
}

struct Voice {
    const std::vector<float>* buffer = nullptr;
    double position = 0.0; // in samples (fractional when pitched)
    float pitch = 1.0f;
    float left = 1.0f, right = 1.0f;
};

} // namespace

struct Audio::Impl {
    SDL_AudioStream* stream = nullptr;
    bool subsystem = false;
    std::array<std::vector<float>, static_cast<std::size_t>(Sound::Count)> sounds;

    // Shared with the audio thread.
    std::mutex mutex;
    std::vector<Voice> voices;
    float master = 0.8f;
    bool engineOn = false;
    float engineSpeed = 0.0f;

    // Audio thread only.
    std::vector<float> scratch;
    float engineLevel = 0.0f;  // smoothed
    float engineRate = 0.0f;   // smoothed speed
    float enginePhase = 0.0f;
    float engineWobble = 0.0f;
    LowPass engineFilter;
    Noise engineNoise;

    // Main thread only.
    glm::vec3 listener{0.0f};
    glm::vec3 forward{0.0f, 0.0f, 1.0f};

    static void SDLCALL callback(void* user, SDL_AudioStream* stream, int additional, int)
    {
        static_cast<Impl*>(user)->mix(stream, additional);
    }

    void mix(SDL_AudioStream* s, int bytes)
    {
        const std::size_t frames = static_cast<std::size_t>(bytes) / (2 * sizeof(float));
        if (frames == 0)
            return;
        scratch.assign(frames * 2, 0.0f);
        {
            std::lock_guard lock(mutex);
            for (Voice& v : voices) {
                const std::vector<float>& buf = *v.buffer;
                for (std::size_t i = 0; i < frames; ++i) {
                    const auto index = static_cast<std::size_t>(v.position);
                    if (index + 1 >= buf.size()) {
                        v.position = static_cast<double>(buf.size());
                        break;
                    }
                    const float frac = static_cast<float>(v.position - static_cast<double>(index));
                    const float sample = buf[index] + (buf[index + 1] - buf[index]) * frac;
                    scratch[2 * i] += sample * v.left;
                    scratch[2 * i + 1] += sample * v.right;
                    v.position += v.pitch;
                }
            }
            std::erase_if(voices, [](const Voice& v) { return v.position + 1.0 >= static_cast<double>(v.buffer->size()); });

            // Engine: a low sawtooth-ish drone and rumble, rising with speed.
            const float targetLevel = engineOn ? 0.10f + 0.12f * engineSpeed : 0.0f;
            const float targetRate = engineSpeed;
            for (std::size_t i = 0; i < frames; ++i) {
                engineLevel += (targetLevel - engineLevel) * 0.0005f;
                engineRate += (targetRate - engineRate) * 0.0003f;
                if (engineLevel < 1e-4f)
                    continue;
                const float freq = 38.0f + 34.0f * engineRate;
                enginePhase += freq / kSampleRate;
                enginePhase -= std::floor(enginePhase);
                engineWobble += 7.0f / kSampleRate;
                const float saw = 2.0f * enginePhase - 1.0f;
                const float pulse = std::sin(2.0f * kPi * enginePhase * 2.0f) * (0.8f + 0.2f * std::sin(2.0f * kPi * engineWobble));
                const float rumble = engineFilter.process(engineNoise.next(), 220.0f + 200.0f * engineRate);
                const float v = engineLevel * (0.35f * saw + 0.5f * pulse + 1.6f * rumble);
                scratch[2 * i] += v;
                scratch[2 * i + 1] += v;
            }
            for (float& x : scratch)
                x = std::tanh(x * master); // soft limit
        }
        SDL_PutAudioStreamData(s, scratch.data(), static_cast<int>(scratch.size() * sizeof(float)));
    }

    void addVoice(Sound sound, float left, float right, float pitch)
    {
        const auto index = static_cast<std::size_t>(sound);
        if (!stream || index >= sounds.size() || sounds[index].empty())
            return;
        Voice v{&sounds[index], 0.0, std::clamp(pitch, 0.25f, 4.0f), left, right};
        std::lock_guard lock(mutex);
        if (voices.size() >= kMaxVoices)
            voices.erase(voices.begin()); // steal the oldest
        voices.push_back(v);
    }
};

Audio::Audio() : m(std::make_unique<Impl>()) {}

Audio::~Audio()
{
    shutdown();
}

bool Audio::init(std::string* error)
{
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        *error = std::string("SDL audio: ") + SDL_GetError();
        return false;
    }
    m->subsystem = true;
    m->sounds = makeSounds();
    const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, kSampleRate};
    m->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &Impl::callback, m.get());
    if (!m->stream) {
        *error = std::string("no audio device: ") + SDL_GetError();
        shutdown();
        return false;
    }
    SDL_ResumeAudioStreamDevice(m->stream);
    return true;
}

void Audio::shutdown()
{
    if (m->stream) {
        SDL_DestroyAudioStream(m->stream); // stops the callback first
        m->stream = nullptr;
    }
    if (m->subsystem) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        m->subsystem = false;
    }
}

bool Audio::active() const
{
    return m->stream != nullptr;
}

void Audio::setListener(const glm::vec3& position, const glm::vec3& forward)
{
    m->listener = position;
    const glm::vec3 flat{forward.x, 0.0f, forward.z};
    if (glm::dot(flat, flat) > 1e-6f)
        m->forward = glm::normalize(flat);
}

void Audio::play(Sound sound, const glm::vec3& position, float volume, float pitch)
{
    const glm::vec3 rel = position - m->listener;
    const float distance = glm::length(rel);
    if (distance > kMaxDistance)
        return;
    float gain = volume;
    if (distance > kReferenceDistance)
        gain *= kRolloffDistance / (kRolloffDistance + (distance - kReferenceDistance));
    gain *= std::clamp((kMaxDistance - distance) / 40.0f, 0.0f, 1.0f); // fade out near the edge
    float pan = 0.0f;
    if (distance > 0.5f) {
        const glm::vec3 dir = rel / distance;
        const glm::vec3 right = glm::normalize(glm::cross(m->forward, glm::vec3(0.0f, 1.0f, 0.0f)));
        // Less separation up close, so nearby sounds don't jump between ears.
        pan = glm::dot(dir, right) * std::min(1.0f, distance / 6.0f);
        if (glm::dot(dir, m->forward) < 0.0f)
            gain *= 0.8f; // behind: a little quieter
    }
    const float angle = (pan + 1.0f) * kPi * 0.25f; // equal-power pan
    m->addVoice(sound, gain * std::cos(angle) * 1.414f, gain * std::sin(angle) * 1.414f, pitch);
}

void Audio::play2D(Sound sound, float volume, float pitch)
{
    m->addVoice(sound, volume, volume, pitch);
}

void Audio::setEngine(bool running, float speed)
{
    std::lock_guard lock(m->mutex);
    m->engineOn = running;
    m->engineSpeed = std::clamp(speed, 0.0f, 1.5f);
}

void Audio::setMasterVolume(float volume)
{
    std::lock_guard lock(m->mutex);
    m->master = std::clamp(volume, 0.0f, 2.0f);
}

} // namespace tg::audio
