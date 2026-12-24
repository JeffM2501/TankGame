#include "sim/MapBinary.h"

#include "sim/ModelSetup.h"

#include "core/BinaryStream.h"
#include "sim/ModelCollision.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <system_error>
#include <tuple>

namespace tg::sim {

namespace {

constexpr std::array<std::uint8_t, 8> kMagic{'T', 'G', 'M', 'A', 'P', 0, 0, 0};
constexpr std::uint8_t kShapeBit = 1, kSpawnBit = 2, kTargetBit = 4, kPickupBit = 8, kFlagBit = 16, kModelBit = 32,
                       kMoverBit = 64, kTriggerBit = 128;
constexpr std::size_t kMaxCompiledBytes = std::size_t{64} << 20;

bool fail(std::string* error, const std::string& message)
{
    if (error)
        *error = message;
    return false;
}

void writeVec3(BinaryWriter& w, const glm::vec3& v)
{
    w.writeF32(v.x);
    w.writeF32(v.y);
    w.writeF32(v.z);
}

void writeTransform(BinaryWriter& w, const TransformComponent& t)
{
    writeVec3(w, t.position);
    w.writeF32(t.yawDegrees);
}

void writeShape(BinaryWriter& w, const ShapeComponent& s)
{
    w.writeU8(static_cast<std::uint8_t>(s.type));
    writeVec3(w, s.size);
    w.writeString(s.material);
}

// A reader that also fails on counts over a limit (BinaryReader only fails on
// running out of bytes).
class Decoder {
public:
    explicit Decoder(std::span<const std::uint8_t> bytes) : m_in(bytes) {}

    [[nodiscard]] bool ok() const { return m_ok && m_in.ok(); }
    [[nodiscard]] bool atEnd() const { return m_in.atEnd(); }
    BinaryReader& in() { return m_in; }

    std::size_t count(std::size_t max)
    {
        const std::uint64_t n = m_in.readVarU64();
        if (n > max) {
            m_ok = false;
            return 0;
        }
        return static_cast<std::size_t>(n);
    }

    std::string string(std::size_t max) { return m_in.readString(max); }

    glm::vec3 vec3()
    {
        glm::vec3 v;
        v.x = m_in.readF32();
        v.y = m_in.readF32();
        v.z = m_in.readF32();
        return v;
    }

    TransformComponent transform()
    {
        TransformComponent t;
        t.position = vec3();
        t.yawDegrees = m_in.readF32();
        return t;
    }

    ShapeComponent shape()
    {
        ShapeComponent s;
        s.type = static_cast<ShapeType>(m_in.readU8()); // range checked by validateMap
        s.size = vec3();
        s.material = string(Map::kMaxNameLength);
        return s;
    }

private:
    BinaryReader m_in;
    bool m_ok = true;
};

bool readFile(const std::filesystem::path& file, std::vector<std::uint8_t>& out, std::string* error)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec)
        return fail(error, file.string() + ": cannot read");
    if (size > kMaxCompiledBytes)
        return fail(error, file.string() + ": too large for a compiled map");
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return fail(error, file.string() + ": cannot read");
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

} // namespace

bool buildManifest(Map& map, const std::filesystem::path& modelDir, std::string* error)
{
    map.assets.clear();
    for (const std::string& name : map.models) {
        const auto file = modelFile(modelDir, name);
        std::error_code ec;
        const auto size = std::filesystem::file_size(file, ec);
        const auto hash = ec ? std::nullopt : hashFile(file);
        if (!hash)
            return fail(error, "model '" + name + "': cannot read " + file.string());
        map.assets.push_back(AssetRef{AssetKind::Model, name, size, *hash});
        const auto setup = modelSetupFile(file);
        if (std::filesystem::exists(setup, ec)) {
            const auto setupSize = std::filesystem::file_size(setup, ec);
            const auto setupHash = ec ? std::nullopt : hashFile(setup);
            if (!setupHash)
                return fail(error, "model '" + name + "': cannot read " + setup.string());
            map.assets.push_back(AssetRef{AssetKind::ModelSetup, name, setupSize, *setupHash});
        }
    }
    std::sort(map.assets.begin(), map.assets.end(),
              [](const AssetRef& a, const AssetRef& b) { return std::tie(a.kind, a.name) < std::tie(b.kind, b.name); });
    return true;
}

