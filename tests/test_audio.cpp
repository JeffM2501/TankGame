// Audio (Phase 11 milestone 5): the shipped sounds and the mixer. No audio
// device is opened; the mixer runs on its own.

#include "audio/Audio.h"
#include "audio/Mixer.h"
#include "audio/SoundBank.h"
#include "core/Paths.h"
#include "sim/Defs.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace tg;
using namespace tg::audio;

namespace {

SoundBuffer tone(float seconds, float amplitude = 0.5f)
{
    SoundBuffer s;
    s.samples.resize(static_cast<std::size_t>(seconds * kSampleRate));
    for (std::size_t i = 0; i < s.samples.size(); ++i)
        s.samples[i] = amplitude * std::sin(static_cast<float>(i) * 0.05f);
    return s;
}

} // namespace

TEST_CASE("Every sound event and chassis has recordings that decode")
{
    const auto dir = findDataDir();
    REQUIRE(dir);
    const std::filesystem::path sounds = *dir / "sounds";
    std::string error;
    const auto list = loadSoundList(sounds / "sounds.json", &error);
    REQUIRE_MESSAGE(list, error);

    // Every sound the game plays is listed.
    for (int i = 0; i < static_cast<int>(Sound::Count); ++i) {
        const std::string_view name = soundName(static_cast<Sound>(i));
        CAPTURE(name);
        REQUIRE_FALSE(name.empty());
        CHECK(list->sounds.contains(name));
    }
    // And nothing listed goes unplayed.
    for (const auto& [name, s] : list->sounds) {
        bool used = false;
        for (int i = 0; i < static_cast<int>(Sound::Count); ++i)
            used |= soundName(static_cast<Sound>(i)) == name;
        CHECK_MESSAGE(used, name);
    }

    // Every chassis has an engine loop.
    const auto defs = sim::loadDefs(*dir, &error);
    REQUIRE_MESSAGE(defs, error);
    for (const auto& [id, chassis] : defs->chassis) {
        CAPTURE(id);
        CHECK(list->engines.contains(id));
    }

    // Everything decodes, is audible, and each recording has its licence on record.
    SoundBank bank;
    REQUIRE_MESSAGE(bank.load(sounds, &error), error);
    std::ifstream licences(sounds / "LICENSES.md");
    const std::string record((std::istreambuf_iterator<char>(licences)), std::istreambuf_iterator<char>());
    std::size_t effects = 0;
    for (const auto& [name, s] : list->sounds) {
        CAPTURE(name);
        const SoundEntry* entry = bank.sound(name);
        REQUIRE(entry != nullptr);
        CHECK(entry->variations.size() == s.files.size());
        if (s.bus == Bus::Effects) {
            CHECK(entry->variations.size() >= 3); // several variations per effect
            ++effects;
        }
        for (std::size_t v = 0; v < entry->variations.size(); ++v) {
            CAPTURE(s.files[v]);
            const auto& samples = entry->variations[v].samples;
            REQUIRE(samples.size() > kSampleRate / 100); // longer than 10 ms
            const float peak = std::abs(*std::max_element(samples.begin(), samples.end(),
                                                          [](float a, float b) { return std::abs(a) < std::abs(b); }));
            CHECK(peak > 0.05f);
            const std::string folder = s.files[v].substr(0, s.files[v].find('/'));
            CHECK(record.find("`" + folder + "/`") != std::string::npos);
        }
    }
    CHECK(effects > 8);
    for (const auto& [id, e] : list->engines) {
        const EngineEntry* engine = bank.engine(id);
        REQUIRE(engine != nullptr);
        CHECK(engine->loop.seconds() > 1.0f);
        CHECK(engine->idlePitch < engine->topPitch);
    }
}

TEST_CASE("Variations don't repeat back to back")
{
    SoundEntry entry;
    for (int i = 0; i < 3; ++i)
        entry.variations.push_back(tone(0.1f));
    SoundBank bank;
    const SoundBuffer* last = nullptr;
    std::vector<int> counts(3, 0);
    for (int i = 0; i < 300; ++i) {
        const SoundBuffer* b = bank.pick(entry);
        REQUIRE(b != nullptr);
        CHECK(b != last);
        last = b;
        ++counts[static_cast<std::size_t>(b - entry.variations.data())];
        const float p = bank.pitchFor(entry);
        CHECK(p >= entry.pitch * (1.0f - entry.vary) - 1e-5f);
        CHECK(p <= entry.pitch * (1.0f + entry.vary) + 1e-5f);
    }
    for (int c : counts)
        CHECK(c > 50); // all of them get played
}

