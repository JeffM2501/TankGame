#include "sim/RoomScripts.h"

#include "script/Program.h"

#include <system_error>
#include <unordered_map>

namespace tg::sim
{

const char* LayerName(RoomScript::Layer layer)
{
    switch (layer)
    {
    case RoomScript::Layer::MAP:
        return "map";
    default:
        return "override";
    }
}

std::optional<std::vector<RoomScript>> LoadRoomScripts(const std::filesystem::path& dataDir, const Map& map,
                                                       const std::string& mapFileName,
                                                       const std::vector<std::string>& overrides, std::string* error)
{
    std::unordered_map<std::string, int> entityIndex;
    for (std::size_t i = 0; i < map.entities.size(); ++i)
    {
        entityIndex.emplace(map.entities[i].id.ToString(), static_cast<int>(i));
    }
    script::CheckOptions check;
    check.imports = script::ImportsFrom(dataDir);
    check.entityExists = [&](const Guid& id)
    {
        return entityIndex.contains(id.ToString());
    };
    script::CompileOptions compileOptions;
    compileOptions.entityIndex = [&](const Guid& id) -> std::optional<int>
    {
        const auto it = entityIndex.find(id.ToString());
        if (it == entityIndex.end())
        {
            return std::nullopt;
        }
        return it->second;
    };

    std::vector<RoomScript> scripts;
    auto add = [&](RoomScript::Layer layer, const std::filesystem::path& file)
    {
        const script::CheckResult checked = script::LoadGraphFile(file, check);
        script::CompileResult compiled = script::Compile(checked, compileOptions);
        if (compiled.program)
        {
            compiled.program->source = file;
        }
        if (!compiled.program)
        {
            std::string text = "script " + file.generic_string() + ":";
            std::size_t shown = 0;
            for (const auto& d : compiled.diagnostics)
            {
                if (d.severity == script::Diagnostic::Severity::FAILURE && shown++ < 10)
                {
                    text += "\n  " + d.Text();
                }
            }
            if (error)
            {
                *error = text;
            }
            return false;
        }
        RoomScript s;
        s.layer = layer;
        s.name = compiled.program->name;
        s.file = file;
        for (const auto& d : checked.diagnostics)
        {
            if (d.severity == script::Diagnostic::Severity::WARNING)
            {
                s.warnings.push_back(d.Text());
            }
        }
        for (const std::string& name : checked.graph.imports)
        {
            s.imports.push_back(script::ScriptPath(dataDir, script::FunctionFileName(name)));
        }
        s.program = std::make_shared<const script::Program>(std::move(*compiled.program));
        scripts.push_back(std::move(s));
        return true;
    };
    std::error_code ec;
    if (script::IsValidScriptName(mapFileName))
    {
        const auto mapFile = script::ScriptPath(dataDir, "maps/" + mapFileName);
        if (std::filesystem::is_regular_file(mapFile, ec) && !add(RoomScript::Layer::MAP, mapFile))
        {
            return std::nullopt;
        }
    }
    for (const std::string& name : overrides)
    {
        std::filesystem::path file;
        if (std::filesystem::path(name).extension() == ".json")
        {
            file = name;
        }
        else if (script::IsValidScriptName(name))
        {
            file = script::ScriptPath(dataDir, name);
        }
        else
        {
            if (error)
            {
                *error =
                    "'" + name + "' is not a script name (a path under data/scripts/ without .json) or a .json file";
            }
            return std::nullopt;
        }
        if (!std::filesystem::is_regular_file(file, ec))
        {
            if (error)
            {
                *error = "no script " + file.generic_string();
            }
            return std::nullopt;
        }
        if (!add(RoomScript::Layer::OVERRIDE, file))
        {
            return std::nullopt;
        }
    }
    return scripts;
}

std::vector<std::shared_ptr<const script::Program>> ProgramsOf(const std::vector<RoomScript>& scripts)
{
    std::vector<std::shared_ptr<const script::Program>> programs;
    for (const RoomScript& s : scripts)
    {
        programs.push_back(s.program);
    }
    return programs;
}

} // namespace tg::sim
