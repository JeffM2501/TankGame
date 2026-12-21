#pragma once

// Little-endian binary serialization for network packets and compiled maps.
// The reader never throws: on malformed input it sets ok() == false and returns
// zero values, so callers check ok() once after reading a whole message.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace tg {

class BinaryWriter {
public:
    template <class T>
        requires std::is_integral_v<T>
    void writeInt(T value)
    {
        using U = std::make_unsigned_t<T>;
        auto u = static_cast<U>(value);
        for (std::size_t i = 0; i < sizeof(T); ++i)
            m_buffer.push_back(static_cast<std::uint8_t>(u >> (8 * i)));
    }

    void writeU8(std::uint8_t v) { writeInt(v); }
    void writeU16(std::uint16_t v) { writeInt(v); }
    void writeU32(std::uint32_t v) { writeInt(v); }
    void writeU64(std::uint64_t v) { writeInt(v); }
    void writeI32(std::int32_t v) { writeInt(v); }
    void writeI64(std::int64_t v) { writeInt(v); }
    void writeBool(bool v) { writeU8(v ? 1 : 0); }
    void writeF32(float v) { writeInt(std::bit_cast<std::uint32_t>(v)); }
    void writeF64(double v) { writeInt(std::bit_cast<std::uint64_t>(v)); }

    // LEB128-style variable-length unsigned integer (1-10 bytes).
    void writeVarU64(std::uint64_t v);
    // Zig-zag encoded signed variable-length integer.
    void writeVarI64(std::int64_t v);

    void writeBytes(std::span<const std::uint8_t> bytes);
    // Length-prefixed (varint) UTF-8 string.
    void writeString(std::string_view s);

    [[nodiscard]] const std::vector<std::uint8_t>& data() const { return m_buffer; }
    [[nodiscard]] std::size_t size() const { return m_buffer.size(); }
    void clear() { m_buffer.clear(); }

private:
    std::vector<std::uint8_t> m_buffer;
};

class BinaryReader {
public:
    explicit BinaryReader(std::span<const std::uint8_t> data) : m_data(data) {}

    template <class T>
        requires std::is_integral_v<T>
    T readInt()
    {
        if (!require(sizeof(T)))
            return T{};
        using U = std::make_unsigned_t<T>;
        U u = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i)
            u |= static_cast<U>(static_cast<U>(m_data[m_pos + i]) << (8 * i));
        m_pos += sizeof(T);
        return static_cast<T>(u);
    }

    std::uint8_t readU8() { return readInt<std::uint8_t>(); }
    std::uint16_t readU16() { return readInt<std::uint16_t>(); }
    std::uint32_t readU32() { return readInt<std::uint32_t>(); }
    std::uint64_t readU64() { return readInt<std::uint64_t>(); }
    std::int32_t readI32() { return readInt<std::int32_t>(); }
    std::int64_t readI64() { return readInt<std::int64_t>(); }
    bool readBool() { return readU8() != 0; }
    float readF32() { return std::bit_cast<float>(readU32()); }
    double readF64() { return std::bit_cast<double>(readU64()); }

    std::uint64_t readVarU64();
    std::int64_t readVarI64();

    // Fills `out` completely or fails.
    void readBytes(std::span<std::uint8_t> out);
    // Fails if the encoded length exceeds maxLength.
    std::string readString(std::size_t maxLength = 64 * 1024);

    [[nodiscard]] bool ok() const { return m_ok; }
    [[nodiscard]] std::size_t position() const { return m_pos; }
    [[nodiscard]] std::size_t remaining() const { return m_data.size() - m_pos; }
    [[nodiscard]] bool atEnd() const { return m_pos == m_data.size(); }

private:
    bool require(std::size_t n)
    {
        if (!m_ok || remaining() < n) {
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
