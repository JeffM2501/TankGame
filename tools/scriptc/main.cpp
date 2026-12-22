// scriptc: checks node-graph scripts and shows them in readable forms, until
// the Phase 10 editor exists (see script/Graph.h for the file format).
//
//   scriptc --check SCRIPT... [--map MAP]   check scripts (exit 1 if any has errors);
//                                           with a map, entity ids must exist in it
//   scriptc --print SCRIPT                  list each event's chain as text
//   scriptc --diagram SCRIPT [-o FILE]      draw the graph as an HTML page
//                                           (default: <script name>.html here)
//   scriptc --nodes [--json]                list every node type (the scripting API)
//
// SCRIPT is a name under data/scripts/ ("modes/ctf") or a .json file.

#include "core/Paths.h"
#include "core/Version.h"
#include "script/Describe.h"
#include "script/Graph.h"
#include "sim/MapBinary.h"

#include <cstdio>
#include <fstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

using namespace tg;

int usage()
{
    std::fputs("usage: scriptc --check SCRIPT... [--map MAP]  check scripts\n"
               "       scriptc --print SCRIPT                 list each event's chain\n"
               "       scriptc --diagram SCRIPT [-o FILE]     draw the graph as an HTML page\n"
               "       scriptc --nodes [--json]               list every node type\n"
               "SCRIPT is a name under data/scripts/ or a .json file.\n",
               stderr);
    return 2;
}

std::filesystem::path dataDir()
{
    const auto dir = findDataDir();
    return dir ? *dir : std::filesystem::path("data");
}

std::optional<std::filesystem::path> resolve(const std::string& arg)
{
    std::filesystem::path path = arg;
    if (path.extension() == ".json")
        return path;
    if (!script::isValidScriptName(arg)) {
        std::fprintf(stderr, "scriptc: '%s' is not a script name or a .json file\n", arg.c_str());
        return std::nullopt;
    }
    return script::scriptPath(dataDir(), arg);
}

void report(const std::string& arg, const script::CheckResult& r)
{
    for (const auto& d : r.diagnostics)
        std::fprintf(stderr, "%s: %s\n", arg.c_str(), d.text().c_str());
}

std::optional<script::CheckResult> load(const std::string& arg, const script::CheckOptions& options = {})
{
    const auto path = resolve(arg);
    if (!path)
        return std::nullopt;
    return script::loadGraphFile(*path, options);
}

} // namespace

int main(int argc, char** argv)
{
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty() || args[0] == "-h" || args[0] == "--help")
        return usage();

    if (args[0] == "--version") {
        std::printf("scriptc %s (%s), script format %d, %zu node types\n", std::string(kVersionString).c_str(),
                    std::string(kGameName).c_str(), script::kScriptFormat, script::nodeRegistry().size());
        return 0;
    }
    if (args[0] == "--nodes") {
        if (args.size() == 2 && args[1] == "--json") {
            std::printf("%s\n", script::registryJson().dump(2).c_str());
            return 0;
        }
        if (args.size() != 1)
            return usage();
        std::printf("%zu node types\n%s", script::nodeRegistry().size(), script::describeRegistry().c_str());
        return 0;
    }
    if (args[0] == "--check") {
        std::vector<std::string> scripts;
        std::string mapName;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--map" && i + 1 < args.size())
                mapName = args[++i];
            else if (!args[i].starts_with("-"))
                scripts.push_back(args[i]);
            else
                return usage();
        }
        if (scripts.empty())
            return usage();
        script::CheckOptions options;
        std::unordered_set<Guid> entities;
        if (!mapName.empty()) {
            std::filesystem::path mapPath = mapName;
            if (!mapPath.has_extension())
                mapPath = sim::resolveMapPath(dataDir(), mapName);
            std::string error;
            const auto map = sim::loadMap(mapPath, &error);
            if (!map) {
                std::fprintf(stderr, "scriptc: %s\n", error.c_str());
                return 1;
            }
            for (const auto& e : map->map.entities)
                entities.insert(e.id);
            options.entityExists = [&](const Guid& id) { return entities.contains(id); };
        }
        int failures = 0;
        for (const auto& arg : scripts) {
            const auto r = load(arg, options);
            if (!r) {
                ++failures;
                continue;
            }
            report(arg, *r);
            if (r->ok())
                std::printf("ok: %s (\"%s\", %zu nodes, %zu links, %zu warnings)\n", arg.c_str(),
                            r->graph.name.c_str(), r->graph.nodes.size(), r->graph.links.size(), r->warnings());
            else {
                std::printf("failed: %s (%zu errors)\n", arg.c_str(), r->errors());
                ++failures;
            }
        }
        return failures == 0 ? 0 : 1;
    }
    if (args[0] == "--print") {
        if (args.size() != 2)
            return usage();
        const auto r = load(args[1]);
        if (!r)
            return 1;
        report(args[1], *r);
        if (!r->ok())
            return 1;
        std::printf("%s", script::describeGraph(r->graph).c_str());
        return 0;
    }
    if (args[0] == "--diagram") {
        std::string input;
        std::filesystem::path output;
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "-o" && i + 1 < args.size())
                output = args[++i];
            else if (input.empty() && !args[i].starts_with("-"))
                input = args[i];
            else
                return usage();
        }
        if (input.empty())
            return usage();
        const auto r = load(input);
        if (!r)
            return 1;
        report(input, *r);
        if (r->graph.nodes.empty() && !r->ok())
            return 1; // nothing to draw
        if (output.empty())
            output = resolve(input)->stem().string() + ".html";
        std::ofstream out(output, std::ios::binary);
        out << script::graphDiagramHtml(r->graph, r->diagnostics);
        out.close();
        if (!out) {
            std::fprintf(stderr, "scriptc: cannot write %s\n", output.string().c_str());
            return 1;
        }
        std::printf("%s -> %s (%zu nodes)\n", input.c_str(), output.string().c_str(), r->graph.nodes.size());
        return r->ok() ? 0 : 1;
    }
    return usage();
}
