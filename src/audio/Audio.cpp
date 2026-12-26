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

namespace tg::audio
{

namespace
{

constexpr float REFERENCE_DISTANCE = 8.0f; // full volume up to here
constexpr float ROLLOFF_DISTANCE = 25.0f;  // then half volume every this much further, roughly
constexpr float MAX_DISTANCE = 260.0f;     // inaudible beyond
constexpr float ENGINE_DISTANCE = 90.0f;   // other tanks' engines: inaudible beyond
constexpr float PI = glm::pi<float>();

constexpr std::array<std::string_view, static_cast<std::size_t>(Sound::COUNT)> SOUND_NAMES = {
    "cannon",  "laser",  "missile", "mortar",     "shotgun",       "heal",          "explosion",   "hit",      "impact",
    "deflect", "pickup", "deploy",  "flag_taken", "flag_returned", "flag_captured", "match_start", "ui_click",
};

struct Gains
{
    float left = 0.0f, right = 0.0f;
};

} // namespace

std::string_view SoundName(Sound sound)
{
    const auto i = static_cast<std::size_t>(sound);
    return i < SOUND_NAMES.size() ? SOUND_NAMES[i] : std::string_view{};
}

struct Audio::Impl
{
    SDL_AudioStream* stream = nullptr;
    bool subsystem = false;
    SoundBank bank;
    std::array<const SoundEntry*, static_cast<std::size_t>(Sound::COUNT)> entries{};

    // Shared with the audio thread.
    std::mutex mutex;
    Mixer mixer;

    // Audio thread only.
    std::vector<float> scratch;

    // Main thread only.
    glm::vec3 listener{0.0f};
    glm::vec3 forward{0.0f, 0.0f, 1.0f};

    static void SDLCALL Callback(void* user, SDL_AudioStream* stream, int additional, int)
    {
        static_cast<Impl*>(user)->Mix(stream, additional);
    }

    void Mix(SDL_AudioStream* s, int bytes)
    {
        const std::size_t frames = static_cast<std::size_t>(bytes) / (2 * sizeof(float));
        if (frames == 0)
        {
            return;
        }
        scratch.assign(frames * 2, 0.0f);
        {
            std::lock_guard lock(mutex);
            mixer.Mix(scratch);
        }
        SDL_PutAudioStreamData(s, scratch.data(), static_cast<int>(scratch.size() * sizeof(float)));
    }

    // Level and pan for a point in the world.
    Gains Place(const glm::vec3& position, float volume, float maxDistance) const
    {
        const glm::vec3 rel = position - listener;
        const float distance = glm::length(rel);
        if (distance > maxDistance)
        {
            return {};
        }
        float gain = volume;
        if (distance > REFERENCE_DISTANCE)
        {
            gain *= ROLLOFF_DISTANCE / (ROLLOFF_DISTANCE + (distance - REFERENCE_DISTANCE));
        }
        gain *= std::clamp((maxDistance - distance) / (maxDistance * 0.15f), 0.0f, 1.0f); // fade out near the edge
        float pan = 0.0f;
        if (distance > 0.5f)
        {
            const glm::vec3 dir = rel / distance;
            const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));
            // Less separation up close, so nearby sounds don't jump between ears.
            pan = glm::dot(dir, right) * std::min(1.0f, distance / 6.0f);
            if (glm::dot(dir, forward) < 0.0f)
            {
                gain *= 0.8f; // behind: a little quieter
            }
        }
        const float angle = (pan + 1.0f) * PI * 0.25f; // equal-power pan
        return {gain * std::cos(angle) * 1.414f, gain * std::sin(angle) * 1.414f};
    }

    void Start(Sound sound, Gains g, float pitch)
    {
        const SoundEntry* e = entries[static_cast<std::size_t>(sound)];
        if (!stream || !e)
        {
            return;
        }
        const SoundBuffer* buffer = bank.Pick(*e);
        const float p = bank.PitchFor(*e) * pitch;
        std::lock_guard lock(mutex);
        mixer.Play(buffer, g.left * e->volume, g.right * e->volume, p, e->bus);
    }
};

Audio::Audio() : m_impl(std::make_unique<Impl>())
{
}

