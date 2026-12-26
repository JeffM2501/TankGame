#include "net/Net.h"

#include <enet/enet.h>

namespace tg::net
{

EnetLibrary::EnetLibrary() : m_ok(enet_initialize() == 0)
{
}

EnetLibrary::~EnetLibrary()
{
    if (m_ok)
    {
        enet_deinitialize();
    }
}

} // namespace tg::net
