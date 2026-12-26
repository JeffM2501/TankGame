#pragma once

// The game's sound files, as `data/sounds/sounds.json` lists them: each
// sound has several recordings (variations) that play in turn at random,
// never the same one twice running, with a little random pitch; each
// chassis has an engine loop. Files are Ogg Vorbis, decoded at start-up to
// mono at the mixer's rate. Sounds are client-side only: not part of the
// content a server sends.

#include "audio/Mixer.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tg::audio
{

struct SoundEntry
{
    std::vector<SoundBuffer> variations;
    std::vector<std::string> files; // relative to the sounds folder
    float volume = 1.0f;
    float pitch = 1.0f;
    float vary = 0.04f;  // random pitch, up or down by up to this fraction
    float length = 0.0f; // seconds kept of each recording (faded out); 0: all
    Bus bus = Bus::EFFECTS;
};

struct EngineEntry
{
    SoundBuffer loop;
    std::string file;
    float volume = 0.5f;
    float idlePitch = 0.8f; // at rest
    float topPitch = 1.3f;  // at top speed
};

// The JSON alone (no decoding): which files each sound and engine names.
struct SoundList
{
    struct Sound
    {
        std::vector<std::string> files;
        float volume = 1.0f, pitch = 1.0f, vary = 0.04f, length = 0.0f;
        Bus bus = Bus::EFFECTS;
    };
    struct Engine
    {
        std::string file;
        float volume = 0.5f, idlePitch = 0.8f, topPitch = 1.3f;
    };
    std::map<std::string, Sound, std::less<>> sounds;
    std::map<std::string, Engine, std::less<>> engines;
};
std::optional<SoundList> LoadSoundList(const std::filesystem::path& file, std::string* error);

// One file decoded to mono at SAMPLE_RATE; nullopt (and why) on failure.
std::optional<SoundBuffer> DecodeOgg(const std::filesystem::path& file, std::string* error);
// Drops silence before the sound starts (a one-shot plays on its event).
void TrimLeadingSilence(SoundBuffer& sound, float threshold = 0.003f);
// Cuts a sound to `seconds`, fading out over its last `fade` seconds.
void Shorten(SoundBuffer& sound, float seconds, float fade = 0.06f);
// Makes a loop seamless: its last `seconds` are faded into its start.
void MakeSeamless(SoundBuffer& sound, float seconds = 0.08f);

class SoundBank
{
public:
    // Loads `soundsDir/sounds.json` and decodes everything it lists. A file
    // that won't decode fails the load (and says which).
    bool Load(const std::filesystem::path& soundsDir, std::string* error);

    [[nodiscard]] const SoundEntry* GetSound(std::string_view name) const;
    [[nodiscard]] const EngineEntry* GetEngine(std::string_view chassis) const;
    // A variation of `entry`, never the one picked last time.
    const SoundBuffer* Pick(const SoundEntry& entry);
    // A random pitch for one play: the entry's, varied.
    float PitchFor(const SoundEntry& entry);

    [[nodiscard]] std::size_t SoundCount() const
    {
        return m_sounds.size();
    }

private:
    std::map<std::string, SoundEntry, std::less<>> m_sounds;
    std::map<std::string, EngineEntry, std::less<>> m_engines;
    std::map<const SoundEntry*, std::size_t> m_last;
    std::uint32_t m_rng = 0x2545F491u;
    float Random01();
};

} // namespace tg::audio
