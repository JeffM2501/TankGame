#include "core/FrameProfile.h"

#include <algorithm>
#include <utility>

namespace tg
{

void FrameProfile::Add(std::string_view name, double ms)
{
    auto it = std::find_if(m_sections.begin(), m_sections.end(),
                           [&](const Section& s)
                           {
                               return s.name == name;
                           });
    if (it == m_sections.end())
    {
        Section section;
        section.name = std::string(name);
        m_sections.push_back(std::move(section));
        it = m_sections.end() - 1;
    }
    it->frameMs += ms;
    it->timedThisFrame = true;
}

void FrameProfile::EndFrame(double seconds)
{
    for (Section& s : m_sections)
    {
        if (s.timedThisFrame)
        {
            s.sumMs += s.frameMs;
            s.worstMs = std::max(s.worstMs, s.frameMs);
            ++s.frames;
        }
        s.frameMs = 0.0;
        s.timedThisFrame = false;
    }
    ++m_frames;
    m_elapsed += seconds;
    if (m_elapsed < m_window - 1e-9) // frames of 0.1 s add up to just under 1
    {
        return;
    }
    m_stats.clear();
    m_fps = m_elapsed > 0.0 ? m_frames / m_elapsed : 0.0;
    for (Section& s : m_sections)
    {
        // A section not timed this window (say, GPU figures measured now and
        // then) keeps its last figures.
        if (s.frames > 0)
        {
            s.last = {s.name, s.sumMs / s.frames, s.worstMs};
            s.hasLast = true;
        }
        if (s.hasLast)
        {
            m_stats.push_back(s.last);
        }
        s.sumMs = s.worstMs = 0.0;
        s.frames = 0;
    }
    m_frames = 0;
    m_elapsed = 0.0;
}

const FrameProfile::Stat* FrameProfile::Find(std::string_view name) const
{
    const auto it = std::find_if(m_stats.begin(), m_stats.end(),
                                 [&](const Stat& s)
                                 {
                                     return s.name == name;
                                 });
    return it == m_stats.end() ? nullptr : &*it;
}

} // namespace tg
