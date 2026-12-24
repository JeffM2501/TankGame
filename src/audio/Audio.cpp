#include "audio/Audio.h"

#include "audio/SoundBank.h"

#include <SDL3/SDL.h>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <vector>

namespace tg::audio {

namespace {

constexpr float kReferenceDistance = 8.0f; // full volume up to here
constexpr float kRolloffDistance = 25.0f;  // then half volume every this much further, roughly
constexpr float kMaxDistance = 260.0f;     // inaudible beyond
constexpr float kEngineDistance = 90.0f;   // other tanks' engines: inaudible beyond
constexpr float kPi = glm::pi<float>();

constexpr std::array<std::string_view, static_cast<std::size_t>(Sound::Count)> kSoundNames = {
    "cannon", "laser",     "missile",      "mortar",        "shotgun",       "heal",
    "explosion", "hit",    "impact",       "deflect",       "pickup",        "deploy",
    "flag_taken", "flag_returned", "flag_captured", "match_start", "ui_click",
};

struct Gains {
    float left = 0.0f, right = 0.0f;
};

} // namespace

std::string_view soundName(Sound sound)
{
    const auto i = static_cast<std::size_t>(sound);
    return i < kSoundNames.size() ? kSoundNames[i] : std::string_view{};
}

struct Audio::Impl {
    SDL_AudioStream* stream = nullptr;
    bool subsystem = false;
    SoundBank bank;
    std::array<const SoundEntry*, static_cast<std::size_t>(Sound::Count)> entries{};

    // Shared with the audio thread.
    std::mutex mutex;
    Mixer mixer;

    // Audio thread only.
    std::vector<float> scratch;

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
            mixer.mix(scratch);
        }
        SDL_PutAudioStreamData(s, scratch.data(), static_cast<int>(scratch.size() * sizeof(float)));
    }

    // Level and pan for a point in the world.
    Gains place(const glm::vec3& position, float volume, float maxDistance) const
    {
        const glm::vec3 rel = position - listener;
        const float distance = glm::length(rel);
        if (distance > maxDistance)
            return {};
        float gain = volume;
        if (distance > kReferenceDistance)
            gain *= kRolloffDistance / (kRolloffDistance + (distance - kReferenceDistance));
        gain *= std::clamp((maxDistance - distance) / (maxDistance * 0.15f), 0.0f, 1.0f); // fade out near the edge
        float pan = 0.0f;
        if (distance > 0.5f) {
            const glm::vec3 dir = rel / distance;
            const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));
            // Less separation up close, so nearby sounds don't jump between ears.
            pan = glm::dot(dir, right) * std::min(1.0f, distance / 6.0f);
            if (glm::dot(dir, forward) < 0.0f)
                gain *= 0.8f; // behind: a little quieter
        }
        const float angle = (pan + 1.0f) * kPi * 0.25f; // equal-power pan
        return {gain * std::cos(angle) * 1.414f, gain * std::sin(angle) * 1.414f};
    }

    void start(Sound sound, Gains g, float pitch)
    {
        const SoundEntry* e = entries[static_cast<std::size_t>(sound)];
        if (!stream || !e)
            return;
        const SoundBuffer* buffer = bank.pick(*e);
        const float p = bank.pitchFor(*e) * pitch;
        std::lock_guard lock(mutex);
        mixer.play(buffer, g.left * e->volume, g.right * e->volume, p, e->bus);
    }
};

Audio::Audio() : m(std::make_unique<Impl>()) {}

Audio::~Audio()
{
    shutdown();
}

bool Audio::init(const std::filesystem::path& soundsDir, std::string* error)
{
    if (!m->bank.load(soundsDir, error))
        return false;
    for (std::size_t i = 0; i < m->entries.size(); ++i)
        m->entries[i] = m->bank.sound(kSoundNames[i]);
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        *error = std::string("SDL audio: ") + SDL_GetError();
        return false;
    }
    m->subsystem = true;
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
    const Gains g = m->place(position, volume, kMaxDistance);
    if (g.left > 0.0f || g.right > 0.0f)
        m->start(sound, g, pitch);
}

void Audio::play2D(Sound sound, float volume, float pitch)
{
    m->start(sound, {volume, volume}, pitch);
}

void Audio::setEngines(std::span<const EngineSource> engines)
{
    if (!m->stream)
        return;
    // The local tank first, then the nearest others.
    std::vector<const EngineSource*> order;
    order.reserve(engines.size());
    for (const EngineSource& e : engines)
        if (e.local || glm::length(e.position - m->listener) < kEngineDistance)
            order.push_back(&e);
    std::sort(order.begin(), order.end(), [&](const EngineSource* a, const EngineSource* b) {
        if (a->local != b->local)
            return a->local;
        return glm::length(a->position - m->listener) < glm::length(b->position - m->listener);
    });
    if (order.size() > Mixer::kMaxLoops)
        order.resize(Mixer::kMaxLoops);
    std::lock_guard lock(m->mutex);
    for (const EngineSource* e : order) {
        const EngineEntry* engine = m->bank.engine(e->chassis);
        if (!engine)
            continue;
        const float speed = std::clamp(e->speed, 0.0f, 1.5f);
        const float level = engine->volume * (0.55f + 0.45f * std::min(speed, 1.0f));
        const float pitch = engine->idlePitch + (engine->topPitch - engine->idlePitch) * speed;
        const Gains g = e->local ? Gains{level, level} : m->place(e->position, level * 0.8f, kEngineDistance);
        m->mixer.setLoop(e->id, &engine->loop, g.left, g.right, pitch);
    }
    m->mixer.endLoops();
}

void Audio::setVolumes(float master, float effects, float engines, float ui)
{
    std::lock_guard lock(m->mutex);
    m->mixer.setMaster(master);
    m->mixer.setBusVolume(Bus::Effects, effects);
    m->mixer.setBusVolume(Bus::Engines, engines);
    m->mixer.setBusVolume(Bus::Interface, ui);
}

} // namespace tg::audio
