// World snapshots, as a client reads them from a server: full ones, and
// deltas against a baseline.

#include "FuzzCommon.h"

#include "game/Snapshot.h"

using namespace tg;

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    fuzz::quiet();
    (void)fuzz::defs();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::uint8_t> bytes(data, size);
    (void)game::peekSnapshotHeader(bytes);
    // The last good full snapshot is the baseline for the next inputs.
    static std::optional<game::WorldSnapshot> baseline;
    if (auto full = game::decodeSnapshot(bytes, nullptr, fuzz::defs()))
        baseline = std::move(full);
    if (baseline)
        (void)game::decodeSnapshot(bytes, &*baseline, fuzz::defs());
    return 0;
}