Audio::~Audio()
{
    Shutdown();
}

bool Audio::Init(const std::filesystem::path& soundsDir, std::string* error)
{
    if (!m_impl->bank.Load(soundsDir, error))
    {
        return false;
    }
    for (std::size_t i = 0; i < m_impl->entries.size(); ++i)
    {
        m_impl->entries[i] = m_impl->bank.GetSound(SOUND_NAMES[i]);
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
    {
        *error = std::string("SDL audio: ") + SDL_GetError();
        return false;
    }
    m_impl->subsystem = true;
    const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, SAMPLE_RATE};
    m_impl->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &Impl::Callback, m_impl.get());
    if (!m_impl->stream)
    {
        *error = std::string("no audio device: ") + SDL_GetError();
        Shutdown();
        return false;
    }
    SDL_ResumeAudioStreamDevice(m_impl->stream);
    return true;
}

void Audio::Shutdown()
{
    if (m_impl->stream)
    {
        SDL_DestroyAudioStream(m_impl->stream); // stops the callback first
        m_impl->stream = nullptr;
    }
    if (m_impl->subsystem)
    {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        m_impl->subsystem = false;
    }
}

bool Audio::Active() const
{
    return m_impl->stream != nullptr;
}

void Audio::SetListener(const glm::vec3& position, const glm::vec3& forward)
{
    m_impl->listener = position;
    const glm::vec3 flat{forward.x, 0.0f, forward.z};
    if (glm::dot(flat, flat) > 1e-6f)
    {
        m_impl->forward = glm::normalize(flat);
    }
}

void Audio::Play(Sound sound, const glm::vec3& position, float volume, float pitch)
{
    const Gains g = m_impl->Place(position, volume, MAX_DISTANCE);
    if (g.left > 0.0f || g.right > 0.0f)
    {
        m_impl->Start(sound, g, pitch);
    }
}

void Audio::Play2D(Sound sound, float volume, float pitch)
{
    m_impl->Start(sound, {volume, volume}, pitch);
}

void Audio::SetEngines(std::span<const EngineSource> engines)
{
    if (!m_impl->stream)
    {
        return;
    }
    // The local tank first, then the nearest others.
    std::vector<const EngineSource*> order;
    order.reserve(engines.size());
    for (const EngineSource& e : engines)
    {
        if (e.local || glm::length(e.position - m_impl->listener) < ENGINE_DISTANCE)
        {
            order.push_back(&e);
        }
    }
    std::sort(order.begin(), order.end(),
              [&](const EngineSource* a, const EngineSource* b)
              {
                  if (a->local != b->local)
                  {
                      return a->local;
                  }
                  return glm::length(a->position - m_impl->listener) < glm::length(b->position - m_impl->listener);
              });
    if (order.size() > Mixer::MAX_LOOPS)
    {
        order.resize(Mixer::MAX_LOOPS);
    }
    std::lock_guard lock(m_impl->mutex);
    for (const EngineSource* e : order)
    {
        const EngineEntry* engine = m_impl->bank.GetEngine(e->chassis);
        if (!engine)
        {
            continue;
        }
        const float speed = std::clamp(e->speed, 0.0f, 1.5f);
        const float level = engine->volume * (0.55f + 0.45f * std::min(speed, 1.0f));
        const float pitch = engine->idlePitch + (engine->topPitch - engine->idlePitch) * speed;
        const Gains g = e->local ? Gains{level, level} : m_impl->Place(e->position, level * 0.8f, ENGINE_DISTANCE);
        m_impl->mixer.SetLoop(e->id, &engine->loop, g.left, g.right, pitch);
    }
    m_impl->mixer.EndLoops();
}

void Audio::SetVolumes(float master, float effects, float engines, float ui)
{
    std::lock_guard lock(m_impl->mutex);
    m_impl->mixer.SetMaster(master);
    m_impl->mixer.SetBusVolume(Bus::EFFECTS, effects);
    m_impl->mixer.SetBusVolume(Bus::ENGINES, engines);
    m_impl->mixer.SetBusVolume(Bus::USER_INTERFACE, ui);
}

} // namespace tg::audio
