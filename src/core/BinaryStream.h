#pragma once

// Little-endian binary serialization for network packets and compiled maps.
// The reader never throws: on malformed input it sets Ok() == false and returns
// zero values, so callers check Ok() once after reading a whole message.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace tg
{

class BinaryWriter
{
public:
    template <class T>
        requires std::is_integral_v<T>
    void WriteInt(T value)
    {
        using U = std::make_unsigned_t<T>;
        auto u = static_cast<U>(value);
        for (std::size_t i = 0; i < sizeof(T); ++i)
        {
            m_buffer.push_back(static_cast<std::uint8_t>(u >> (8 * i)));
        }
    }

    void WriteU8(std::uint8_t v)
    {
        WriteInt(v);
    }
    void WriteU16(std::uint16_t v)
    {
        WriteInt(v);
    }
    void WriteU32(std::uint32_t v)
    {
        WriteInt(v);
    }
    void WriteU64(std::uint64_t v)
    {
        WriteInt(v);
    }
    void WriteI32(std::int32_t v)
    {
        WriteInt(v);
    }
    void WriteI64(std::int64_t v)
    {
        WriteInt(v);
    }
    void WriteBool(bool v)
    {
        WriteU8(v ? 1 : 0);
    }
    void WriteF32(float v)
    {
        WriteInt(std::bit_cast<std::uint32_t>(v));
    }
    void WriteF64(double v)
    {
        WriteInt(std::bit_cast<std::uint64_t>(v));
    }

    // LEB128-style variable-length unsigned integer (1-10 bytes).
    void WriteVarU64(std::uint64_t v);
    // Zig-zag encoded signed variable-length integer.
    void WriteVarI64(std::int64_t v);

    void WriteBytes(std::span<const std::uint8_t> bytes);
    // Length-prefixed (varint) UTF-8 string.
    void WriteString(std::string_view s);

    [[nodiscard]] const std::vector<std::uint8_t>& GetData() const
    {
        return m_buffer;
    }
    [[nodiscard]] std::size_t Size() const
    {
        return m_buffer.size();
    }
    void Clear()
    {
        m_buffer.clear();
    }

private:
    std::vector<std::uint8_t> m_buffer;
};

class BinaryReader
{
public:
    explicit BinaryReader(std::span<const std::uint8_t> data) : m_data(data)
    {
    }

    template <class T>
        requires std::is_integral_v<T>
    T ReadInt()
    {
        if (!Require(sizeof(T)))
        {
            return T{};
        }
        using U = std::make_unsigned_t<T>;
        U u = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i)
        {
            u |= static_cast<U>(static_cast<U>(m_data[m_pos + i]) << (8 * i));
        }
        m_pos += sizeof(T);
        return static_cast<T>(u);
    }

    std::uint8_t ReadU8()
    {
        return ReadInt<std::uint8_t>();
    }
    std::uint16_t ReadU16()
    {
        return ReadInt<std::uint16_t>();
    }
    std::uint32_t ReadU32()
    {
        return ReadInt<std::uint32_t>();
    }
    std::uint64_t ReadU64()
    {
        return ReadInt<std::uint64_t>();
    }
    std::int32_t ReadI32()
    {
        return ReadInt<std::int32_t>();
    }
    std::int64_t ReadI64()
    {
        return ReadInt<std::int64_t>();
    }
    bool ReadBool()
    {
        return ReadU8() != 0;
    }
    float ReadF32()
    {
        return std::bit_cast<float>(ReadU32());
    }
    double ReadF64()
    {
        return std::bit_cast<double>(ReadU64());
    }

    std::uint64_t ReadVarU64();
    std::int64_t ReadVarI64();

    // Fills `out` completely or fails.
    void ReadBytes(std::span<std::uint8_t> out);
    // Fails if the encoded length exceeds maxLength.
    std::string ReadString(std::size_t maxLength = 64 * 1024);

    [[nodiscard]] bool Ok() const
    {
        return m_ok;
    }
    [[nodiscard]] std::size_t Position() const
    {
        return m_pos;
    }
    [[nodiscard]] std::size_t Remaining() const
    {
        return m_data.size() - m_pos;
    }
    [[nodiscard]] bool AtEnd() const
    {
        return m_pos == m_data.size();
    }

private:
    bool Require(std::size_t n)
    {
        if (!m_ok || Remaining() < n)
        {
            m_ok = false;
            return false;
        }
        return true;
    }

    std::span<const std::uint8_t> m_data;
    std::size_t m_pos = 0;
    bool m_ok = true;
};

} // namespace tg