std::vector<std::uint8_t> encodeMap(const Map& map)
{
    BinaryWriter w;
    w.writeBytes(kMagic);
    w.writeU16(kCompiledMapVersion);
    w.writeString(map.name);
    w.writeString(map.author);
    w.writeString(map.license);
    w.writeString(map.url);
    w.writeF32(map.size.x);
    w.writeF32(map.size.y);

    w.writeVarU64(map.assets.size());
    for (const AssetRef& a : map.assets) {
        w.writeU8(static_cast<std::uint8_t>(a.kind));
        w.writeString(a.name);
        w.writeU64(a.size);
        w.writeBytes(a.hash.bytes);
    }
    w.writeVarU64(map.prefabs.size());
    for (const std::string& p : map.prefabs)
        w.writeString(p);

    w.writeVarU64(map.entities.size());
    for (const MapEntity& e : map.entities) {
        e.id.write(w);
        w.writeString(e.name);
        writeTransform(w, e.transform);
        const std::uint8_t bits = static_cast<std::uint8_t>((e.shape ? kShapeBit : 0) | (e.spawn ? kSpawnBit : 0) |
                                                            (e.target ? kTargetBit : 0) | (e.pickup ? kPickupBit : 0) |
                                                            (e.flag ? kFlagBit : 0) | (e.model ? kModelBit : 0) |
                                                            (e.mover ? kMoverBit : 0) | (e.trigger ? kTriggerBit : 0));
        w.writeU8(bits);
        if (e.shape)
            writeShape(w, *e.shape);
        if (e.spawn) {
            w.writeU8(static_cast<std::uint8_t>(e.spawn->team));
            w.writeF32(e.spawn->radius);
        }
        if (e.target) {
            w.writeF32(e.target->hitPoints);
            w.writeF32(e.target->respawnTime);
        }
        if (e.pickup) {
            w.writeU8(static_cast<std::uint8_t>(e.pickup->type));
            w.writeF32(e.pickup->respawnTime);
        }
        if (e.flag)
            w.writeU8(static_cast<std::uint8_t>(e.flag->team));
        if (e.model) {
            w.writeString(e.model->name);
            writeVec3(w, e.model->tint);
            w.writeBool(e.model->collision);
            w.writeVarU64(e.model->colliders.size());
            for (const PlacedShape& c : e.model->colliders) {
                writeShape(w, c.shape);
                writeTransform(w, c.transform);
            }
        }
        if (e.mover) {
            w.writeU8(static_cast<std::uint8_t>(e.mover->mode));
            w.writeF32(e.mover->hold);
            w.writeVarU64(e.mover->path.size());
            for (const MoverKey& k : e.mover->path) {
                w.writeF32(k.time);
                writeVec3(w, k.position);
                w.writeF32(k.yawDegrees);
            }
        }
        if (e.trigger) {
            writeVec3(w, e.trigger->size);
            w.writeU8(static_cast<std::uint8_t>(static_cast<std::int8_t>(e.trigger->team)));
            w.writeVarU64(e.trigger->movers.size());
            for (const Guid& g : e.trigger->movers)
                g.write(w);
        }
    }
    return w.data();
}

