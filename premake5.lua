-- TankGame build. Generate projects with:  python tools/bootstrap.py
-- (or directly: premake5 vs2026 / premake5 gmake once SDL3 is built).

-- Fuzzing (Linux, clang): premake5 --fuzz gmake writes build/fuzz, where
-- every library is built with the address and undefined-behaviour
-- sanitizers and the fuzz/ targets link libFuzzer. tools/fuzz.sh runs them.
newoption { trigger = "fuzz", description = "Fuzz targets with libFuzzer and sanitizers (clang, Linux)" }
local FUZZ = _OPTIONS["fuzz"] ~= nil

-- The browser build: premake5 --os=emscripten gmake writes build/web (docs/WEB.md;
-- tools/bootstrap.py --web runs it). Only the client, and the libraries it needs.
newoption { trigger = "emscripten", value = "DIR", description = "Emscripten's own folder (default: from PATH)" }
local WEB = os.target() == "emscripten"

local ROOT = path.getabsolute(".")
local SDL_INSTALL = ROOT .. "/build/sdl3/install-%{cfg.system}"

workspace "TankGame"
    architecture(WEB and "wasm32" or "x86_64")
    configurations { "Debug", "Release" }
    startproject "client"
    location "build"

    language "C++"
    cppdialect "C++20"
    targetdir "bin/%{cfg.system}-%{cfg.buildcfg}"
    defines { "GLM_FORCE_DEPTH_ZERO_TO_ONE", "GLM_FORCE_RADIANS" }
    objdir "build/obj/%{cfg.system}-%{cfg.buildcfg}/%{prj.name}"
    if FUZZ then
        location "build/fuzz"
        targetdir "bin/fuzz-%{cfg.buildcfg}"
        objdir "build/obj/fuzz-%{cfg.buildcfg}/%{prj.name}"
        toolset "clang"
        defines { "TG_FUZZING" }
        buildoptions { "-fsanitize=fuzzer-no-link,address,undefined", "-fno-sanitize-recover=undefined",
                       "-fno-omit-frame-pointer" }
        linkoptions { "-fsanitize=address,undefined" }
    end

    if WEB then
        location "build/web"
        toolset "clang"
        local bin = _OPTIONS["emscripten"] and (_OPTIONS["emscripten"] .. "/") or ""
        makesettings { "CC = " .. bin .. "emcc", "CXX = " .. bin .. "em++", "AR = " .. bin .. "emar" }
        buildoptions { "-fwasm-exceptions" }
        linkoptions { "-fwasm-exceptions" }
    end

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

-- The network layer: ENet, and libsodium for its encryption.
local function useEnet()
    if WEB then -- no UDP in a browser: src/web/TransportWeb.cpp stands in
        includedirs { "vendor/libsodium/src/include" }
        defines { "SODIUM_STATIC" }
        links { "sodium" }
        return
    end
    includedirs { "vendor/enet/include", "vendor/libsodium/src/include" }
    defines { "SODIUM_STATIC" }
    links { "enet", "sodium" }
    filter "system:windows"
        links { "ws2_32", "winmm" }
    filter {}
end

-- Signing in and the central service: IXWebSocket over mbedTLS (and libsodium).
-- Before useEnet(), so the static libraries link in order on Linux.
local function useOnline()
    if WEB then -- src/web/CentralClientWeb.cpp stands in
        links { "online" }
        return
    end
    links { "online", "ixwebsocket", "mbedtls" }
    filter "system:windows"
        links { "crypt32", "bcrypt", "advapi32", "ws2_32" }
    filter "system:linux"
        links { "dl", "pthread" }
    filter {}
end

local function useSDL3()
    includedirs { SDL_INSTALL .. "/include" }
    libdirs { SDL_INSTALL .. "/lib" }
    links { "SDL3" }
    if WEB then
        linkoptions { "--use-port=emdawnwebgpu" } -- the version Emscripten names; SDL is built with it too
        return
    end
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

if not WEB then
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
end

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

