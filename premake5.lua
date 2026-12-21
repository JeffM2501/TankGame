-- TankGame build. Generate projects with:  python tools/bootstrap.py
-- (or directly: premake5 vs2026 / premake5 gmake once SDL3 is built).

local ROOT = path.getabsolute(".")
local SDL_INSTALL = ROOT .. "/build/sdl3/install-%{cfg.system}"

workspace "TankGame"
    architecture "x86_64"
    configurations { "Debug", "Release" }
    startproject "client"
    location "build"

    language "C++"
    cppdialect "C++20"
    targetdir "bin/%{cfg.system}-%{cfg.buildcfg}"
    defines { "GLM_FORCE_DEPTH_ZERO_TO_ONE", "GLM_FORCE_RADIANS" }
    objdir "build/obj/%{cfg.system}-%{cfg.buildcfg}/%{prj.name}"

    filter "configurations:Debug"
        defines { "TG_DEBUG_BUILD" }
        symbols "On"
        runtime "Debug"
    filter "configurations:Release"
        defines { "NDEBUG" }
        optimize "On"
        symbols "On"
        runtime "Release"
    filter "system:windows"
        systemversion "latest"
        defines { "_CRT_SECURE_NO_WARNINGS", "NOMINMAX", "WIN32_LEAN_AND_MEAN" }
    filter "toolset:msc*"
        buildoptions { "/utf-8", "/Zc:__cplusplus" }
        multiprocessorcompile "On"
    filter {}

-- ---------------------------------------------------------------------------
-- Helpers that add a library's include paths, defines and links to a project.
-- ---------------------------------------------------------------------------
local function useSpdlog()
    includedirs { "vendor/spdlog/include" }
    defines { "SPDLOG_COMPILED_LIB" }
end

local function useCore()
    includedirs { "src", "vendor/glm", "vendor/nlohmann_json/include", "vendor/blake3" }
    useSpdlog()
    links { "core", "spdlog", "blake3" }
    filter "system:linux"
        links { "pthread", "dl" }
    filter {}
end

local function useEnet()
    includedirs { "vendor/enet/include" }
    links { "enet" }
    filter "system:windows"
        links { "ws2_32", "winmm" }
    filter {}
end

local function useSDL3()
    includedirs { SDL_INSTALL .. "/include" }
    libdirs { SDL_INSTALL .. "/lib" }
    links { "SDL3" }
    filter "system:windows"
        postbuildcommands { '{COPYFILE} "' .. SDL_INSTALL .. '/bin/SDL3.dll" "%{cfg.targetdir}"' }
    filter "system:linux"
        linkoptions { "-Wl,-rpath,'$$ORIGIN'" }
        postbuildcommands { '{COPYFILE} "' .. SDL_INSTALL .. '/lib/libSDL3.so.0" "%{cfg.targetdir}"' }
    filter {}
end

-- ---------------------------------------------------------------------------
-- Third-party libraries (vendored, built from source, warnings off)
-- ---------------------------------------------------------------------------
group "vendor"

project "enet"
    kind "StaticLib"
    language "C"
    warnings "Off"
    includedirs { "vendor/enet/include" }
    files { "vendor/enet/src/*.c", "vendor/enet/include/**.h" }
    filter "system:linux"
        defines { "HAS_FCNTL=1", "HAS_POLL=1", "HAS_GETADDRINFO=1", "HAS_GETNAMEINFO=1",
                  "HAS_INET_PTON=1", "HAS_INET_NTOP=1", "HAS_MSGHDR_FLAGS=1", "HAS_SOCKLEN_T=1",
                  "HAS_GETHOSTBYNAME_R=1", "HAS_GETHOSTBYADDR_R=1" }

project "spdlog"
    kind "StaticLib"
    warnings "Off"
    useSpdlog()
    files { "vendor/spdlog/src/*.cpp" }

project "blake3"
    kind "StaticLib"
    language "C"
    warnings "Off"
    -- Portable implementation only; SIMD variants can be enabled later if hashing shows up in profiles.
    defines { "BLAKE3_NO_SSE2", "BLAKE3_NO_SSE41", "BLAKE3_NO_AVX2", "BLAKE3_NO_AVX512", "BLAKE3_USE_NEON=0" }
    files { "vendor/blake3/blake3.c", "vendor/blake3/blake3_dispatch.c",
            "vendor/blake3/blake3_portable.c", "vendor/blake3/*.h" }

group ""

-- ---------------------------------------------------------------------------
-- Engine / game libraries
-- ---------------------------------------------------------------------------
group "engine"

project "core"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "src", "vendor/glm", "vendor/nlohmann_json/include", "vendor/blake3" }
    useSpdlog()
    files { "src/core/**.h", "src/core/**.cpp" }

project "sim"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "src", "vendor/glm", "vendor/nlohmann_json/include" }
    useSpdlog()
    files { "src/sim/**.h", "src/sim/**.cpp" }

project "render"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "src", "vendor/glm", "vendor/nlohmann_json/include", "vendor/cgltf", SDL_INSTALL .. "/include" }
    useSpdlog()
    files { "src/render/**.h", "src/render/**.cpp", "src/render/shaders/**.hlsl" }
    filter "files:**.hlsl"
        buildaction "None"
    filter {}

project "net"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "src", "vendor/glm", "vendor/enet/include" }
    useSpdlog()
    files { "src/net/**.h", "src/net/**.cpp" }

-- Networked game logic shared by server and client (rooms, sessions, snapshots).
-- Transport-agnostic, so tests can wire a server and clients in one process.
project "game"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "src", "vendor/glm", "vendor/nlohmann_json/include" }
    useSpdlog()
    files { "src/game/**.h", "src/game/**.cpp" }

group ""

-- ---------------------------------------------------------------------------
-- Applications
-- ---------------------------------------------------------------------------
group "apps"

project "server"
    kind "ConsoleApp"
    warnings "Extra"
    files { "src/server/**.h", "src/server/**.cpp" }
    links { "game", "net", "sim" }
    useEnet()
    useCore()

project "client"
    kind "ConsoleApp" -- keeps a log console during development
    warnings "Extra"
    debugdir "%{cfg.targetdir}"
    files { "src/client/**.h", "src/client/**.cpp" }
    links { "game", "render", "net", "sim" }
    -- Compiles src/render/shaders/*.hlsl to DXIL/SPIR-V next to the executable (skips up-to-date files).
    filter "system:windows"
        prebuildcommands { 'python "' .. ROOT .. '/tools/compile_shaders.py" "%{cfg.targetdir}/shaders"' }
    filter "system:linux"
        prebuildcommands { 'python3 "' .. ROOT .. '/tools/compile_shaders.py" "%{cfg.targetdir}/shaders"' }
    filter {}
    useEnet()
    useSDL3()
    useCore()

project "editor"
    kind "ConsoleApp"
    warnings "Extra"
    files { "src/editor/**.h", "src/editor/**.cpp" }
    links { "sim" }
    useCore()

group ""

project "tests"
    kind "ConsoleApp"
    warnings "Extra"
    includedirs { "vendor/doctest/include" }
    files { "tests/**.h", "tests/**.cpp" }
    links { "game", "net", "sim" }
    useEnet()
    useCore()
