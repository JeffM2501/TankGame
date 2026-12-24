#include "audio/SoundBank.h"

#include "core/Json.h"

#include <algorithm>
#include <cmath>
#include <fstream>

// The decoder, compiled here (vendor/stb_vorbis/TANKGAME.md).
#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-value"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_STDIO
#include "stb_vorbis.c"
#undef L
#undef C
#undef R
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace tg::audio {

namespace {

std::optional<Bus> parseBus(std::string_view s)
{
    if (s == "effects")
        return Bus::Effects;
    if (s == "engines")
        return Bus::Engines;
    if (s == "interface")
        return Bus::Interface;
    return std::nullopt;
}

} // namespace

std::optional<SoundList> loadSoundList(const std::filesystem::path& file, std::string* error)
{
    const auto json = loadJsonFile(file, error);
    if (!json)
        return std::nullopt;
    SoundList list;
    const auto fail = [&](const std::string& why) {
        if (error)
            *error = file.generic_string() + ": " + why;
        return std::nullopt;
    };
    const auto sounds = json->find("sounds");
    if (sounds == json->end() || !sounds->is_object())
        return fail("no \"sounds\" object");
    for (const auto& [name, value] : sounds->items()) {
        SoundList::Sound s;
        if (!value.is_object())
            return fail("sound \"" + name + "\" is not an object");
        s.files = jsonGetOr(value, "files", s.files);
        if (s.files.empty())
            return fail("sound \"" + name + "\" lists no files");
        s.volume = jsonGetOr(value, "volume", s.volume);
        s.pitch = jsonGetOr(value, "pitch", s.pitch);
        s.vary = jsonGetOr(value, "vary", s.vary);
        s.length = jsonGetOr(value, "length", s.length);
        const std::string bus = jsonGetOr(value, "bus", std::string("effects"));
        const auto parsed = parseBus(bus);
        if (!parsed)
            return fail("sound \"" + name + "\": unknown bus \"" + bus + "\"");
        s.bus = *parsed;
        list.sounds[name] = std::move(s);
    }
    if (const auto engines = json->find("engines"); engines != json->end() && engines->is_object()) {
        for (const auto& [name, value] : engines->items()) {
            SoundList::Engine e;
            if (!value.is_object())
                return fail("engine \"" + name + "\" is not an object");
            e.file = jsonGetOr(value, "file", e.file);
            if (e.file.empty())
                return fail("engine \"" + name + "\" has no file");
            e.volume = jsonGetOr(value, "volume", e.volume);
            e.idlePitch = jsonGetOr(value, "idlePitch", e.idlePitch);
            e.topPitch = jsonGetOr(value, "topPitch", e.topPitch);
            list.engines[name] = std::move(e);
        }
    }
    return list;
}

std::optional<SoundBuffer> decodeOgg(const std::filesystem::path& file, std::string* error)
{
    // Read it ourselves (the path may not be ASCII), then decode from memory.
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (error)
            *error = "can't open " + file.generic_string();
        return std::nullopt;
    }
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    int channels = 0, rate = 0;
    short* pcm = nullptr;
    const int frames = stb_vorbis_decode_memory(bytes.data(), static_cast<int>(bytes.size()), &channels, &rate, &pcm);
    if (frames <= 0 || channels <= 0 || rate <= 0 || !pcm) {
        if (error)
            *error = "can't decode " + file.generic_string() + " (not Ogg Vorbis?)";
        free(pcm);
        return std::nullopt;
    }
    // Down to mono, then to the mixer's rate (linear: these are all 44.1 or 48 kHz).
    std::vector<float> mono(static_cast<std::size_t>(frames));
    for (int i = 0; i < frames; ++i) {
        float sum = 0.0f;
        for (int c = 0; c < channels; ++c)
            sum += static_cast<float>(pcm[i * channels + c]);
        mono[static_cast<std::size_t>(i)] = sum / (32768.0f * static_cast<float>(channels));
    }
    free(pcm);
    SoundBuffer out;
    if (rate == kSampleRate) {
        out.samples = std::move(mono);
        return out;
    }
    const double ratio = static_cast<double>(rate) / kSampleRate;
    const auto count = static_cast<std::size_t>(static_cast<double>(frames) / ratio);
    out.samples.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const double src = static_cast<double>(i) * ratio;
        const auto a = static_cast<std::size_t>(src);
        const std::size_t b = std::min(a + 1, mono.size() - 1);
        const float t = static_cast<float>(src - static_cast<double>(a));
        out.samples[i] = mono[a] + (mono[b] - mono[a]) * t;
    }
    return out;
}