std::optional<Map> decodeMap(std::span<const std::uint8_t> bytes, std::string* error)
{
    if (bytes.size() > kMaxCompiledBytes) {
        fail(error, "compiled map: too large");
        return std::nullopt;
    }
    Decoder d(bytes);
    std::array<std::uint8_t, kMagic.size()> magic{};
    d.in().readBytes(magic);
    if (!d.ok() || magic != kMagic) {
        fail(error, "compiled map: not a compiled map");
        return std::nullopt;
    }
    if (const std::uint16_t version = d.in().readU16(); version != kCompiledMapVersion) {
        fail(error, "compiled map: unsupported version " + std::to_string(version));
        return std::nullopt;
    }
    const auto truncated = [&] {
        fail(error, "compiled map: truncated or malformed");
        return std::nullopt;
    };

    Map map;
    map.name = d.string(Map::kMaxNameLength);
    map.author = d.string(Map::kMaxTextLength);
    map.license = d.string(Map::kMaxTextLength);
    map.url = d.string(Map::kMaxTextLength);
    map.size.x = d.in().readF32();
    map.size.y = d.in().readF32();

    const std::size_t assets = d.count(Map::kMaxAssets);
    for (std::size_t i = 0; i < assets && d.ok(); ++i) {
        AssetRef a;
        const std::uint8_t kind = d.in().readU8();
        if (kind > static_cast<std::uint8_t>(AssetKind::ModelSetup)) {
            fail(error, "compiled map: unknown asset kind " + std::to_string(kind));
            return std::nullopt;
        }
        a.kind = static_cast<AssetKind>(kind);
        a.name = d.string(Map::kMaxNameLength);
        a.size = d.in().readU64();
        d.in().readBytes(a.hash.bytes);
        if (!d.ok())
            break;
        if (!isValidPrefabName(a.name) ||
            (!map.assets.empty() && !(std::tie(map.assets.back().kind, map.assets.back().name) < std::tie(a.kind, a.name)))) {
            fail(error, "compiled map: bad manifest entry '" + a.name + "'");
            return std::nullopt;
        }
        if (a.kind == AssetKind::Model) {
            map.models.push_back(a.name);
        } else if (!std::binary_search(map.models.begin(), map.models.end(), a.name)) {
            // Models sort before setups, so a setup's model is already listed.
            fail(error, "compiled map: a setup for model '" + a.name + "', which the map doesn't use");
            return std::nullopt;
        }
        map.assets.push_back(std::move(a));
    }
    const std::size_t prefabs = d.count(Map::kMaxAssets);
    for (std::size_t i = 0; i < prefabs && d.ok(); ++i)
        map.prefabs.push_back(d.string(Map::kMaxNameLength));

    const std::size_t entities = d.count(Map::kMaxEntities);
    for (std::size_t i = 0; i < entities && d.ok(); ++i) {
        MapEntity e;
        e.id = Guid::read(d.in());
        e.name = d.string(Map::kMaxNameLength);
        e.transform = d.transform();
        const std::uint8_t bits = d.in().readU8();
        if (bits & kShapeBit)
            e.shape = d.shape();
        if (bits & kSpawnBit) {
            SpawnComponent s;
            s.team = d.in().readU8();
            s.radius = d.in().readF32();
            e.spawn = s;
        }
        if (bits & kTargetBit) {
            TargetComponent t;
            t.hitPoints = d.in().readF32();
            t.respawnTime = d.in().readF32();
            e.target = t;
        }
        if (bits & kPickupBit) {
            PickupComponent p;
            p.type = static_cast<PickupType>(d.in().readU8()); // range checked by validateMap
            p.respawnTime = d.in().readF32();
            e.pickup = p;
        }
        if (bits & kFlagBit)
            e.flag = FlagComponent{d.in().readU8()};
        if (bits & kModelBit) {
            ModelComponent m;
            m.name = d.string(Map::kMaxNameLength);
            m.tint = d.vec3();
            const std::uint8_t collision = d.in().readU8();
            if (collision > 1) {
                fail(error, "compiled map: bad model in entity #" + std::to_string(i));
                return std::nullopt;
            }
            m.collision = collision != 0;
            const std::size_t colliders = d.count(kMaxModelColliders);
            for (std::size_t c = 0; c < colliders && d.ok(); ++c) {
                PlacedShape placed;
                placed.shape = d.shape();
                placed.transform = d.transform();
                m.colliders.push_back(std::move(placed));
            }
            e.model = std::move(m);
        }
        if (bits & kMoverBit) {
            MoverComponent m;
            m.mode = static_cast<MoverMode>(d.in().readU8()); // range checked by validateMap
            m.hold = d.in().readF32();
            const std::size_t keys = d.count(MoverComponent::kMaxKeys);
            for (std::size_t k = 0; k < keys && d.ok(); ++k) {
                MoverKey key;
                key.time = d.in().readF32();
                key.position = d.vec3();
                key.yawDegrees = d.in().readF32();
                m.path.push_back(key);
            }
            e.mover = std::move(m);
        }
        if (bits & kTriggerBit) {
            TriggerComponent t;
            t.size = d.vec3();
            t.team = static_cast<std::int8_t>(d.in().readU8());
            const std::size_t movers = d.count(TriggerComponent::kMaxMovers);
            for (std::size_t k = 0; k < movers && d.ok(); ++k)
                t.movers.push_back(Guid::read(d.in()));
            e.trigger = std::move(t);
        }
        map.entities.push_back(std::move(e));
    }
    if (!d.ok() || !d.atEnd())
        return truncated();
    std::string why;
    if (!validateMap(map, &why)) {
        fail(error, "compiled map: " + why);
        return std::nullopt;
    }
    return map;
}

std::optional<CompiledMap> loadCompiledMap(std::vector<std::uint8_t> bytes, std::string* error)
{
    auto map = decodeMap(bytes, error);
    if (!map)
        return std::nullopt;
    CompiledMap compiled;
    compiled.map = std::move(*map);
    compiled.hash = hashBytes(bytes);
    compiled.bytes = std::move(bytes);
    return compiled;
}

std::optional<CompiledMap> compileMapFile(const std::filesystem::path& file, std::string* error)
{
    auto map = loadMapFile(file, error);
    if (!map)
        return std::nullopt;
    if (!buildManifest(*map, modelDirForMap(file), error)) {
        if (error)
            *error = file.filename().string() + ": " + *error;
        return std::nullopt;
    }
    // Decode what was encoded, so a compiled map is always loaded from its bytes.
    auto compiled = loadCompiledMap(encodeMap(*map), error);
    if (!compiled && error)
        *error = file.filename().string() + ": " + *error;
    return compiled;
}

std::optional<CompiledMap> loadMap(const std::filesystem::path& file, std::string* error)
{
    if (file.extension() != kCompiledMapExtension)
        return compileMapFile(file, error);
    std::vector<std::uint8_t> bytes;
    if (!readFile(file, bytes, error))
        return std::nullopt;
    auto compiled = loadCompiledMap(std::move(bytes), error);
    if (!compiled && error)
        *error = file.filename().string() + ": " + *error;
    return compiled;
}

std::filesystem::path resolveMapPath(const std::filesystem::path& dataDir, const std::string& nameOrFile)
{
    std::filesystem::path path = nameOrFile;
    if (!path.has_extension())
        path = dataDir / "maps" / (nameOrFile + ".json");
    return path;
}

} // namespace tg::sim
