#pragma once

// 128-bit globally unique identifier (random, RFC 4122 version 4) used for map
// entities, prefabs and assets. Text form: xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx.

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace tg
{

class BinaryWriter;
class BinaryReader;

struct Guid
{
    std::uint64_t hi = 0;
    std::uint64_t lo = 0;

    static Guid Generate();
    static std::optional<Guid> Parse(std::string_view text);

    [[nodiscard]] bool IsNull() const
    {
        return hi == 0 && lo == 0;
    }
    [[nodiscard]] std::string ToString() const;

    void Write(BinaryWriter& out) const;
    static Guid Read(BinaryReader& in);

    auto operator<=>(const Guid&) const = default;
};

} // namespace tg

template <>
struct std::hash<tg::Guid>
{
    std::size_t operator()(const tg::Guid& g) const noexcept
    {
        return std::hash<std::uint64_t>{}(g.hi ^ (g.lo * 0x9E3779B97F4A7C15ull));
    }
};
