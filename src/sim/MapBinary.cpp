#include "sim/MapBinary.h"

#include "sim/ModelSetup.h"

#include "core/BinaryStream.h"
#include "core/DataFiles.h"
#include "sim/ModelCollision.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <system_error>
#include <tuple>

namespace tg::sim
{

namespace
{

constexpr std::array<std::uint8_t, 8> MAGIC{'T', 'G', 'M', 'A', 'P', 0, 0, 0};
constexpr std::uint8_t SHAPE_BIT = 1, SPAWN_BIT = 2, TARGET_BIT = 4, PICKUP_BIT = 8, FLAG_BIT = 16, MODEL_BIT = 32,
                       MOVER_BIT = 64, TRIGGER_BIT = 128;
constexpr std::size_t MAX_COMPILED_BYTES = std::size_t{64} << 20;

bool Fail(std::string* error, const std::string& message)
{
    if (error)
    {
        *error = message;
    }
    return false;
}

void WriteVec3(BinaryWriter& w, const glm::vec3& v)
{
    w.WriteF32(v.x);
    w.WriteF32(v.y);
    w.WriteF32(v.z);
}

void WriteTransform(BinaryWriter& w, const TransformComponent& t)
{
    WriteVec3(w, t.position);
    w.WriteF32(t.yawDegrees);
}

void WriteShape(BinaryWriter& w, const ShapeComponent& s)
{
    w.WriteU8(static_cast<std::uint8_t>(s.type));
    WriteVec3(w, s.size);
    w.WriteString(s.material);
}

// A reader that also fails on counts over a limit (BinaryReader only fails on
// running out of bytes).
class Decoder
{
public:
    explicit Decoder(std::span<const std::uint8_t> bytes) : m_in(bytes)
    {
    }

    [[nodiscard]] bool Ok() const
    {
        return m_ok && m_in.Ok();
    }
    [[nodiscard]] bool AtEnd() const
    {
        return m_in.AtEnd();
    }
    BinaryReader& In()
    {
        return m_in;
    }

    std::size_t Count(std::size_t max)
    {
        const std::uint64_t n = m_in.ReadVarU64();
        if (n > max)
        {
            m_ok = false;
            return 0;
        }
        return static_cast<std::size_t>(n);
    }

    std::string String(std::size_t max)
    {
        return m_in.ReadString(max);
    }

    glm::vec3 Vec3()
    {
        glm::vec3 v;
        v.x = m_in.ReadF32();
        v.y = m_in.ReadF32();
        v.z = m_in.ReadF32();
        return v;
    }

    TransformComponent Transform()
    {
        TransformComponent t;
        t.position = Vec3();
        t.yawDegrees = m_in.ReadF32();
        return t;
    }

    ShapeComponent Shape()
    {
        ShapeComponent s;
        s.type = static_cast<ShapeType>(m_in.ReadU8()); // range checked by ValidateMap
        s.size = Vec3();
        s.material = String(Map::MAX_NAME_LENGTH);
        return s;
    }

private:
    BinaryReader m_in;
    bool m_ok = true;
};

bool ReadFile(const std::filesystem::path& file, std::vector<std::uint8_t>& out, std::string* error)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec)
    {
        return Fail(error, file.string() + ": cannot read");
    }
    if (size > MAX_COMPILED_BYTES)
    {
        return Fail(error, file.string() + ": too large for a compiled map");
    }
    std::ifstream in(file, std::ios::binary);
    if (!in)
    {
        return Fail(error, file.string() + ": cannot read");
    }
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

} // namespace

