#include "core/Guid.h"

#include "core/BinaryStream.h"

#include <random>

namespace tg
{

namespace
{

std::mt19937_64& Rng()
{
    thread_local std::mt19937_64 engine = []
    {
        std::random_device rd;
        std::seed_seq seq{rd(), rd(), rd(), rd(), rd(), rd(), rd(), rd()};
        return std::mt19937_64(seq);
    }();
    return engine;
}

int HexValue(char c)
{
    if (c >= '0' && c <= '9')
    {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f')
    {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F')
    {
        return c - 'A' + 10;
    }
    return -1;
}

} // namespace

Guid Guid::Generate()
{
    Guid g{Rng()(), Rng()()};
    g.hi = (g.hi & ~0xF000ull) | 0x4000ull;                         // version 4
    g.lo = (g.lo & ~0xC000000000000000ull) | 0x8000000000000000ull; // RFC 4122 variant
    return g;
}

std::optional<Guid> Guid::Parse(std::string_view text)
{
    if (text.size() != 36 || text[8] != '-' || text[13] != '-' || text[18] != '-' || text[23] != '-')
    {
        return std::nullopt;
    }

    Guid g;
    int nibbles = 0;
    for (char c : text)
    {
        if (c == '-')
        {
            continue;
        }
        const int v = HexValue(c);
        if (v < 0)
        {
            return std::nullopt;
        }
        std::uint64_t& half = nibbles < 16 ? g.hi : g.lo;
        half = (half << 4) | static_cast<std::uint64_t>(v);
        ++nibbles;
    }
    return g;
}

std::string Guid::ToString() const
{
    static constexpr char DIGITS[] = "0123456789abcdef";
    std::string out;
    out.reserve(36);
    for (int i = 0; i < 32; ++i)
    {
        if (i == 8 || i == 12 || i == 16 || i == 20)
        {
            out.push_back('-');
        }
        const std::uint64_t half = i < 16 ? hi : lo;
        const int shift = (15 - (i % 16)) * 4;
        out.push_back(DIGITS[(half >> shift) & 0xF]);
    }
    return out;
}

void Guid::Write(BinaryWriter& out) const
{
    out.WriteU64(hi);
    out.WriteU64(lo);
}

Guid Guid::Read(BinaryReader& in)
{
    Guid g;
    g.hi = in.ReadU64();
    g.lo = in.ReadU64();
    return g;
}

} // namespace tg