-- libsodium (vendor/libsodium/TANKGAME.md): the C sources only, no assembly;
-- the defines follow its own MSVC project and its build.zig for Linux.
project "sodium"
    kind "StaticLib"
    language "C"
    warnings "Off"
    includedirs { "vendor/libsodium/src/include", "vendor/libsodium/src/include/sodium" }
    files { "vendor/libsodium/src/**.c", "vendor/libsodium/src/**.h" }
    defines { "SODIUM_STATIC", "NATIVE_LITTLE_ENDIAN", "CONFIGURED=1" }
    filter "system:windows"
        defines { "inline=__inline", "_CRT_SECURE_NO_WARNINGS" }
        disablewarnings { "4146", "4244" }
    filter "system:linux"
        defines { "_GNU_SOURCE=1", "HAVE_ATOMIC_OPS=1", "HAVE_C11_MEMORY_FENCES=1", "HAVE_GCC_MEMORY_FENCES=1",
                  "HAVE_INLINE_ASM=1", "HAVE_INTTYPES_H=1", "HAVE_STDINT_H=1", "HAVE_TI_MODE=1", "TLS=_Thread_local",
                  "HAVE_CATCHABLE_ABRT=1", "HAVE_CATCHABLE_SEGV=1", "HAVE_CLOCK_GETTIME=1", "HAVE_GETAUXVAL=1",
                  "HAVE_GETPID=1", "HAVE_MADVISE=1", "HAVE_MLOCK=1", "HAVE_MMAP=1", "HAVE_MPROTECT=1",
                  "HAVE_NANOSLEEP=1", "HAVE_POSIX_MEMALIGN=1", "HAVE_PTHREAD_PRIO_INHERIT=1", "HAVE_PTHREAD=1",
                  "HAVE_RAISE=1", "HAVE_SYSCONF=1", "HAVE_SYS_AUXV_H=1", "HAVE_SYS_MMAN_H=1", "HAVE_SYS_PARAM_H=1",
                  "HAVE_SYS_RANDOM_H=1", "HAVE_WEAK_SYMBOLS=1",
                  -- x86-64 intrinsics, selected at run time by CPU feature checks
                  "HAVE_CPUID=1", "HAVE_XGETBV_ASM=1", "HAVE_MMINTRIN_H=1", "HAVE_EMMINTRIN_H=1",
                  "HAVE_PMMINTRIN_H=1", "HAVE_TMMINTRIN_H=1", "HAVE_SMMINTRIN_H=1", "HAVE_AVXINTRIN_H=1",
                  "HAVE_AVX2INTRIN_H=1", "HAVE_AVX512FINTRIN_H=1", "HAVE_WMMINTRIN_H=1", "HAVE_SHAINTRIN_H=1",
                  "HAVE_RDRAND=1" }
        pic "On"
    filter "system:emscripten" -- plain C; random bytes come from the browser
        defines { "_GNU_SOURCE=1", "HAVE_INTTYPES_H=1", "HAVE_STDINT_H=1", "HAVE_TI_MODE=1", "HAVE_WEAK_SYMBOLS=1",
                  "HAVE_CLOCK_GETTIME=1", "HAVE_POSIX_MEMALIGN=1", "HAVE_RAISE=1" }
    filter {}

-- mbedTLS 4 (vendor/mbedtls/TANKGAME.md): TLS for IXWebSocket. Its own
-- crypto library (TF-PSA-Crypto) and drivers are built into the same library,
-- from the source lists of its CMake files.
local MBEDTLS = "vendor/mbedtls/"
local TFPSA = MBEDTLS .. "tf-psa-crypto/"
local mbedtlsPublicIncludes = {
    MBEDTLS .. "include", TFPSA .. "include", TFPSA .. "drivers/builtin/include",
    TFPSA .. "drivers/everest/include", TFPSA .. "drivers/p256-m", TFPSA .. "drivers/pqcp/include",
}