bool BuildManifest(Map& map, const std::filesystem::path& modelDir, std::string* error)
{
    map.assets.clear();
    for (const std::string& name : map.models)
    {
        const auto file = ModelFile(modelDir, name);
        NeedDataFile(file);
        std::error_code ec;
        const auto size = std::filesystem::file_size(file, ec);
        const auto hash = ec ? std::nullopt : HashFile(file);
        if (!hash)
        {
            return Fail(error, "model '" + name + "': cannot read " + file.string());
        }
        map.assets.push_back(AssetRef{AssetKind::MODEL, name, size, *hash});
        const auto setup = ModelSetupFile(file);
        if (std::filesystem::exists(setup, ec))
        {
            const auto setupSize = std::filesystem::file_size(setup, ec);
            const auto setupHash = ec ? std::nullopt : HashFile(setup);
            if (!setupHash)
            {
                return Fail(error, "model '" + name + "': cannot read " + setup.string());
            }
            map.assets.push_back(AssetRef{AssetKind::MODEL_SETUP, name, setupSize, *setupHash});
        }
    }
    std::sort(map.assets.begin(), map.assets.end(),
              [](const AssetRef& a, const AssetRef& b)
              {
                  return std::tie(a.kind, a.name) < std::tie(b.kind, b.name);
              });
    return true;
}

std::vector<std::uint8_t> EncodeMap(const Map& map)
{
    BinaryWriter w;
    w.WriteBytes(MAGIC);
    w.WriteU16(COMPILED_MAP_VERSION);
    w.WriteString(map.name);
    w.WriteString(map.author);
    w.WriteString(map.license);
    w.WriteString(map.url);
    w.WriteF32(map.size.x);
    w.WriteF32(map.size.y);

    w.WriteVarU64(map.assets.size());
    for (const AssetRef& a : map.assets)
    {
        w.WriteU8(static_cast<std::uint8_t>(a.kind));
        w.WriteString(a.name);
        w.WriteU64(a.size);
        w.WriteBytes(a.hash.bytes);
    }
    w.WriteVarU64(map.prefabs.size());
    for (const std::string& p : map.prefabs)
    {
        w.WriteString(p);
    }

    w.WriteVarU64(map.entities.size());
    for (const MapEntity& e : map.entities)
    {
        e.id.Write(w);
        w.WriteString(e.name);
        WriteTransform(w, e.transform);
        const std::uint8_t bits = static_cast<std::uint8_t>((e.shape ? SHAPE_BIT : 0) | (e.spawn ? SPAWN_BIT : 0) |
                                                            (e.target ? TARGET_BIT : 0) | (e.pickup ? PICKUP_BIT : 0) |
                                                            (e.flag ? FLAG_BIT : 0) | (e.model ? MODEL_BIT : 0) |
                                                            (e.mover ? MOVER_BIT : 0) | (e.trigger ? TRIGGER_BIT : 0));
        w.WriteU8(bits);
        if (e.shape)
        {
            WriteShape(w, *e.shape);
        }
        if (e.spawn)
        {
            w.WriteU8(static_cast<std::uint8_t>(e.spawn->team));
            w.WriteF32(e.spawn->radius);
        }
        if (e.target)
        {
            w.WriteF32(e.target->hitPoints);
            w.WriteF32(e.target->respawnTime);
        }
        if (e.pickup)
        {
            w.WriteU8(static_cast<std::uint8_t>(e.pickup->type));
            w.WriteF32(e.pickup->respawnTime);
        }
        if (e.flag)
        {
            w.WriteU8(static_cast<std::uint8_t>(e.flag->team));
        }
        if (e.model)
        {
            w.WriteString(e.model->name);
            WriteVec3(w, e.model->tint);
            w.WriteBool(e.model->collision);
            w.WriteVarU64(e.model->colliders.size());
            for (const PlacedShape& c : e.model->colliders)
            {
                WriteShape(w, c.shape);
                WriteTransform(w, c.transform);
            }
        }
        if (e.mover)
        {
            w.WriteU8(static_cast<std::uint8_t>(e.mover->mode));
            w.WriteF32(e.mover->hold);
            w.WriteVarU64(e.mover->path.size());
            for (const MoverKey& k : e.mover->path)
            {
                w.WriteF32(k.time);
                WriteVec3(w, k.position);
                w.WriteF32(k.yawDegrees);
            }
        }
        if (e.trigger)
        {
            WriteVec3(w, e.trigger->size);
            w.WriteU8(static_cast<std::uint8_t>(static_cast<std::int8_t>(e.trigger->team)));
            w.WriteVarU64(e.trigger->movers.size());
            for (const Guid& g : e.trigger->movers)
            {
                g.Write(w);
            }
        }
    }
    return w.GetData();
}

