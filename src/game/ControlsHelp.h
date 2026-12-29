#pragma once

// When the list of controls shows over a match. In a player's first one it
// comes up by itself and leaves once they have driven, aimed and fired (or
// put it away with its key); after that only its key brings it up, and it
// stays until the key is pressed again. It never takes the mouse or the keys.

#include <cmath>

namespace tg::game
{

class ControlsHelp
{
public:
    static constexpr float AIM_ENOUGH = 0.6f;     // radians the turret is moved, in all
    static constexpr float LINGER_SECONDS = 2.5f; // the last tick mark is seen before it goes

    // A match starts. `learned`: the player has been through this before.
    void StartMatch(bool learned)
    {
        *this = {};
        m_open = m_lesson = !learned;
    }
    void Close()
    {
        *this = {};
    }
    // The key. True if that ended the first match's lesson: don't show it by itself again.
    [[nodiscard]] bool Toggle()
    {
        const bool lesson = m_lesson;
        const bool open = !m_open;
        *this = {};
        m_open = open;
        return lesson;
    }

    void Drove()
    {
        m_drove = m_drove || m_lesson;
    }
    void Aimed(float radians)
    {
        if (m_lesson)
        {
            m_aimed += std::abs(radians);
        }
    }
    void Fired()
    {
        m_fired = m_fired || m_lesson;
    }
    // True once, when the lesson is over and the list has gone.
    [[nodiscard]] bool Update(float dt)
    {
        if (!m_lesson || !HasDriven() || !HasAimed() || !HasFired())
        {
            return false;
        }
        m_linger += dt;
        if (m_linger < LINGER_SECONDS)
        {
            return false;
        }
        Close();
        return true;
    }

    [[nodiscard]] bool Open() const
    {
        return m_open;
    }
    [[nodiscard]] bool Lesson() const
    {
        return m_lesson;
    }
    [[nodiscard]] bool HasDriven() const
    {
        return m_drove;
    }
    [[nodiscard]] bool HasAimed() const
    {
        return m_aimed >= AIM_ENOUGH;
    }
    [[nodiscard]] bool HasFired() const
    {
        return m_fired;
    }

private:
    bool m_open = false;
    bool m_lesson = false;
    bool m_drove = false, m_fired = false;
    float m_aimed = 0.0f;
    float m_linger = 0.0f;
};

} // namespace tg::game
