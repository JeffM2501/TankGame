#include "core/Hash.h"

#include "core/DataFiles.h"

#include <blake3.h>

#include <fstream>
#include <vector>

namespace tg
{

std::string ContentHash::ToHex() const
{
    static constexpr char DIGITS[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (std::uint8_t b : bytes)
    {
        out.push_back(DIGITS[b >> 4]);
        out.push_back(DIGITS[b & 0xF]);
    }
    return out;
}

ContentHash HashBytes(std::span<const std::uint8_t> data)
{
    blake3_hasher hasher;
    blake3_hasher_init(&hasher);
    blake3_hasher_update(&hasher, data.data(), data.size());
    ContentHash h;
    blake3_hasher_finalize(&hasher, h.bytes.data(), h.bytes.size());
    return h;
}

std::optional<ContentHash> HashFile(const std::filesystem::path& file)
{
    NeedDataFile(file);
    std::ifstream in(file, std::ios::binary);
    if (!in)
    {
        return std::nullopt;
    }

    blake3_hasher hasher;
    blake3_hasher_init(&hasher);
    std::vector<char> buffer(64 * 1024);
    while (in)
    {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto got = in.gcount();
        if (got > 0)
        {
            blake3_hasher_update(&hasher, buffer.data(), static_cast<std::size_t>(got));
        }
    }
    if (in.bad())
    {
        return std::nullopt;
    }

    ContentHash h;
    blake3_hasher_finalize(&hasher, h.bytes.data(), h.bytes.size());
    return h;
}

} // namespace tg
