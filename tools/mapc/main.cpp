// mapc: compiles map JSON into the binary map servers run and clients load
// (see sim/MapBinary.h). Servers compile at start-up with the same code, so
// this is for checking maps and for shipping them precompiled.
//
//   mapc MAP [-o FILE]   compile; MAP is a name in data/maps/ or a .json file;
//                        FILE defaults to <map name>.tgmap in the current folder
//   mapc --check MAP...  compile without writing (exit 1 if any fails)
//   mapc --info MAP      print a source or compiled map's contents and hash

#include "core/Paths.h"
#include "core/Version.h"
#include "sim/MapBinary.h"

#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{

int Usage()
{
    std::fputs("usage: mapc MAP [-o FILE]     compile MAP (a name in data/maps/ or a .json file)\n"
               "       mapc --check MAP...    compile without writing\n"
               "       mapc --info MAP        print a source or compiled map\n",
               stderr);
    return 2;
}

std::filesystem::path Resolve(const std::string& arg)
{
    std::filesystem::path path = arg;
    if (path.has_extension())
    {
        return path;
    }
    const auto dataDir = tg::FindDataDir();
    return tg::sim::ResolveMapPath(dataDir ? *dataDir : std::filesystem::path("data"), arg);
}

std::optional<tg::sim::CompiledMap> Load(const std::string& arg)
{
    std::string error;
    auto compiled = tg::sim::LoadMap(Resolve(arg), &error);
    if (!compiled)
    {
        std::fprintf(stderr, "mapc: %s\n", error.c_str());
    }
    return compiled;
}

void PrintInfo(const tg::sim::CompiledMap& c)
{
    const tg::sim::Map& m = c.map;
    std::size_t shapes = 0, colliders = 0, spawns = 0, targets = 0, pickups = 0, flags = 0, props = 0;
    for (const auto& e : m.entities)
    {
        shapes += e.shape ? 1 : 0;
        spawns += e.spawn ? 1 : 0;
        targets += e.target ? 1 : 0;
        pickups += e.pickup ? 1 : 0;
        flags += e.flag ? 1 : 0;
        if (e.model)
        {
            ++props;
            colliders += e.model->colliders.size();
        }
    }
    std::printf("name:     %s\n", m.name.c_str());
    if (!m.author.empty())
    {
        std::printf("author:   %s\n", m.author.c_str());
    }
    if (!m.license.empty())
    {
        std::printf("license:  %s\n", m.license.c_str());
    }
    if (!m.url.empty())
    {
        std::printf("url:      %s\n", m.url.c_str());
    }
    std::printf("size:     %g x %g m\n", m.size.x, m.size.y);
    std::printf("entities: %zu (%zu shapes, %zu props with %zu colliders, %zu spawns, %zu targets, %zu pickups, "
                "%zu flags)\n",
                m.entities.size(), shapes, props, colliders, spawns, targets, pickups, flags);
    for (const auto& p : m.prefabs)
    {
        std::printf("prefab:   %s\n", p.c_str());
    }
    for (const auto& a : m.assets)
    {
        std::printf("%s %s  %llu bytes  %s\n",
                    a.kind == tg::sim::AssetKind::MODEL_SETUP ? "setup:   " : "model:   ", a.name.c_str(),
                    static_cast<unsigned long long>(a.size), a.hash.ToHex().c_str());
    }
    std::printf("compiled: %zu bytes, hash %s\n", c.bytes.size(), c.hash.ToHex().c_str());
}

} // namespace

int main(int argc, char** argv)
{
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty() || args[0] == "-h" || args[0] == "--help")
    {
        return Usage();
    }

    if (args[0] == "--version")
    {
        std::printf("mapc %s (%s), compiled map version %u\n", std::string(tg::VERSION_STRING).c_str(),
                    std::string(tg::GAME_NAME).c_str(), unsigned{tg::sim::COMPILED_MAP_VERSION});
        return 0;
    }
    if (args[0] == "--info")
    {
        if (args.size() != 2)
        {
            return Usage();
        }
        const auto compiled = Load(args[1]);
        if (!compiled)
        {
            return 1;
        }
        PrintInfo(*compiled);
        return 0;
    }
    if (args[0] == "--check")
    {
        if (args.size() < 2)
        {
            return Usage();
        }
        int failures = 0;
        for (std::size_t i = 1; i < args.size(); ++i)
        {
            if (const auto compiled = Load(args[i]))
            {
                std::printf("ok: %s (%zu entities, %zu bytes)\n", args[i].c_str(), compiled->map.entities.size(),
                            compiled->bytes.size());
            }
            else
            {
                ++failures;
            }
        }
        return failures == 0 ? 0 : 1;
    }

    std::string input;
    std::filesystem::path output;
    for (std::size_t i = 0; i < args.size(); ++i)
    {
        if (args[i] == "-o" && i + 1 < args.size())
        {
            output = args[++i];
        }
        else if (input.empty() && !args[i].starts_with("-"))
        {
            input = args[i];
        }
        else
        {
            return Usage();
        }
    }
    if (input.empty())
    {
        return Usage();
    }
    const auto source = Resolve(input);
    if (source.extension() == tg::sim::COMPILED_MAP_EXTENSION)
    {
        std::fprintf(stderr, "mapc: %s is already compiled\n", input.c_str());
        return 1;
    }
    const auto compiled = Load(input);
    if (!compiled)
    {
        return 1;
    }
    if (output.empty())
    {
        output = source.stem().string() + std::string(tg::sim::COMPILED_MAP_EXTENSION);
    }
    std::ofstream out(output, std::ios::binary);
    out.write(reinterpret_cast<const char*>(compiled->bytes.data()),
              static_cast<std::streamsize>(compiled->bytes.size()));
    out.close();
    if (!out)
    {
        std::fprintf(stderr, "mapc: cannot write %s\n", output.string().c_str());
        return 1;
    }
    std::printf("%s -> %s (%zu entities, %zu bytes, hash %s)\n", source.string().c_str(), output.string().c_str(),
                compiled->map.entities.size(), compiled->bytes.size(), compiled->hash.ToHex().substr(0, 16).c_str());
    return 0;
}
