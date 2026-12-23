// Maps: the compiled form a client downloads from a server (decodeMap), and
// map JSON (parseMap, without prefabs or models). A compiled map that
// decodes must encode to bytes that decode again the same way.

#include "FuzzCommon.h"

#include "core/Json.h"
#include "sim/Map.h"
#include "sim/MapBinary.h"

using namespace tg;

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    fuzz::quiet();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::uint8_t> bytes(data, size);
    std::string error;
    if (const auto map = sim::decodeMap(bytes, &error)) {
        const auto encoded = sim::encodeMap(*map);
        const auto again = sim::decodeMap(encoded, &error);
        fuzz::require(again.has_value(), "re-encoded map decodes");
        fuzz::require(sim::encodeMap(*again) == encoded, "re-encoded map is stable");
    }
    const auto json = Json::parse(data, data + size, nullptr, false);
    if (!json.is_discarded())
        (void)sim::parseMap(json, &error);
    return 0;
}
