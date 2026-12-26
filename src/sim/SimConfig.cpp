#include "sim/SimConfig.h"

namespace tg::sim
{

const char* BuildInfo()
{
#ifdef TG_DEBUG_BUILD
    return "sim (debug)";
#else
    return "sim (release)";
#endif
}

} // namespace tg::sim