std::optional<Map> DecodeMap(std::span<const std::uint8_t> bytes, std::string* error)
{
    if (bytes.size() > MAX_COMPILED_BYTES)
    {
        Fail(error, "compiled map: too large");
        return std::nullopt;
    }
    Decoder d(bytes);
    std::array<std::uint8_t, MAGIC.size()> magic{};
    d.In().ReadBytes(magic);
    if (!d.Ok() || magic != MAGIC)
    {
        Fail(error, "compiled map: not a compiled map");
        return std::nullopt;
    }
    if (const std::uint16_t version = d.In().ReadU16(); version != COMPILED_MAP_VERSION)
    {
        Fail(error, "compiled map: unsupported version " + std::to_string(version));
        return std::nullopt;
    }
    const auto truncated = [&]
    {
        Fail(error, "compiled map: truncated or malformed");
        return std::nullopt;
    };

    Map map;
    map.name = d.String(Map::MAX_NAME_LENGTH);
    map.author = d.String(Map::MAX_TEXT_LENGTH);
    map.license = d.String(Map::MAX_TEXT_LENGTH);
    map.url = d.String(Map::MAX_TEXT_LENGTH);
    map.size.x = d.In().ReadF32();
    map.size.y = d.In().ReadF32();

    const std::size_t assets = d.Count(Map::MAX_ASSETS);
    for (std::size_t i = 0; i < assets && d.Ok(); ++i)
    {
        AssetRef a;
        const std::uint8_t kind = d.In().ReadU8();
        if (kind > static_cast<std::uint8_t>(AssetKind::MODEL_SETUP))
        {
            Fail(error, "compiled map: unknown asset kind " + std::to_string(kind));
            return std::nullopt;
        }
        a.kind = static_cast<AssetKind>(kind);
        a.name = d.String(Map::MAX_NAME_LENGTH);
        a.size = d.In().ReadU64();
        d.In().ReadBytes(a.hash.bytes);
        if (!d.Ok())
        {
            break;
        }
        if (!IsValidPrefabName(a.name) ||
            (!map.assets.empty() &&
             !(std::tie(map.assets.back().kind, map.assets.back().name) < std::tie(a.kind, a.name))))
        {
            Fail(error, "compiled map: bad manifest entry '" + a.name + "'");
            return std::nullopt;
        }
        if (a.kind == AssetKind::MODEL)
        {
            map.models.push_back(a.name);
        }
        else if (!std::binary_search(map.models.begin(), map.models.end(), a.name))
        {
            // Models sort before setups, so a setup's model is already listed.
            Fail(error, "compiled map: a setup for model '" + a.name + "', which the map doesn't use");
            return std::nullopt;
        }
        map.assets.push_back(std::move(a));
    }
    const std::size_t prefabs = d.Count(Map::MAX_ASSETS);
    for (std::size_t i = 0; i < prefabs && d.Ok(); ++i)
    {
        map.prefabs.push_back(d.String(Map::MAX_NAME_LENGTH));
    }

    const std::size_t entities = d.Count(Map::MAX_ENTITIES);
    for (std::size_t i = 0; i < entities && d.Ok(); ++i)
    {
        MapEntity e;
        e.id = Guid::Read(d.In());
        e.name = d.String(Map::MAX_NAME_LENGTH);
        e.transform = d.Transform();
        const std::uint8_t bits = d.In().ReadU8();
        if (bits & SHAPE_BIT)
        {
            e.shape = d.Shape();
        }
        if (bits & SPAWN_BIT)
        {
            SpawnComponent s;
            s.team = d.In().ReadU8();
            s.radius = d.In().ReadF32();
            e.spawn = s;
        }
        if (bits & TARGET_BIT)
        {
            TargetComponent t;
            t.hitPoints = d.In().ReadF32();
            t.respawnTime = d.In().ReadF32();
            e.target = t;
        }
        if (bits & PICKUP_BIT)
        {
            PickupComponent p;
            p.type = static_cast<PickupType>(d.In().ReadU8()); // range checked by ValidateMap
            p.respawnTime = d.In().ReadF32();
            e.pickup = p;
        }
        if (bits & FLAG_BIT)
        {
            e.flag = FlagComponent{d.In().ReadU8()};
        }
        if (bits & MODEL_BIT)
        {
            ModelComponent m;
            m.name = d.String(Map::MAX_NAME_LENGTH);
            m.tint = d.Vec3();
            const std::uint8_t collision = d.In().ReadU8();
            if (collision > 1)
            {
                Fail(error, "compiled map: bad model in entity #" + std::to_string(i));
                return std::nullopt;
            }
            m.collision = collision != 0;
            const std::size_t colliders = d.Count(MAX_MODEL_COLLIDERS);
            for (std::size_t c = 0; c < colliders && d.Ok(); ++c)
            {
                PlacedShape placed;
                placed.shape = d.Shape();
                placed.transform = d.Transform();
                m.colliders.push_back(std::move(placed));
            }
            e.model = std::move(m);
        }
        if (bits & MOVER_BIT)
        {
            MoverComponent m;
            m.mode = static_cast<MoverMode>(d.In().ReadU8()); // range checked by ValidateMap
            m.hold = d.In().ReadF32();
            const std::size_t keys = d.Count(MoverComponent::MAX_KEYS);
            for (std::size_t k = 0; k < keys && d.Ok(); ++k)
            {
                MoverKey key;
                key.time = d.In().ReadF32();
                key.position = d.Vec3();
                key.yawDegrees = d.In().ReadF32();
                m.path.push_back(key);
            }
            e.mover = std::move(m);
        }
        if (bits & TRIGGER_BIT)
        {
            TriggerComponent t;
            t.size = d.Vec3();
            t.team = static_cast<std::int8_t>(d.In().ReadU8());
            const std::size_t movers = d.Count(TriggerComponent::MAX_MOVERS);
            for (std::size_t k = 0; k < movers && d.Ok(); ++k)
            {
                t.movers.push_back(Guid::Read(d.In()));
            }
            e.trigger = std::move(t);
        }
        map.entities.push_back(std::move(e));
    }
    if (!d.Ok() || !d.AtEnd())
    {
        return truncated();
    }
    std::string why;
    if (!ValidateMap(map, &why))
    {
        Fail(error, "compiled map: " + why);
        return std::nullopt;
    }
    return map;
}