TEST_CASE("Loading helpers: silence trimmed, sounds shortened, loops seamless")
{
    SoundBuffer s;
    s.samples.assign(kSampleRate / 10, 0.0f); // 100 ms of silence
    const SoundBuffer body = tone(0.5f);
    s.samples.insert(s.samples.end(), body.samples.begin(), body.samples.end());
    trimLeadingSilence(s);
    CHECK(s.seconds() == doctest::Approx(0.502f).epsilon(0.01));

    shorten(s, 0.2f);
    CHECK(s.seconds() == doctest::Approx(0.2f).epsilon(0.01));
    CHECK(std::abs(s.samples.back()) < 0.01f); // faded out

    // A ramp has a jump where it wraps; made seamless, the wrap is small.
    SoundBuffer ramp;
    for (int i = 0; i < kSampleRate; ++i)
        ramp.samples.push_back(static_cast<float>(i) / kSampleRate - 0.5f);
    makeSeamless(ramp, 0.1f);
    CHECK(ramp.seconds() == doctest::Approx(0.9f).epsilon(0.01));
    CHECK(std::abs(ramp.samples.back() - ramp.samples.front()) < 0.01f);
}

TEST_CASE("Mixer: the voice cap holds, the quietest give way, buses scale")
{
    const SoundBuffer s = tone(2.0f);
    Mixer mixer;
    for (int i = 0; i < 500; ++i)
        mixer.play(&s, 0.1f, 0.1f, 1.0f, Bus::Effects);
    CHECK(mixer.voiceCount() == Mixer::kMaxVoices);
    CHECK_FALSE(mixer.play(&s, 0.05f, 0.05f, 1.0f, Bus::Effects)); // quieter than all: dropped
    CHECK(mixer.play(&s, 0.9f, 0.9f, 1.0f, Bus::Effects));          // louder: takes a place
    CHECK(mixer.voiceCount() == Mixer::kMaxVoices);
    CHECK_FALSE(mixer.play(&s, 0.0f, 0.0f, 1.0f, Bus::Effects));    // silent: never

    std::vector<float> out(2 * 480, 0.0f);
    mixer.mix(out);
    for (float x : out) {
        CHECK(std::isfinite(x));
        CHECK(std::abs(x) <= 1.0f); // limited, however many voices
    }

    // Loops: capped, fade in, and fade out once no longer set.
    for (std::uint32_t id = 1; id <= 20; ++id)
        mixer.setLoop(id, &s, 0.3f, 0.3f, 1.0f);
    CHECK(mixer.loopCount() == Mixer::kMaxLoops);
    mixer.endLoops();
    for (int block = 0; block < 10; ++block) {
        for (std::uint32_t id = 1; id <= 2; ++id)
            mixer.setLoop(id, &s, 0.3f, 0.3f, 1.0f);
        mixer.endLoops();
        std::fill(out.begin(), out.end(), 0.0f);
        mixer.mix(out);
    }
    for (int block = 0; block < 60; ++block) {
        for (std::uint32_t id = 1; id <= 2; ++id)
            mixer.setLoop(id, &s, 0.3f, 0.3f, 1.0f);
        mixer.endLoops();
        std::fill(out.begin(), out.end(), 0.0f);
        mixer.mix(out);
    }
    CHECK(mixer.loopCount() == 2); // the others went quiet and were dropped

    // A bus at zero is silent.
    Mixer quiet;
    quiet.setBusVolume(Bus::Interface, 0.0f);
    quiet.play(&s, 1.0f, 1.0f, 1.0f, Bus::Interface);
    std::fill(out.begin(), out.end(), 0.0f);
    quiet.mix(out);
    CHECK(*std::max_element(out.begin(), out.end()) == 0.0f);
    quiet.setBusVolume(Bus::Interface, 1.0f);
    std::fill(out.begin(), out.end(), 0.0f);
    quiet.mix(out);
    CHECK(*std::max_element(out.begin(), out.end()) > 0.1f);
}

TEST_CASE("32 tanks firing: the mixer stays within its voices")
{
    const SoundBuffer shot = tone(1.2f, 0.8f), engine = tone(1.0f, 0.3f);
    Mixer mixer;
    std::vector<float> out(2 * 512);
    std::size_t maxVoices = 0, maxLoops = 0;
    for (int block = 0; block < 94 * 30; ++block) { // 30 s of ~10.7 ms blocks
        for (int tank = 0; tank < 32; ++tank) {
            if ((block + tank * 3) % 35 == 0) { // about 2.7 shots a second each
                const float gain = 1.0f / (1.0f + static_cast<float>(tank));
                mixer.play(&shot, gain, gain, 1.0f, Bus::Effects);
            }
            mixer.setLoop(static_cast<std::uint32_t>(tank + 1), &engine, 0.2f, 0.2f, 1.0f);
        }
        mixer.endLoops();
        std::fill(out.begin(), out.end(), 0.0f);
        mixer.mix(out);
        maxVoices = std::max(maxVoices, mixer.voiceCount());
        maxLoops = std::max(maxLoops, mixer.loopCount());
    }
    CHECK(maxVoices == Mixer::kMaxVoices);
    CHECK(maxLoops == Mixer::kMaxLoops);
}
