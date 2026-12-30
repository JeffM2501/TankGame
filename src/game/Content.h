#pragma once

// Content by hash. A server room offers a package: the compiled map, the
// model files it places and the tank kit's models, announced as a manifest in
// the Welcome. A client takes each entry from its own data folder when the
// hash matches, then from its cache, and downloads the rest from the server,
// checking sizes and hashes; downloads go into the cache for next time.

#include "core/Hash.h"
#include "net/Messages.h"
#include "sim/MapBinary.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tg::game
{

// What a server offers: the manifest (entry 0 the map) and each entry's bytes.
struct ContentPackage
{
    std::vector<net::ManifestEntry> manifest;
    std::vector<std::vector<std::uint8_t>> files;

    [[nodiscard]] std::uint64_t TotalBytes() const;
};

// The compiled map, named mapName, and the model files its manifest lists,
// read from modelDir and checked against the manifest; then the tank models
// (sim::TankVisuals::ModelNames) from tankModelDir, those the map doesn't already list.
std::optional<ContentPackage> BuildContentPackage(const sim::CompiledMap& map, const std::string& mapName,
                                                  const std::filesystem::path& modelDir, std::string* error = nullptr,
                                                  std::span<const std::string> tankModels = {},
                                                  const std::filesystem::path& tankModelDir = {});

// Checks a manifest a server sent: entry 0 and only entry 0 is the map, valid
// names, no duplicates, sizes within the limits. Returns an empty string or why not.
std::string CheckManifest(const std::vector<net::ManifestEntry>& manifest);

// Files in a folder named by their hash (<hex>.tgmap, <hex>.glb). Reading
// checks the hash, so a damaged file is a miss (and is removed).
class ContentCache
{
public:
    explicit ContentCache(std::filesystem::path dir) : m_dir(std::move(dir))
    {
    }

    [[nodiscard]] std::optional<std::vector<std::uint8_t>> Read(const net::ManifestEntry& entry) const;
    bool Store(const net::ManifestEntry& entry, std::span<const std::uint8_t> bytes,
               std::string* error = nullptr) const;
    [[nodiscard]] std::filesystem::path PathOf(const net::ManifestEntry& entry) const;
    [[nodiscard]] const std::filesystem::path& Dir() const
    {
        return m_dir;
    }

private:
    std::filesystem::path m_dir;
};

// A client fetching a Welcome's manifest.
class ContentDownload
{
public:
    // An entry's bytes from the client's own data, or nullopt (they are checked
    // against the manifest's hash, so a different local file just doesn't count).
    using LocalSource = std::function<std::optional<std::vector<std::uint8_t>>(const net::ManifestEntry&)>;

    // cache may be null (nothing cached, nothing stored).
    // standsIn: says that our own file counts as an entry's though its hash
    // differs (the browser version has the same models with smaller pictures).
    using StandsIn = std::function<bool(const net::ManifestEntry&)>;
    ContentDownload(std::vector<net::ManifestEntry> manifest, LocalSource local, const ContentCache* cache,
                    StandsIn standsIn = {});

    // Checks the manifest and finds what it can without the network. Returns
    // the ContentRequest to send (reliably), empty when nothing is missing, or
    // nullopt if the manifest is unacceptable (see Error()).
    std::optional<std::vector<std::uint8_t>> begin();
    // Takes a ContentChunk packet; returns false for any other packet. A chunk
    // out of order, past the entry's size or for an entry not requested, or a
    // finished file whose hash differs, fails the download.
    bool OnPacket(std::span<const std::uint8_t> bytes);

    [[nodiscard]] bool Done() const
    {
        return !m_failed && m_begun && m_missing == 0;
    }
    [[nodiscard]] bool Failed() const
    {
        return m_failed;
    }
    [[nodiscard]] const std::string& Error() const
    {
        return m_error;
    }
    // Something that went wrong without failing the download (a file that couldn't be cached).
    [[nodiscard]] const std::string& Warning() const
    {
        return m_warning;
    }

    [[nodiscard]] std::size_t FilesToDownload() const
    {
        return m_requested.size();
    }
    [[nodiscard]] std::uint64_t BytesToDownload() const
    {
        return m_bytesToDownload;
    }
    [[nodiscard]] std::uint64_t BytesDownloaded() const
    {
        return m_bytesDownloaded;
    }
    [[nodiscard]] float Progress() const;

    [[nodiscard]] const std::vector<net::ManifestEntry>& Manifest() const
    {
        return m_manifest;
    }
    // An entry's verified bytes (once Done()).
    [[nodiscard]] const std::vector<std::uint8_t>& File(std::size_t entry) const
    {
        return m_files[entry];
    }
    // A model's bytes by name, or null.
    [[nodiscard]] const std::vector<std::uint8_t>* GetModel(const std::string& name) const;

private:
    bool Fail(std::string message);
    void Finish(std::size_t entry);

    std::vector<net::ManifestEntry> m_manifest;
    LocalSource m_local;
    const ContentCache* m_cache;
    StandsIn m_standsIn;
    std::vector<std::vector<std::uint8_t>> m_files;
    std::vector<bool> m_present;
    std::vector<std::uint16_t> m_requested; // in the order the server sends them
    std::size_t m_current = 0;              // index into m_requested being received
    std::size_t m_missing = 0;
    std::uint64_t m_bytesToDownload = 0;
    std::uint64_t m_bytesDownloaded = 0;
    bool m_begun = false;
    bool m_failed = false;
    std::string m_error;
    std::string m_warning;
};

} // namespace tg::game