if not WEB then
project "mbedtls"
    kind "StaticLib"
    language "C"
    warnings "Off"
    includedirs(mbedtlsPublicIncludes)
    includedirs {
        MBEDTLS .. "library", TFPSA .. "core", TFPSA .. "dispatch", TFPSA .. "extras", TFPSA .. "platform",
        TFPSA .. "utilities", TFPSA .. "drivers/builtin/src",
        TFPSA .. "drivers/everest/include/tf-psa-crypto/private/everest",
        TFPSA .. "drivers/everest/include/tf-psa-crypto/private/everest/kremlib",
        TFPSA .. "drivers/pqcp/src", TFPSA .. "drivers/pqcp/mldsa-native/mldsa",
    }
    files {
        MBEDTLS .. "library/*.c", TFPSA .. "core/*.c", TFPSA .. "extras/*.c", TFPSA .. "platform/*.c",
        TFPSA .. "utilities/*.c", TFPSA .. "drivers/builtin/src/*.c",
        TFPSA .. "drivers/everest/library/x25519.c", TFPSA .. "drivers/everest/library/Hacl_Curve25519_joined.c",
        TFPSA .. "drivers/p256-m/p256-m_driver_entrypoints.c", TFPSA .. "drivers/p256-m/p256-m/p256-m.c",
        TFPSA .. "drivers/pqcp/src/*.c",
    }
    filter "system:windows"
        defines { "_CRT_SECURE_NO_WARNINGS" }
    filter "system:linux"
        pic "On"
    filter {}

-- IXWebSocket (vendor/ixwebsocket/TANKGAME.md): HTTPS and WSS over mbedTLS,
-- without zlib.
project "ixwebsocket"
    kind "StaticLib"
    warnings "Off"
    includedirs { "vendor/ixwebsocket" }
    includedirs(mbedtlsPublicIncludes)
    defines { "IXWEBSOCKET_USE_TLS", "IXWEBSOCKET_USE_MBED_TLS" }
    files { "vendor/ixwebsocket/ixwebsocket/*.cpp", "vendor/ixwebsocket/ixwebsocket/*.h" }
    filter "system:windows"
        defines { "_CRT_SECURE_NO_WARNINGS", "WIN32_LEAN_AND_MEAN", "NOMINMAX" }
    filter "system:linux"
        pic "On"
    filter {}
end

