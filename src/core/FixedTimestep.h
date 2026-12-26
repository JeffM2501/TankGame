#pragma once

// Accumulator for running the simulation at a fixed tick rate while rendering
// at whatever rate the display allows.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>

namespace tg
{

class FixedTimestep
{
public:
    explicit FixedTimestep(double ticksPerSecond, int maxTicksPerAdvance = 8)
        : m_step(1.0 / ticksPerSecond), m_maxTicks(maxTicksPerAdvance)
    {
    }

    // Adds elapsed real time and returns how many ticks to simulate now.
    // If we fall too far behind (e.g. a debugger pause), the backlog is dropped
    // instead of trying to catch up all at once.
    int Advance(double elapsedSeconds)
    {
        m_accumulator += std::max(0.0, elapsedSeconds);
        int ticks = 0;
        while (m_accumulator >= m_step && ticks < m_maxTicks)
        {
            m_accumulator -= m_step;
            ++ticks;
        }
        if (m_accumulator >= m_step)
        {
            m_accumulator = std::fmod(m_accumulator, m_step);
        }
        m_tickCount += static_cast<std::uint64_t>(ticks);
        return ticks;
    }

    // Fraction (0..1) of the way to the next tick, for render interpolation.
    [[nodiscard]] double Alpha() const
    {
        return m_accumulator / m_step;
    }
    // Seconds until the next tick is due.
    [[nodiscard]] double TimeUntilNextTick() const
    {
        return m_step - m_accumulator;
    }
    [[nodiscard]] double StepSeconds() const
    {
        return m_step;
    }
    [[nodiscard]] std::uint64_t TickCount() const
    {
        return m_tickCount;
    }

private:
    double m_step;
    int m_maxTicks;
    double m_accumulator = 0.0;
    std::uint64_t m_tickCount = 0;
};

// Monotonic seconds since an arbitrary start point.
inline double MonotonicSeconds()
{
    using Clock = std::chrono::steady_clock;
    static const auto start = Clock::now();
    return std::chrono::duration<double>(Clock::now() - start).count();
}

} // namespace tg
