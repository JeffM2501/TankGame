#include "game/Chat.h"

#include "core/Json.h"

#include <algorithm>

namespace tg::game
{

namespace
{

constexpr char32_t INVALID = 0xFFFFFFFF;

// Decodes one code point at text[i] and moves i past it; INVALID (moving one
// byte) for a malformed, overlong or surrogate sequence.
char32_t Decode(std::string_view text, std::size_t& i)
{
    const auto byte = [&](std::size_t k)
    {
        return static_cast<unsigned char>(text[k]);
    };
    const unsigned char b0 = byte(i);
    if (b0 < 0x80)
    {
        ++i;
        return b0;
    }
    int length = 0;
    char32_t cp = 0;
    if ((b0 & 0xE0) == 0xC0)
    {
        length = 2;
        cp = b0 & 0x1F;
    }
    else if ((b0 & 0xF0) == 0xE0)
    {
        length = 3;
        cp = b0 & 0x0F;
    }
    else if ((b0 & 0xF8) == 0xF0)
    {
        length = 4;
        cp = b0 & 0x07;
    }
    else
    {
        ++i;
        return INVALID;
    }
    if (i + static_cast<std::size_t>(length) > text.size())
    {
        ++i;
        return INVALID;
    }
    for (int k = 1; k < length; ++k)
    {
        const unsigned char b = byte(i + static_cast<std::size_t>(k));
        if ((b & 0xC0) != 0x80)
        {
            ++i;
            return INVALID;
        }
        cp = (cp << 6) | (b & 0x3F);
    }
    static constexpr char32_t MIN[] = {0, 0, 0x80, 0x800, 0x10000};
    if (cp < MIN[length] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
    {
        ++i;
        return INVALID;
    }
    i += static_cast<std::size_t>(length);
    return cp;
}

void Append(std::string& out, char32_t cp)
{
    if (cp < 0x80)
    {
        out += static_cast<char>(cp);
    }
    else if (cp < 0x800)
    {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    else if (cp < 0x10000)
    {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    else
    {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

std::size_t Utf8Length(char32_t cp)
{
    return cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
}

bool IsSpace(char32_t c)
{
    return c == 0x09 || c == 0x0A || c == 0x0D || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

// Control, invisible and direction-changing characters, and noncharacters.
bool IsHidden(char32_t c)
{
    return c < 0x20 || (c >= 0x7F && c <= 0x9F) || c == 0xAD || c == 0x34F || c == 0x61C || c == 0x115F ||
           c == 0x1160 || c == 0x17B4 || c == 0x17B5 || (c >= 0x180B && c <= 0x180F) || (c >= 0x200B && c <= 0x200F) ||
           (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0x3164 ||
           (c >= 0xFE00 && c <= 0xFE0F) || c == 0xFEFF || c == 0xFFA0 || (c >= 0xFFF0 && c <= 0xFFFB) ||
           (c & 0xFFFE) == 0xFFFE || (c >= 0xFDD0 && c <= 0xFDEF) || (c >= 0xE0000 && c <= 0xE007F) ||
           (c >= 0xE0100 && c <= 0xE01EF);
}

bool IsCombining(char32_t c)
{
    return (c >= 0x300 && c <= 0x36F) || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) ||
           (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE20 && c <= 0xFE2F);
}

std::vector<char32_t> CodePoints(std::string_view text)
{
    std::vector<char32_t> out;
    for (std::size_t i = 0; i < text.size();)
    {
        if (const char32_t cp = Decode(text, i); cp != INVALID)
        {
            out.push_back(cp);
        }
    }
    return out;
}

// How a code point reads to the filter.
enum class Kind
{
    SEPARATOR,
    LETTER,
    SYMBOL,
    SKIP,
    OTHER_LETTER
};
struct Reading
{
    Kind kind = Kind::SEPARATOR;
    char letter = 0;
};

Reading Read(char32_t c)
{
    if (c >= 'a' && c <= 'z')
    {
        return {Kind::LETTER, static_cast<char>(c)};
    }
    if (c >= 'A' && c <= 'Z')
    {
        return {Kind::LETTER, static_cast<char>(c - 'A' + 'a')};
    }
    if (c >= 0xFF21 && c <= 0xFF3A) // fullwidth
    {
        return {Kind::LETTER, static_cast<char>(c - 0xFF21 + 'a')};
    }
    if (c >= 0xFF41 && c <= 0xFF5A)
    {
        return {Kind::LETTER, static_cast<char>(c - 0xFF41 + 'a')};
    }
    switch (c)
    {
    case '0':
        return {Kind::LETTER, 'o'};
    case '1':
        return {Kind::LETTER, 'i'};
    case '3':
        return {Kind::LETTER, 'e'};
    case '4':
        return {Kind::LETTER, 'a'};
    case '5':
        return {Kind::LETTER, 's'};
    case '7':
        return {Kind::LETTER, 't'};
    case '8':
        return {Kind::LETTER, 'b'};
    case '9':
        return {Kind::LETTER, 'g'};
    case '2':
    case '6':
        return {Kind::OTHER_LETTER, 0};
    // Symbols read as letters only between letters ("sh!t", not "hi!").
    case '@':
        return {Kind::SYMBOL, 'a'};
    case '$':
        return {Kind::SYMBOL, 's'};
    case '!':
    case '|':
        return {Kind::SYMBOL, 'i'};
    case '+':
        return {Kind::SYMBOL, 't'};
    case '\'':
    case 0x2019:
        return {Kind::SKIP, 0}; // apostrophes join a word ("it's")
    default:
        break;
    }
    // Latin-1 letters with accents.
    if ((c >= 0xC0 && c <= 0xC5) || (c >= 0xE0 && c <= 0xE5))
    {
        return {Kind::LETTER, 'a'};
    }
    if ((c >= 0xC8 && c <= 0xCB) || (c >= 0xE8 && c <= 0xEB))
    {
        return {Kind::LETTER, 'e'};
    }
    if ((c >= 0xCC && c <= 0xCF) || (c >= 0xEC && c <= 0xEF))
    {
        return {Kind::LETTER, 'i'};
    }
    if ((c >= 0xD2 && c <= 0xD6) || c == 0xD8 || (c >= 0xF2 && c <= 0xF6) || c == 0xF8)
    {
        return {Kind::LETTER, 'o'};
    }
    if ((c >= 0xD9 && c <= 0xDC) || (c >= 0xF9 && c <= 0xFC))
    {
        return {Kind::LETTER, 'u'};
    }
    if (c == 0xD1 || c == 0xF1)
    {
        return {Kind::LETTER, 'n'};
    }
    if (c == 0xC7 || c == 0xE7)
    {
        return {Kind::LETTER, 'c'};
    }
    if (c == 0xDD || c == 0xFD || c == 0xFF)
    {
        return {Kind::LETTER, 'y'};
    }
    if (c == 0xDF)
    {
        return {Kind::LETTER, 's'};
    }
    // Cyrillic and Greek letters that look Latin.
    switch (c)
    {
    case 0x410:
    case 0x430:
    case 0x391:
    case 0x3B1:
        return {Kind::LETTER, 'a'};
    case 0x412:
    case 0x392:
        return {Kind::LETTER, 'b'};
    case 0x421:
    case 0x441:
        return {Kind::LETTER, 'c'};
    case 0x415:
    case 0x435:
    case 0x395:
        return {Kind::LETTER, 'e'};
    case 0x41D:
    case 0x397:
        return {Kind::LETTER, 'h'};
    case 0x406:
    case 0x456:
    case 0x399:
    case 0x3B9:
        return {Kind::LETTER, 'i'};
    case 0x408:
    case 0x458:
        return {Kind::LETTER, 'j'};
    case 0x41A:
    case 0x43A:
    case 0x39A:
        return {Kind::LETTER, 'k'};
    case 0x41C:
    case 0x39C:
        return {Kind::LETTER, 'm'};
    case 0x39D:
        return {Kind::LETTER, 'n'};
    case 0x41E:
    case 0x43E:
    case 0x39F:
    case 0x3BF:
        return {Kind::LETTER, 'o'};
    case 0x420:
    case 0x440:
    case 0x3A1:
        return {Kind::LETTER, 'p'};
    case 0x405:
    case 0x455:
        return {Kind::LETTER, 's'};
    case 0x422:
    case 0x3A4:
        return {Kind::LETTER, 't'};
    case 0x3C5:
        return {Kind::LETTER, 'u'};
    case 0x3BD:
        return {Kind::LETTER, 'v'};
    case 0x425:
    case 0x445:
    case 0x3A7:
        return {Kind::LETTER, 'x'};
    case 0x423:
    case 0x443:
    case 0x3A5:
        return {Kind::LETTER, 'y'};
    default:
        break;
    }
    if (IsCombining(c))
    {
        return {Kind::SKIP, 0};
    }
    // Any other letter-like character joins words but never matches.
    if (c >= 0x100 && !IsSpace(c) && !(c >= 0x2000 && c <= 0x2BFF) && !(c >= 0x3000 && c <= 0x303F))
    {
        return {Kind::OTHER_LETTER, 0};
    }
    return {Kind::SEPARATOR, 0};
}

} // namespace

std::string CleanText(std::string_view text, std::size_t maxCodePoints, std::size_t maxBytes)
{
    std::string out;
    std::size_t count = 0;
    int combining = 0;
    bool pendingSpace = false;
    for (std::size_t i = 0; i < text.size() && count < maxCodePoints;)
    {
        const char32_t cp = Decode(text, i);
        if (cp == INVALID)
        {
            continue;
        }
        if (IsSpace(cp))
        {
            pendingSpace = !out.empty();
            combining = 0;
            continue;
        }
        if (IsHidden(cp))
        {
            continue;
        }
        if (IsCombining(cp))
        {
            if (++combining > 2) // no towers of accents
            {
                continue;
            }
        }
        else
        {
            combining = 0;
        }
        const std::size_t need = Utf8Length(cp) + (pendingSpace ? 1 : 0);
        if (out.size() + need > maxBytes || count + (pendingSpace ? 2 : 1) > maxCodePoints)
        {
            break;
        }
        if (pendingSpace)
        {
            out += ' ';
            ++count;
            pendingSpace = false;
        }
        Append(out, cp);
        ++count;
    }
    return out;
}

bool SameName(std::string_view a, std::string_view b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
                                              [](char x, char y)
                                              {
                                                  const auto lower = [](char c)
                                                  {
                                                      return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a')
                                                                                  : c;
                                                  };
                                                  return lower(x) == lower(y);
                                              });
}

bool ChatFilter::Load(const std::filesystem::path& file, std::string* error)
{
    const auto json = LoadJsonFile(file, error);
    if (!json)
    {
        return false;
    }
    const auto words = json->find("words");
    if (!json->is_object() || words == json->end() || !words->is_array())
    {
        if (error)
        {
            *error = file.generic_string() + ": expected {\"words\": [...]}";
        }
        return false;
    }
    for (const auto& w : *words)
    {
        if (w.is_string())
        {
            AddWord(w.get<std::string>());
        }
    }
    return true;
}

void ChatFilter::AddWord(std::string_view word)
{
    Word w;
    w.prefix = !word.empty() && word.back() == '*';
    if (w.prefix)
    {
        word.remove_suffix(1);
    }
    for (const char32_t cp : CodePoints(word))
    {
        const Reading r = Read(cp);
        if (r.kind != Kind::LETTER && r.kind != Kind::SYMBOL)
        {
            continue;
        }
        if (!w.runs.empty() && w.runs.back().first == r.letter)
        {
            ++w.runs.back().second;
        }
        else
        {
            w.runs.emplace_back(r.letter, 1);
        }
    }
    if (!w.runs.empty())
    {
        m_words.push_back(std::move(w));
    }
}

ChatFilter::Result ChatFilter::Apply(std::string_view text) const
{
    std::vector<char32_t> cps = CodePoints(text);
    std::vector<Reading> readings(cps.size());
    for (std::size_t i = 0; i < cps.size(); ++i)
    {
        readings[i] = Read(cps[i]);
    }
    // Neighbours, skipping what doesn't break a word.
    const auto neighbour = [&](std::size_t i, int step) -> Kind
    {
        for (std::ptrdiff_t k = static_cast<std::ptrdiff_t>(i) + step;
             k >= 0 && k < static_cast<std::ptrdiff_t>(cps.size()); k += step)
        {
            if (readings[static_cast<std::size_t>(k)].kind != Kind::SKIP)
            {
                return readings[static_cast<std::size_t>(k)].kind;
            }
        }
        return Kind::SEPARATOR;
    };
    for (std::size_t i = 0; i < cps.size(); ++i)
    {
        if (readings[i].kind == Kind::SYMBOL)
        {
            const bool inside = neighbour(i, -1) == Kind::LETTER && neighbour(i, +1) == Kind::LETTER;
            readings[i].kind = inside ? Kind::LETTER : Kind::SEPARATOR;
        }
    }

    // The letters in order, each with its place in the text and its word.
    struct Entry
    {
        char letter = 0; // 0: a letter no word can match
        std::size_t at = 0;
        int word = 0;
        bool wordStart = false, wordEnd = false;
    };
    std::vector<Entry> letters;
    std::vector<int> wordLength;
    bool inWord = false;
    for (std::size_t i = 0; i < cps.size(); ++i)
    {
        const Kind kind = readings[i].kind;
        if (kind == Kind::SKIP)
        {
            continue;
        }
        if (kind == Kind::SEPARATOR)
        {
            if (inWord)
            {
                letters.back().wordEnd = true;
            }
            inWord = false;
            continue;
        }
        Entry e;
        e.letter = kind == Kind::LETTER ? readings[i].letter : 0;
        e.at = i;
        e.wordStart = !inWord;
        if (!inWord)
        {
            wordLength.push_back(0);
        }
        e.word = static_cast<int>(wordLength.size()) - 1;
        ++wordLength.back();
        letters.push_back(e);
        inWord = true;
    }
    if (inWord)
    {
        letters.back().wordEnd = true;
    }

    Result result;
    std::vector<bool> masked(cps.size(), false);
    for (std::size_t start = 0; start < letters.size();)
    {
        std::size_t matchedEnd = 0; // one past the last letter of the longest match
        if (letters[start].wordStart)
        {
            for (const Word& w : m_words)
            {
                std::size_t p = start;
                bool ok = true;
                for (const auto& [letter, count] : w.runs)
                {
                    int run = 0;
                    while (p < letters.size() && letters[p].letter == letter)
                    {
                        ++run;
                        ++p;
                    }
                    if (run < count)
                    {
                        ok = false;
                        break;
                    }
                }
                if (!ok || p == start)
                {
                    continue;
                }
                const Entry& last = letters[p - 1];
                if (!w.prefix && !last.wordEnd)
                {
                    continue;
                }
                // Within one word, or spelled out a letter at a time ("b a d").
                bool spelled = true;
                for (std::size_t k = start; k < p; ++k)
                {
                    spelled = spelled && wordLength[static_cast<std::size_t>(letters[k].word)] == 1;
                }
                if (letters[start].word != last.word && !spelled)
                {
                    continue;
                }
                if (w.prefix && !last.wordEnd)
                {
                    // Mask the rest of the word too.
                    while (p < letters.size() && letters[p].word == last.word)
                    {
                        ++p;
                    }
                }
                matchedEnd = std::max(matchedEnd, p);
            }
        }
        if (matchedEnd == 0)
        {
            ++start;
            continue;
        }
        for (std::size_t i = letters[start].at; i <= letters[matchedEnd - 1].at; ++i)
        {
            masked[i] = !IsSpace(cps[i]) && cps[i] != ' ';
        }
        result.filtered = true;
        start = matchedEnd;
    }
    if (!result.filtered)
    {
        result.text = std::string(text);
        return result;
    }
    for (std::size_t i = 0; i < cps.size(); ++i)
    {
        Append(result.text, masked[i] ? U'*' : cps[i]);
    }
    return result;
}

bool RateLimiter::Take(std::uint64_t tick)
{
    if (m_tokens < 0)
    {
        m_tokens = m_burst;
        m_lastTick = tick;
    }
    if (m_refill > 0 && tick > m_lastTick)
    {
        const std::uint64_t earned = (tick - m_lastTick) / m_refill;
        m_tokens = static_cast<int>(std::min<std::uint64_t>(static_cast<std::uint64_t>(m_burst),
                                                            static_cast<std::uint64_t>(m_tokens) + earned));
        m_lastTick = m_tokens == m_burst ? tick : m_lastTick + earned * m_refill;
    }
    if (m_tokens <= 0)
    {
        return false;
    }
    --m_tokens;
    return true;
}

} // namespace tg::game