project "freetype"
    kind "StaticLib"
    language "C"
    warnings "Off"
    defines { "FT2_BUILD_LIBRARY" }
    includedirs { "vendor/freetype/include" }
    -- The standard module set (matches FreeType's CMakeLists.txt and its default ftmodule.h).
    files {
        "vendor/freetype/src/autofit/autofit.c", "vendor/freetype/src/base/ftbase.c",
        "vendor/freetype/src/base/ftbbox.c", "vendor/freetype/src/base/ftbdf.c",
        "vendor/freetype/src/base/ftbitmap.c", "vendor/freetype/src/base/ftcid.c",
        "vendor/freetype/src/base/ftfstype.c", "vendor/freetype/src/base/ftgasp.c",
        "vendor/freetype/src/base/ftglyph.c", "vendor/freetype/src/base/ftgxval.c",
        "vendor/freetype/src/base/ftinit.c", "vendor/freetype/src/base/ftmm.c",
        "vendor/freetype/src/base/ftotval.c", "vendor/freetype/src/base/ftpatent.c",
        "vendor/freetype/src/base/ftpfr.c", "vendor/freetype/src/base/ftstroke.c",
        "vendor/freetype/src/base/ftsynth.c", "vendor/freetype/src/base/fttype1.c",
        "vendor/freetype/src/base/ftwinfnt.c", "vendor/freetype/src/bdf/bdf.c",
        "vendor/freetype/src/bzip2/ftbzip2.c", "vendor/freetype/src/cache/ftcache.c",
        "vendor/freetype/src/cff/cff.c", "vendor/freetype/src/cid/type1cid.c",
        "vendor/freetype/src/gzip/ftgzip.c", "vendor/freetype/src/hvf/hvf.c",
        "vendor/freetype/src/lzw/ftlzw.c", "vendor/freetype/src/pcf/pcf.c",
        "vendor/freetype/src/pfr/pfr.c", "vendor/freetype/src/psaux/psaux.c",
        "vendor/freetype/src/pshinter/pshinter.c", "vendor/freetype/src/psnames/psnames.c",
        "vendor/freetype/src/raster/raster.c", "vendor/freetype/src/sdf/sdf.c",
        "vendor/freetype/src/sfnt/sfnt.c", "vendor/freetype/src/smooth/smooth.c",
        "vendor/freetype/src/svg/svg.c", "vendor/freetype/src/truetype/truetype.c",
        "vendor/freetype/src/type1/type1.c", "vendor/freetype/src/type42/type42.c",
        "vendor/freetype/src/winfonts/winfnt.c",
    }
    filter "system:windows"
        files { "vendor/freetype/builds/windows/ftsystem.c", "vendor/freetype/builds/windows/ftdebug.c" }
    filter "system:not windows"
        files { "vendor/freetype/src/base/ftsystem.c", "vendor/freetype/src/base/ftdebug.c" }
    filter {}

-- RmlUi core with the FreeType font engine, plus its SDL3 platform layer and
-- SDL_GPU renderer (precompiled SPIR-V/DXIL/MSL shaders).
project "rmlui"
    kind "StaticLib"
    warnings "Off"
    defines { "RMLUI_STATIC_LIB", "RMLUI_FONT_ENGINE_FREETYPE", "RMLUI_SDL_GPU_NO_SDL_IMAGE", "RMLUI_SDL_VERSION_MAJOR=3",
              'RMLUI_VERSION="6.3"' }
    includedirs { "vendor/RmlUi/Include", "vendor/RmlUi/Source", "vendor/freetype/include", SDL_INSTALL .. "/include" }
    files { "vendor/RmlUi/Include/**.h", "vendor/RmlUi/Include/**.inl",
            "vendor/RmlUi/Source/Core/**.h", "vendor/RmlUi/Source/Core/**.cpp",
            "vendor/RmlUi/Backends/*.h", "vendor/RmlUi/Backends/*.cpp" }
    if WEB then -- its object list is too long for a Windows command line, so ar reads it from a file
        makesettings { "LINKCMD = $(file >$(OBJDIR)/objects.rsp,$(OBJECTS))$(AR) -rcs \"$@\" @$(OBJDIR)/objects.rsp" }
    end

if not WEB then
-- Dear ImGui (docking branch) with its SDL3 and SDL_GPU backends, and ImGuizmo: the editor's UI.
project "imgui"
    kind "StaticLib"
    warnings "Off"
    includedirs { "vendor/imgui", "vendor/imgui/backends", SDL_INSTALL .. "/include" }
    files { "vendor/imgui/*.h", "vendor/imgui/*.cpp",
            "vendor/imgui/backends/imgui_impl_sdl3.*", "vendor/imgui/backends/imgui_impl_sdlgpu3*",
            "vendor/imguizmo/ImGuizmo.h", "vendor/imguizmo/ImGuizmo.cpp" }
end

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
    includedirs { "src", "vendor/glm", "vendor/nlohmann_json/include", "vendor/cgltf" }
    useSpdlog()
    files { "src/sim/**.h", "src/sim/**.cpp" }

-- Node-graph scripts: the format, the node registry, checking, the compiler and the VM (the sim runs them).
project "script"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "src", "vendor/glm", "vendor/nlohmann_json/include", "vendor/cgltf" }
    useSpdlog()
    files { "src/script/**.h", "src/script/**.cpp" }

project "render"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "src", "vendor/glm", "vendor/nlohmann_json/include", "vendor/cgltf", SDL_INSTALL .. "/include" }
    useSpdlog()
    files { "src/render/**.h", "src/render/**.cpp", "src/render/shaders/**.hlsl" }
    filter "files:**.hlsl"
        buildaction "None"
    filter {}

-- Positional sound effects: a software mixer on an SDL3 audio stream.
project "audio"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "vendor/stb_vorbis", SDL_INSTALL .. "/include" }
    files { "src/audio/**.h", "src/audio/**.cpp" }
    useCore()

-- RmlUi integration: context, documents, input routing and drawing.
project "ui"
    kind "StaticLib"
    warnings "Extra"
    defines { "RMLUI_STATIC_LIB", "RMLUI_SDL_VERSION_MAJOR=3" }
    includedirs { "src", "vendor/glm", "vendor/nlohmann_json/include", "vendor/RmlUi/Include",
                  "vendor/RmlUi/Backends", SDL_INSTALL .. "/include" }
    useSpdlog()
    files { "src/ui/**.h", "src/ui/**.cpp" }