std::optional<CompiledMap> LoadCompiledMap(std::vector<std::uint8_t> bytes, std::string* error)
{
    auto map = DecodeMap(bytes, error);
    if (!map)
    {
        return std::nullopt;
    }
    CompiledMap compiled;
    compiled.map = std::move(*map);
    compiled.hash = HashBytes(bytes);
    compiled.bytes = std::move(bytes);
    return compiled;
}

std::optional<CompiledMap> CompileMapFile(const std::filesystem::path& file, std::string* error)
{
    auto map = LoadMapFile(file, error);
    if (!map)
    {
        return std::nullopt;
    }
    if (!BuildManifest(*map, ModelDirForMap(file), error))
    {
        if (error)
        {
            *error = file.filename().string() + ": " + *error;
        }
        return std::nullopt;
    }
    // Decode what was encoded, so a compiled map is always loaded from its bytes.
    auto compiled = LoadCompiledMap(EncodeMap(*map), error);
    if (!compiled && error)
    {
        *error = file.filename().string() + ": " + *error;
    }
    return compiled;
}

std::optional<CompiledMap> LoadMap(const std::filesystem::path& file, std::string* error)
{
    if (file.extension() != COMPILED_MAP_EXTENSION)
    {
        return CompileMapFile(file, error);
    }
    std::vector<std::uint8_t> bytes;
    if (!ReadFile(file, bytes, error))
    {
        return std::nullopt;
    }
    auto compiled = LoadCompiledMap(std::move(bytes), error);
    if (!compiled && error)
    {
        *error = file.filename().string() + ": " + *error;
    }
    return compiled;
}

std::filesystem::path ResolveMapPath(const std::filesystem::path& dataDir, const std::string& nameOrFile)
{
    std::filesystem::path path = nameOrFile;
    if (!path.has_extension())
    {
        path = dataDir / "maps" / (nameOrFile + ".json");
    }
    return path;
}

} // namespace tg::sim
