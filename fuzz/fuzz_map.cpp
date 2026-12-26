// Maps: the compiled form a client downloads from a server (DecodeMap), and
// map JSON (ParseMap, without prefabs or models). A compiled map that
// decodes must encode to bytes that decode again the same way.

#include "FuzzCommon.h"

#include "core/Json.h"
#include "sim/Map.h"
#include "sim/MapBinary.h"

using namespace tg;

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    fuzz::Quiet();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::uint8_t> bytes(data, size);
    std::string error;
    if (const auto map = sim::DecodeMap(bytes, &error))
    {
        const auto encoded = sim::EncodeMap(*map);
        const auto again = sim::DecodeMap(encoded, &error);
        fuzz::Require(again.has_value(), "re-encoded map decodes");
        fuzz::Require(sim::EncodeMap(*again) == encoded, "re-encoded map is stable");
    }
    const auto json = Json::parse(data, data + size, nullptr, false);
    if (!json.is_discarded())
    {
        (void)sim::ParseMap(json, &error);
    }
    return 0;
}