project "net"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "src", "vendor/glm", "vendor/enet/include", "vendor/libsodium/src/include" }
    defines { "SODIUM_STATIC" }
    useSpdlog()
    files { "src/net/**.h", "src/net/**.cpp" }
    if WEB then
        removefiles { "src/net/Net.cpp", "src/net/Transport.cpp" }
        files { "src/web/PageSocket.h", "src/web/PageSocket.cpp", "src/web/TransportWeb.cpp" }
    end

-- The client's link to the central service (signing in; later the server
-- list and friends).
project "online"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "src", "vendor/ixwebsocket", "vendor/nlohmann_json/include", "vendor/libsodium/src/include" }
    includedirs(mbedtlsPublicIncludes)
    defines { "SODIUM_STATIC", "IXWEBSOCKET_USE_TLS", "IXWEBSOCKET_USE_MBED_TLS" }
    useSpdlog()
    files { "src/online/**.h", "src/online/**.cpp" }
    if WEB then
        removefiles { "src/online/**.cpp" }
        files { "src/online/Pkce.cpp", "src/online/CentralClient.cpp", "src/online/CentralReplies.cpp",
                "src/web/CentralClientWeb.cpp" }
    end

-- Networked game logic shared by server and client (rooms, sessions, snapshots).
-- Transport-agnostic, so tests can wire a server and clients in one process.
project "game"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "src", "vendor/glm", "vendor/nlohmann_json/include", "vendor/cgltf" }
    useSpdlog()
    files { "src/game/**.h", "src/game/**.cpp" }

if not WEB then
-- The editor's documents, undo, scene and camera (no window, so the tests use it).
project "edit"
    kind "StaticLib"
    warnings "Extra"
    includedirs { "src", "vendor/glm", "vendor/nlohmann_json/include", "vendor/cgltf" }
    useSpdlog()
    files { "src/edit/**.h", "src/edit/**.cpp" }
end

group ""

-- ---------------------------------------------------------------------------
-- Applications
-- ---------------------------------------------------------------------------
group "apps"

if not WEB then
project "server"
    kind "ConsoleApp"
    warnings "Extra"
    files { "src/server/**.h", "src/server/**.cpp" }
    useOnline() -- before net, which its browser players' transport uses
    links { "game", "net", "sim", "script" }
    useEnet()
    useCore()
end

