#include "audio/Mixer.h"

#include <algorithm>
#include <cmath>

namespace tg::audio
{

namespace
{

float Level(float left, float right)
{
    return std::max(left, right);
}

// Linear interpolation between samples; `wrap` for loops.
float SampleAt(const std::vector<float>& s, double position, bool wrap)
{
    const auto index = static_cast<std::size_t>(position);
    const float frac = static_cast<float>(position - static_cast<double>(index));
    const std::size_t next = index + 1 < s.size() ? index + 1 : (wrap ? 0 : index);
    return s[index] + (s[next] - s[index]) * frac;
}

} // namespace

bool Mixer::Play(const SoundBuffer* sound, float left, float right, float pitch, Bus bus)
{
    if (!sound || sound->samples.size() < 2 || Level(left, right) <= 1e-4f)
    {
        return false;
    }
    const Voice v{sound, 0.0, std::clamp(pitch, 0.25f, 4.0f), left, right, bus};
    if (m_voices.size() < MAX_VOICES)
    {
        m_voices.push_back(v);
        return true;
    }
    auto quietest = std::min_element(m_voices.begin(), m_voices.end(),
                                     [](const Voice& a, const Voice& b)
                                     {
                                         return Level(a.left, a.right) < Level(b.left, b.right);
                                     });
    if (Level(quietest->left, quietest->right) >= Level(left, right))
    {
        return false;
    }
    *quietest = v;
    return true;
}

bool Mixer::SetLoop(std::uint32_t key, const SoundBuffer* sound, float left, float right, float pitch)
{
    if (!sound || sound->samples.size() < 2)
    {
        return false;
    }
    auto it = std::find_if(m_loops.begin(), m_loops.end(),
                           [&](const Loop& l)
                           {
                               return l.key == key;
                           });
    if (it == m_loops.end())
    {
        if (m_loops.size() >= MAX_LOOPS)
        {
            return false;
        }
        Loop l;
        l.key = key;
        l.sound = sound;
        // Start somewhere along the loop, so tanks of one kind don't phase.
        l.position = static_cast<double>((key * 7919u) % sound->samples.size());
        l.pitch = std::clamp(pitch, 0.25f, 4.0f);
        m_loops.push_back(l);
        it = m_loops.end() - 1;
    }
    if (it->sound != sound)
    {
        it->sound = sound;
        it->position = std::fmod(it->position, static_cast<double>(sound->samples.size()));
    }
    it->targetLeft = left;
    it->targetRight = right;
    it->targetPitch = std::clamp(pitch, 0.25f, 4.0f);
    it->touched = true;
    return true;
}

void Mixer::EndLoops()
{
    for (Loop& l : m_loops)
    {
        if (!l.touched)
        {
            l.targetLeft = l.targetRight = 0.0f;
        }
        l.touched = false;
    }
}

void Mixer::SetMaster(float volume)
{
    m_master = std::clamp(volume, 0.0f, 2.0f);
}

void Mixer::SetBusVolume(Bus bus, float volume)
{
    m_bus[static_cast<std::size_t>(bus)] = std::clamp(volume, 0.0f, 2.0f);
}

void Mixer::Mix(std::span<float> out)
{
    const std::size_t frames = out.size() / 2;
    for (Voice& v : m_voices)
    {
        const std::vector<float>& s = v.sound->samples;
        const float bus = m_bus[static_cast<std::size_t>(v.bus)];
        const float l = v.left * bus, r = v.right * bus;
        for (std::size_t i = 0; i < frames; ++i)
        {
            if (v.position + 1.0 >= static_cast<double>(s.size()))
            {
                v.position = static_cast<double>(s.size());
                break;
            }
            const float x = SampleAt(s, v.position, false);
            out[2 * i] += x * l;
            out[2 * i + 1] += x * r;
            v.position += v.pitch;
        }
    }
    std::erase_if(m_voices,
                  [](const Voice& v)
                  {
                      return v.position + 1.0 >= static_cast<double>(v.sound->samples.size());
                  });

    // Loops glide to their targets over this block (about 10 ms), so
    // changes don't click.
    const float engines = m_bus[static_cast<std::size_t>(Bus::ENGINES)];
    const float step = frames > 0 ? 1.0f / static_cast<float>(frames) : 1.0f;
    for (Loop& lp : m_loops)
    {
        const std::vector<float>& s = lp.sound->samples;
        const double size = static_cast<double>(s.size());
        const float l0 = lp.left, r0 = lp.right, p0 = lp.pitch;
        // Each block moves a fifth of the way: a smooth glide of ~50 ms.
        const float l1 = l0 + (lp.targetLeft - l0) * 0.2f, r1 = r0 + (lp.targetRight - r0) * 0.2f;
        const float p1 = p0 + (lp.targetPitch - p0) * 0.2f;
        for (std::size_t i = 0; i < frames; ++i)
        {
            const float t = static_cast<float>(i) * step;
            const float x = SampleAt(s, lp.position, true) * engines;
            out[2 * i] += x * (l0 + (l1 - l0) * t);
            out[2 * i + 1] += x * (r0 + (r1 - r0) * t);
            lp.position += p0 + (p1 - p0) * t;
            if (lp.position >= size)
            {
                lp.position -= size;
            }
        }
        lp.left = l1;
        lp.right = r1;
        lp.pitch = p1;
    }
    std::erase_if(m_loops,
                  [](const Loop& l)
                  {
                      return l.targetLeft == 0.0f && l.targetRight == 0.0f && Level(l.left, l.right) < 1e-3f;
                  });

    for (float& x : out)
    {
        x = std::tanh(x * m_master); // soft limit
    }
}

} // namespace tg::audio
