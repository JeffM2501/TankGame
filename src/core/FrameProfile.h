#pragma once

// Where a frame's time goes: named sections timed each frame (CPU work, or
// GPU work measured another way and added in), shown as their average and
// worst over the last second. For the client's performance overlay; cheap
// enough to leave on (a few clock reads a frame).

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace tg
{

class FrameProfile
{
public:
    struct Stat
    {
        std::string name;
        double averageMs = 0.0; // over the frames timed in the last window
        double worstMs = 0.0;   // any one frame in it
    };

    // Seconds of frames each reported figure covers.
    explicit FrameProfile(double window = 1.0) : m_window(window)
    {
    }

    // Adds to `name` in the frame being built (a section timed twice in a
    // frame counts both). Sections show in the order first seen.
    void Add(std::string_view name, double ms);
    // Closes the frame, `seconds` long; every `window` seconds the figures
    // are recomputed from the frames since.
    void EndFrame(double seconds);

    // The last window's figures, and its frames per second.
    [[nodiscard]] const std::vector<Stat>& Stats() const
    {
        return m_stats;
    }
    [[nodiscard]] double Fps() const
    {
        return m_fps;
    }
    [[nodiscard]] const Stat* Find(std::string_view name) const;

private:
    struct Section
    {
        std::string name;
        double frameMs = 0.0; // this frame
        double sumMs = 0.0;   // this window
        double worstMs = 0.0;
        int frames = 0; // frames timed this window
        bool timedThisFrame = false;
        bool hasLast = false;
        Stat last;
    };
    std::vector<Section> m_sections;
    std::vector<Stat> m_stats;
    double m_window;
    double m_elapsed = 0.0;
    int m_frames = 0;
    double m_fps = 0.0;
};

// Times its own lifetime into a section of a FrameProfile (or nothing, when null).
class ProfileScope
{
public:
    ProfileScope(FrameProfile* profile, std::string_view name)
        : m_profile(profile), m_name(name), m_start(std::chrono::steady_clock::now())
    {
    }
    ~ProfileScope()
    {
        if (m_profile)
        {
            m_profile->Add(
                m_name, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - m_start).count());
        }
    }
    ProfileScope(const ProfileScope&) = delete;
    ProfileScope& operator=(const ProfileScope&) = delete;

private:
    FrameProfile* m_profile;
    std::string_view m_name;
    std::chrono::steady_clock::time_point m_start;
};

} // namespace tg
