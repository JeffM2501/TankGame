#pragma once

// BLAKE3 content hashes used to address cached assets (textures, audio, models).

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace tg {

struct ContentHash {
    std::array<std::uint8_t, 32> bytes{};

    [[nodiscard]] std::string toHex() const;
    auto operator<=>(const ContentHash&) const = default;
};

ContentHash hashBytes(std::span<const std::uint8_t> data);
// Streams the file; returns nullopt if it can't be read.
std::optional<ContentHash> hashFile(const std::filesystem::path& file);

} // namespace tg
