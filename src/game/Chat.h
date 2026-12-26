#pragma once

// Chat text rules shared by the server and the client: cleaning untrusted
// text, the word filter, and the per-player rate limit.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace tg::game
{

// Untrusted UTF-8 made safe to show and relay: invalid sequences, control
// characters, and invisible or direction-changing characters (zero-width
// spaces and joiners, bidi overrides, soft hyphens, byte-order marks) are
// dropped; every kind of space becomes one ASCII space, runs of spaces
// collapse and the ends are trimmed. At most maxCodePoints code points and
// maxBytes bytes are kept (never splitting a character).
[[nodiscard]] std::string CleanText(std::string_view text, std::size_t maxCodePoints, std::size_t maxBytes);

// Equal ignoring ASCII case (names, commands).
[[nodiscard]] bool SameName(std::string_view a, std::string_view b);

// A word filter. Words match whole words, ignoring case, accents, common
// look-alike letters and digits (0 for o, 4 or @ for a, Cyrillic a, and so
// on), letters repeated ("baaad" matches "bad") and spaces or punctuation
// between letters ("b a d", "b.a.d"). A word ending in '*' also matches as the
// start of a longer word ("bad*" matches "badness"). Matches are replaced
// with '*', one per character.
class ChatFilter
{
public:
    // Reads {"words": [...]} from a JSON file. False (and *error) if it doesn't parse.
    bool Load(const std::filesystem::path& file, std::string* error);
    void AddWord(std::string_view word);
    [[nodiscard]] std::size_t WordCount() const
    {
        return m_words.size();
    }

    struct Result
    {
        std::string text;
        bool filtered = false; // something was masked
    };
    [[nodiscard]] Result Apply(std::string_view text) const;

private:
    struct Word
    {
        std::vector<std::pair<char, int>> runs; // letters and how often each repeats
        bool prefix = false;
    };
    std::vector<Word> m_words;
};

// A token bucket for traffic: up to `burst` at once, then `perTick`. Full to
// begin with.
class Budget
{
public:
    Budget(double burst, double perTick) : m_burst(burst), m_perTick(perTick), m_left(burst)
    {
    }
    // Spends `cost` if there is that much left; false (and spends nothing) if not.
    bool Take(std::uint64_t tick, double cost)
    {
        if (tick > m_lastTick)
        {
            m_left = std::min(m_burst, m_left + m_perTick * static_cast<double>(tick - m_lastTick));
            m_lastTick = tick;
        }
        if (m_left < cost)
        {
            return false;
        }
        m_left -= cost;
        return true;
    }

private:
    double m_burst;
    double m_perTick;
    double m_left;
    std::uint64_t m_lastTick = 0;
};

// A token bucket: `burst` messages at once, then one every `refillTicks`.
class RateLimiter
{
public:
    RateLimiter(int burst = 5, std::uint64_t refillTicks = 90) : m_burst(burst), m_refill(refillTicks)
    {
    }
    // True (and spends a token) if a message may go out at this tick.
    bool Take(std::uint64_t tick);

private:
    int m_burst;
    std::uint64_t m_refill;
    int m_tokens = -1; // -1: full, set on first use
    std::uint64_t m_lastTick = 0;
};

} // namespace tg::game
