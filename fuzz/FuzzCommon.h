#pragma once

// Shared by the fuzz targets (libFuzzer; premake5 --fuzz gmake, then
// tools/fuzz.sh). Each target feeds untrusted bytes to one parser; the
// sanitizers report any memory error or undefined behaviour, and a few
// targets also check that what decodes re-encodes the same way.

#include "core/Paths.h"
#include "sim/Defs.h"

#include <spdlog/spdlog.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>

namespace tg::fuzz {

inline void quiet() { spdlog::set_level(spdlog::level::off); }

// The game's data (for targets that need the defs or maps): found from the
// working directory like the game finds it.
inline const sim::Defs& defs()
{
    static const sim::Defs d = [] {
        const auto dir = findDataDir();
        if (!dir) {
            std::fprintf(stderr, "fuzz: data/ not found (run from the repository)\n");
            std::abort();
        }
        auto loaded = sim::loadDefs(*dir);
        if (!loaded) {
            std::fprintf(stderr, "fuzz: data/ doesn't load\n");
            std::abort();
        }
        return *loaded;
    }();
    return d;
}

// A failed property: abort, so libFuzzer keeps the input.
inline void require(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "fuzz: property failed: %s\n", what);
        std::abort();
    }
}

} // namespace tg::fuzz
