#include "game/Content.h"

#include "core/DataFiles.h"
#include "sim/Map.h"
#include "sim/ModelSetup.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <set>
#include <system_error>
#include <utility>

namespace tg::game
{

namespace
{

bool Fail(std::string* error, const std::string& message)
{
    if (error)
    {
        *error = message;
    }
    return false;
}

std::optional<std::vector<std::uint8_t>> ReadFile(const std::filesystem::path& file, std::uint64_t maxBytes)
{
    NeedDataFile(file);
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec || size > maxBytes)
    {
        return std::nullopt;
    }
    std::ifstream in(file, std::ios::binary);
    if (!in)
    {
        return std::nullopt;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return bytes;
}

const char* KindName(net::ManifestEntry::Kind kind)
{
    return kind == net::ManifestEntry::Kind::MAP     ? "map"
           : kind == net::ManifestEntry::Kind::MODEL ? "model"
                                                     : "model setup";
}

std::string Describe(const net::ManifestEntry& e)
{
    return std::string(KindName(e.kind)) + " '" + e.name + "'";
}

} // namespace

std::uint64_t ContentPackage::TotalBytes() const
{
    std::uint64_t total = 0;
    for (const auto& e : manifest)
    {
        total += e.size;
    }
    return total;
}

std::optional<ContentPackage> BuildContentPackage(const sim::CompiledMap& map, const std::string& mapName,
                                                  const std::filesystem::path& modelDir, std::string* error,
                                                  std::span<const std::string> tankModels,
                                                  const std::filesystem::path& tankModelDir)
{
    ContentPackage package;
    package.manifest.push_back({net::ManifestEntry::Kind::MAP, mapName, map.bytes.size(), map.hash});
    package.files.push_back(map.bytes);
    for (const sim::AssetRef& asset : map.map.assets)
    {
        const bool setup = asset.kind == sim::AssetKind::MODEL_SETUP;
        const auto model = sim::ModelFile(modelDir, asset.name);
        const auto file = setup ? sim::ModelSetupFile(model) : model;
        auto bytes = ReadFile(file, net::MAX_CONTENT_FILE_BYTES);
        if (!bytes || bytes->size() != asset.size || HashBytes(*bytes) != asset.hash)
        {
            Fail(error, std::string(setup ? "model setup '" : "model '") + asset.name + "' (" + file.string() +
                            ") is missing or not the one the map was compiled with");
            return std::nullopt;
        }
        package.manifest.push_back({setup ? net::ManifestEntry::Kind::MODEL_SETUP : net::ManifestEntry::Kind::MODEL,
                                    asset.name, asset.size, asset.hash});
        package.files.push_back(std::move(*bytes));
    }
    for (const std::string& name : tankModels)
    {
        const bool listed = std::any_of(package.manifest.begin(), package.manifest.end(),
                                        [&](const auto& e)
                                        {
                                            return e.kind == net::ManifestEntry::Kind::MODEL && e.name == name;
                                        });
        if (listed)
        {
            continue;
        }
        const auto file = sim::ModelFile(tankModelDir, name);
        auto bytes = ReadFile(file, net::MAX_CONTENT_FILE_BYTES);
        if (!bytes)
        {
            Fail(error, "tank model '" + name + "' (" + file.string() + ") is missing or too large");
            return std::nullopt;
        }
        package.manifest.push_back({net::ManifestEntry::Kind::MODEL, name, bytes->size(), HashBytes(*bytes)});
        package.files.push_back(std::move(*bytes));
    }
    if (const std::string why = CheckManifest(package.manifest); !why.empty())
    {
        Fail(error, why);
        return std::nullopt;
    }
    return package;
}

std::string CheckManifest(const std::vector<net::ManifestEntry>& manifest)
{
    if (manifest.empty() || manifest.size() > net::MAX_MANIFEST_ENTRIES)
    {
        return "bad manifest size";
    }
    std::uint64_t total = 0;
    std::set<std::pair<net::ManifestEntry::Kind, std::string>> seen;
    for (std::size_t i = 0; i < manifest.size(); ++i)
    {
        const net::ManifestEntry& e = manifest[i];
        if ((i == 0) != (e.kind == net::ManifestEntry::Kind::MAP))
        {
            return "the manifest must list the map first, and only once";
        }
        if (!sim::IsValidPrefabName(e.name))
        {
            return "invalid name in the manifest: '" + e.name + "'";
        }
        if (!seen.emplace(e.kind, e.name).second)
        {
            return Describe(e) + " is listed twice";
        }
        if (e.size > net::MAX_CONTENT_FILE_BYTES)
        {
            return Describe(e) + " is too large (" + std::to_string(e.size) + " bytes)";
        }
        total += e.size;
    }
    if (total > net::MAX_CONTENT_TOTAL_BYTES)
    {
        return "the map's content is too large (" + std::to_string(total) + " bytes)";
    }
    return {};
}

std::filesystem::path ContentCache::PathOf(const net::ManifestEntry& entry) const
{
    const char* extension = entry.kind == net::ManifestEntry::Kind::MAP     ? ".tgmap"
                            : entry.kind == net::ManifestEntry::Kind::MODEL ? ".glb"
                                                                            : sim::MODEL_SETUP_EXTENSION;
    return m_dir / (entry.hash.ToHex() + extension);
}

std::optional<std::vector<std::uint8_t>> ContentCache::Read(const net::ManifestEntry& entry) const
{
    const auto file = PathOf(entry);
    auto bytes = ReadFile(file, net::MAX_CONTENT_FILE_BYTES);
    if (!bytes)
    {
        return std::nullopt;
    }
    if (bytes->size() != entry.size || HashBytes(*bytes) != entry.hash)
    {
        std::error_code ec;
        std::filesystem::remove(file, ec); // damaged: fetch it again
        return std::nullopt;
    }
    return bytes;
}

bool ContentCache::Store(const net::ManifestEntry& entry, std::span<const std::uint8_t> bytes, std::string* error) const
{
    std::error_code ec;
    std::filesystem::create_directories(m_dir, ec);
    const auto file = PathOf(entry);
    // Write a temporary file and rename it, so a crash never leaves half a file under the hash's name.
    auto temp = file;
    temp += ".part";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!out)
        {
            return Fail(error, "cannot write " + temp.string());
        }
    }
    std::filesystem::rename(temp, file, ec);
    if (ec)
    {
        std::filesystem::remove(temp, ec);
        return Fail(error, "cannot write " + file.string());
    }
    return true;
}

