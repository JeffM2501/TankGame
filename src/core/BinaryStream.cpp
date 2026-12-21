#include "core/BinaryStream.h"

#include <algorithm>

namespace tg {

void BinaryWriter::writeVarU64(std::uint64_t v)
{
    while (v >= 0x80) {
        m_buffer.push_back(static_cast<std::uint8_t>(v) | 0x80);
        v >>= 7;
    }
    m_buffer.push_back(static_cast<std::uint8_t>(v));
}

void BinaryWriter::writeVarI64(std::int64_t v)
{
    const auto zigzag = (static_cast<std::uint64_t>(v) << 1) ^ static_cast<std::uint64_t>(v >> 63);
    writeVarU64(zigzag);
}

void BinaryWriter::writeBytes(std::span<const std::uint8_t> bytes)
{
    m_buffer.insert(m_buffer.end(), bytes.begin(), bytes.end());
}

void BinaryWriter::writeString(std::string_view s)
{
    writeVarU64(s.size());
    const auto* p = reinterpret_cast<const std::uint8_t*>(s.data());
    m_buffer.insert(m_buffer.end(), p, p + s.size());
}

std::uint64_t BinaryReader::readVarU64()
{
    std::uint64_t result = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        if (!require(1))
            return 0;
        const std::uint8_t byte = m_data[m_pos++];
        // The 10th byte may only contribute the top bit.
        if (shift == 63 && byte > 1) {
            m_ok = false;
            return 0;
        }
        result |= static_cast<std::uint64_t>(byte & 0x7F) << shift;
        if ((byte & 0x80) == 0)
            return result;
    }
    m_ok = false;
    return 0;
}

std::int64_t BinaryReader::readVarI64()
{
    const std::uint64_t z = readVarU64();
    return static_cast<std::int64_t>((z >> 1) ^ (~(z & 1) + 1));
}

void BinaryReader::readBytes(std::span<std::uint8_t> out)
{
    if (!require(out.size())) {
        std::fill(out.begin(), out.end(), std::uint8_t{0});
        return;
    }
    std::copy_n(m_data.begin() + static_cast<std::ptrdiff_t>(m_pos), out.size(), out.begin());
    m_pos += out.size();
}

std::string BinaryReader::readString(std::size_t maxLength)
{
    const std::uint64_t length = readVarU64();
    if (!m_ok || length > maxLength || !require(static_cast<std::size_t>(length))) {
        m_ok = false;
        return {};
    }
    std::string s(reinterpret_cast<const char*>(m_data.data() + m_pos), static_cast<std::size_t>(length));
    m_pos += static_cast<std::size_t>(length);
    return s;
}

} // namespace tg
