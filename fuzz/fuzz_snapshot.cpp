// World snapshots, as a client reads them from a server: full ones, and
// deltas against a baseline.

#include "FuzzCommon.h"

#include "game/Snapshot.h"

using namespace tg;

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    fuzz::Quiet();
    (void)fuzz::GetDefs();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::uint8_t> bytes(data, size);
    (void)game::PeekSnapshotHeader(bytes);
    // The last good full snapshot is the baseline for the next inputs.
    static std::optional<game::WorldSnapshot> baseline;
    if (auto full = game::DecodeSnapshot(bytes, nullptr, fuzz::GetDefs()))
    {
        baseline = std::move(full);
    }
    if (baseline)
    {
        (void)game::DecodeSnapshot(bytes, &*baseline, fuzz::GetDefs());
    }
    return 0;
}