project "client"
    kind "ConsoleApp" -- keeps a log console during development
    warnings "Extra"
    debugdir "%{cfg.targetdir}"
    files { "src/client/**.h", "src/client/**.cpp" }
    defines { "RMLUI_STATIC_LIB" }
    includedirs { "vendor/RmlUi/Include" }
    -- Dependents before their dependencies (GNU ld resolves static libraries in order).
    links { "ui", "game", "audio", "render", "net", "sim", "script", "rmlui", "freetype" }
    if WEB then
        files { "src/web/BrowserWeb.cpp", "src/web/DataFilesWeb.cpp" }
    end
    -- Compiles src/render/shaders/*.hlsl to DXIL/SPIR-V next to the executable (skips up-to-date files).
    filter "system:windows"
        prebuildcommands { 'python "' .. ROOT .. '/tools/compile_shaders.py" "%{cfg.targetdir}/shaders"' }
    filter "system:linux"
        prebuildcommands { 'python3 "' .. ROOT .. '/tools/compile_shaders.py" "%{cfg.targetdir}/shaders"' }
    filter "system:emscripten" -- index.html, with the script, the wasm and the packed files beside it
        targetname "index"
        targetextension ".html"
        prebuildcommands { (os.host() == "windows" and "python" or "python3") .. ' "' .. ROOT ..
                           '/tools/compile_shaders.py" --wgsl "' .. ROOT .. '/bin/emscripten-%{cfg.buildcfg}/shaders"' }
        linkoptions { "-sJSPI", "-sALLOW_MEMORY_GROWTH", "-sSTACK_SIZE=1MB", "-sEXIT_RUNTIME", "-lidbfs.js",
                      "-sEXPORTED_RUNTIME_METHODS=callMain",
                      '--shell-file "' .. ROOT .. '/tools/web/shell.html"',
                      '--preload-file "' .. ROOT .. '/bin/emscripten-%{cfg.buildcfg}/shaders@/shaders"',
                      '--preload-file "' .. ROOT .. '/data@/data"',
                      -- downloaded when needed (src/web/DataFilesWeb.cpp)
                      '--exclude-file "*.glb"', '--exclude-file "*/data/textures/*"' }
    filter {}
    useOnline()
    useEnet()
    useSDL3()
    useCore()

if not WEB then
-- Map compiler: map JSON -> the binary map (sim/MapBinary.h).
project "mapc"
    kind "ConsoleApp"
    warnings "Extra"
    files { "tools/mapc/**.h", "tools/mapc/**.cpp" }
    links { "sim", "script" }
    useCore()

-- Script checker: validates node-graph scripts, prints and draws them.
project "scriptc"
    kind "ConsoleApp"
    warnings "Extra"
    files { "tools/scriptc/**.h", "tools/scriptc/**.cpp" }
    links { "sim", "script" }
    useCore()

project "editor"
    kind "ConsoleApp" -- keeps a log console during development
    warnings "Extra"
    debugdir "%{cfg.targetdir}"
    files { "src/editor/**.h", "src/editor/**.cpp" }
    includedirs { "vendor/imgui", "vendor/imgui/backends", "vendor/imguizmo" }
    -- Dependents before their dependencies (GNU ld resolves static libraries in order).
    links { "edit", "render", "net", "sim", "script", "imgui" }
    filter "system:windows"
        prebuildcommands { 'python "' .. ROOT .. '/tools/compile_shaders.py" "%{cfg.targetdir}/shaders"' }
    filter "system:linux"
        prebuildcommands { 'python3 "' .. ROOT .. '/tools/compile_shaders.py" "%{cfg.targetdir}/shaders"' }
    filter {}
    useSDL3()
    useEnet()
    useCore()

group ""

project "tests"
    kind "ConsoleApp"
    warnings "Extra"
    includedirs { "vendor/doctest/include" }
    files { "tests/**.h", "tests/**.cpp" }
    links { "edit", "game", "audio", "render", "net", "sim", "script" }
    includedirs { "vendor/ixwebsocket" }
    useOnline()
    useEnet()
    useSDL3()
    useCore()

else -- WEB: what runs in Node instead of a page

local function useNode()
    targetextension ".js"
    linkoptions { "-sNODERAWFS", "-sENVIRONMENT=node", "-sALLOW_MEMORY_GROWTH", "-sSTACK_SIZE=1MB", "-sEXIT_RUNTIME",
                  '--pre-js "' .. ROOT .. '/tools/web/node.js"' }
end

-- The unit tests that need no threads, sockets, graphics or editor, in 32 bits.
project "tests"
    kind "ConsoleApp"
    warnings "Extra"
    includedirs { "vendor/doctest/include" }
    files { "tests/main.cpp" }
    for _, name in ipairs { "audio", "chat", "combat", "content", "core", "game", "interest", "map", "mapbinary", "match",
                            "model_setup", "movers", "props", "script", "script_vm", "shapes", "sim",
                            "visibility", "world_scripts" } do
        files { "tests/test_" .. name .. ".cpp" }
    end
    links { "game", "audio", "net", "sim", "script" }
    useNode()
    useEnet()
    useSDL3()
    useCore()

project "filehash"
    kind "ConsoleApp"
    warnings "Extra"
    files { "tools/filehash/main.cpp" }
    useNode()
    useCore()

end -- not WEB

-- ---------------------------------------------------------------------------
-- Fuzz targets (premake5 --fuzz gmake; see fuzz/README.md)
-- ---------------------------------------------------------------------------
if FUZZ then
    group "fuzz"
    for _, name in ipairs({ "fuzz_messages", "fuzz_server", "fuzz_handshake", "fuzz_snapshot", "fuzz_ticket", "fuzz_map",
                            "fuzz_model" }) do
        project(name)
            kind "ConsoleApp"
            warnings "Extra"
            files { "fuzz/" .. name .. ".cpp", "fuzz/FuzzCommon.h" }
            linkoptions { "-fsanitize=fuzzer" }
            links { "game", "net", "sim", "script" }
            useEnet()
            useCore()
    end
    group ""
end