void trimLeadingSilence(SoundBuffer& sound, float threshold)
{
    auto& s = sound.samples;
    const auto first = std::find_if(s.begin(), s.end(), [&](float x) { return std::abs(x) > threshold; });
    // Keep 2 ms before it so the attack isn't cut.
    const auto keep = static_cast<std::ptrdiff_t>(kSampleRate / 500);
    const auto from = std::max(s.begin(), first - std::min(keep, first - s.begin()));
    if (from == s.end())
        return; // all silence: leave it
    s.erase(s.begin(), from);
}

void shorten(SoundBuffer& sound, float seconds, float fade)
{
    auto& s = sound.samples;
    const auto keep = static_cast<std::size_t>(seconds * kSampleRate);
    if (keep == 0 || keep >= s.size())
        return;
    s.resize(keep);
    const std::size_t n = std::min(keep, static_cast<std::size_t>(fade * kSampleRate));
    for (std::size_t i = 0; i < n; ++i)
        s[keep - 1 - i] *= static_cast<float>(i) / static_cast<float>(n);
}

void makeSeamless(SoundBuffer& sound, float seconds)
{
    auto& s = sound.samples;
    const auto fade = static_cast<std::size_t>(seconds * kSampleRate);
    if (fade == 0 || s.size() < fade * 3)
        return;
    // The tail, faded out, laid over the head, faded in; then the tail goes.
    const std::size_t tail = s.size() - fade;
    for (std::size_t i = 0; i < fade; ++i) {
        const float t = (static_cast<float>(i) + 0.5f) / static_cast<float>(fade);
        // Equal power, so the seam doesn't dip.
        s[i] = s[i] * std::sin(t * 1.5707963f) + s[tail + i] * std::cos(t * 1.5707963f);
    }
    s.resize(tail);
}

bool SoundBank::load(const std::filesystem::path& soundsDir, std::string* error)
{
    const auto list = loadSoundList(soundsDir / "sounds.json", error);
    if (!list)
        return false;
    m_sounds.clear();
    m_engines.clear();
    m_last.clear();
    for (const auto& [name, s] : list->sounds) {
        SoundEntry e;
        e.files = s.files;
        e.volume = s.volume;
        e.pitch = s.pitch;
        e.vary = s.vary;
        e.length = s.length;
        e.bus = s.bus;
        for (const std::string& f : s.files) {
            auto buffer = decodeOgg(soundsDir / f, error);
            if (!buffer)
                return false;
            trimLeadingSilence(*buffer);
            if (s.length > 0.0f)
                shorten(*buffer, s.length);
            e.variations.push_back(std::move(*buffer));
        }
        m_sounds[name] = std::move(e);
    }
    for (const auto& [name, en] : list->engines) {
        EngineEntry e;
        e.file = en.file;
        e.volume = en.volume;
        e.idlePitch = en.idlePitch;
        e.topPitch = en.topPitch;
        auto buffer = decodeOgg(soundsDir / en.file, error);
        if (!buffer)
            return false;
        makeSeamless(*buffer);
        e.loop = std::move(*buffer);
        m_engines[name] = std::move(e);
    }
    return true;
}

const SoundEntry* SoundBank::sound(std::string_view name) const
{
    const auto it = m_sounds.find(name);
    return it == m_sounds.end() ? nullptr : &it->second;
}

const EngineEntry* SoundBank::engine(std::string_view chassis) const
{
    const auto it = m_engines.find(chassis);
    return it == m_engines.end() ? nullptr : &it->second;
}

float SoundBank::random01()
{
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return static_cast<float>(m_rng >> 8) / static_cast<float>(1u << 24);
}

const SoundBuffer* SoundBank::pick(const SoundEntry& entry)
{
    const std::size_t n = entry.variations.size();
    if (n == 0)
        return nullptr;
    std::size_t index = std::min(static_cast<std::size_t>(random01() * static_cast<float>(n)), n - 1);
    const auto last = m_last.find(&entry);
    if (n > 1 && last != m_last.end() && index == last->second)
        index = (index + 1 + static_cast<std::size_t>(random01() * static_cast<float>(n - 1))) % n;
    m_last[&entry] = index;
    return &entry.variations[index];
}

float SoundBank::pitchFor(const SoundEntry& entry)
{
    return entry.pitch * (1.0f + (random01() * 2.0f - 1.0f) * entry.vary);
}

} // namespace tg::audio
