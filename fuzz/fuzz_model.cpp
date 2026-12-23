// Model files (glTF / glb), as a client reads a server's models: the
// collider nodes the simulation uses.

#include "FuzzCommon.h"

#include "sim/ModelCollision.h"

using namespace tg;

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    fuzz::quiet();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    std::string error;
    (void)sim::parseModelColliders(data, size, &error);
    return 0;
}