ContentDownload::ContentDownload(std::vector<net::ManifestEntry> manifest, LocalSource local, const ContentCache* cache,
                                 StandsIn standsIn)
    : m_manifest(std::move(manifest)), m_local(std::move(local)), m_cache(cache), m_standsIn(std::move(standsIn))
{
}

bool ContentDownload::Fail(std::string message)
{
    if (!m_failed)
    {
        m_failed = true;
        m_error = std::move(message);
    }
    return true;
}

std::optional<std::vector<std::uint8_t>> ContentDownload::begin()
{
    if (m_begun)
    {
        return std::nullopt;
    }
    m_begun = true;
    if (std::string why = CheckManifest(m_manifest); !why.empty())
    {
        Fail(std::move(why));
        return std::nullopt;
    }
    m_files.assign(m_manifest.size(), {});
    m_present.assign(m_manifest.size(), false);
    net::ContentRequest request;
    for (std::size_t i = 0; i < m_manifest.size(); ++i)
    {
        const net::ManifestEntry& e = m_manifest[i];
        std::optional<std::vector<std::uint8_t>> bytes;
        if (m_local)
        {
            bytes = m_local(e);
        }
        if (bytes && (bytes->size() != e.size || HashBytes(*bytes) != e.hash) && !(m_standsIn && m_standsIn(e)))
        {
            bytes.reset(); // ours differs from the server's
        }
        if (!bytes && m_cache)
        {
            bytes = m_cache->Read(e);
        }
        if (!bytes && e.size == 0)
        {
            bytes.emplace();
            if (HashBytes(*bytes) != e.hash)
            {
                Fail(Describe(e) + ": empty, but the hash says otherwise");
                return std::nullopt;
            }
        }
        if (bytes)
        {
            m_files[i] = std::move(*bytes);
            m_present[i] = true;
        }
        else
        {
            request.entries.push_back(static_cast<std::uint16_t>(i));
            m_bytesToDownload += e.size;
            ++m_missing;
        }
    }
    m_requested = request.entries;
    if (m_requested.empty())
    {
        return std::vector<std::uint8_t>{};
    }
    return net::Encode(request);
}

bool ContentDownload::OnPacket(std::span<const std::uint8_t> bytes)
{
    if (net::PeekType(bytes) != net::MessageType::CONTENT_CHUNK)
    {
        return false;
    }
    if (m_failed)
    {
        return true;
    }
    const auto chunk = net::DecodeContentChunk(bytes);
    if (!chunk)
    {
        return Fail("malformed content chunk");
    }
    if (!m_begun || m_current >= m_requested.size() || chunk->entry != m_requested[m_current])
    {
        return Fail("content arrived that was not requested");
    }
    const std::size_t index = chunk->entry;
    const net::ManifestEntry& e = m_manifest[index];
    std::vector<std::uint8_t>& file = m_files[index];
    if (chunk->offset != file.size())
    {
        return Fail(Describe(e) + ": content arrived out of order");
    }
    if (chunk->data.empty() || chunk->data.size() > e.size - file.size())
    {
        return Fail(Describe(e) + ": more bytes than the manifest says (" + std::to_string(e.size) + ")");
    }
    file.insert(file.end(), chunk->data.begin(), chunk->data.end());
    m_bytesDownloaded += chunk->data.size();
    if (file.size() == e.size)
    {
        Finish(index);
    }
    return true;
}

void ContentDownload::Finish(std::size_t index)
{
    const net::ManifestEntry& e = m_manifest[index];
    if (HashBytes(m_files[index]) != e.hash)
    {
        Fail(Describe(e) + ": the download is corrupt (hash differs)");
        return;
    }
    m_present[index] = true;
    --m_missing;
    ++m_current;
    if (m_cache)
    {
        std::string why;
        if (!m_cache->Store(e, m_files[index], &why))
        {
            m_warning = why; // not fatal: it just won't be cached
        }
    }
}

float ContentDownload::Progress() const
{
    if (m_bytesToDownload == 0)
    {
        return Done() ? 1.0f : 0.0f;
    }
    return static_cast<float>(static_cast<double>(m_bytesDownloaded) / static_cast<double>(m_bytesToDownload));
}

const std::vector<std::uint8_t>* ContentDownload::GetModel(const std::string& name) const
{
    for (std::size_t i = 0; i < m_manifest.size(); ++i)
    {
        if (m_manifest[i].kind == net::ManifestEntry::Kind::MODEL && m_manifest[i].name == name && m_present[i])
        {
            return &m_files[i];
        }
    }
    return nullptr;
}

} // namespace tg::game
