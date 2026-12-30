// The browser build's version of net/Net.cpp and net/Transport.cpp. A browser
// has no UDP: servers are reached by WebSocket (net/SocketClient.h), matches
// against bots use net/MemoryTransport.cpp, and nothing listens.

#include "core/Log.h"
#include "net/Net.h"
#include "net/Transport.h"
#include "web/PageSocket.h"

namespace tg::net
{

EnetLibrary::EnetLibrary() : m_ok(true)
{
}

EnetLibrary::~EnetLibrary() = default;

EnetServerTransport::~EnetServerTransport() = default;

bool EnetServerTransport::Listen(std::uint16_t, std::size_t, std::size_t)
{
    TG_WARN("a browser can't host a server");
    return false;
}

bool EnetServerTransport::ListenLocal(std::size_t)
{
    TG_WARN("a browser can't host a server");
    return false;
}

std::uint16_t EnetServerTransport::Port() const
{
    return 0;
}

void EnetServerTransport::SetLinkSimulation(const LinkSimulation&)
{
}

void EnetServerTransport::Poll(std::vector<TransportEvent>&, std::uint32_t)
{
}

void EnetServerTransport::Send(std::uint32_t, std::span<const std::uint8_t>, bool)
{
}

std::vector<PeerStats> EnetServerTransport::Stats() const
{
    return {};
}

std::uint32_t EnetServerTransport::AddressOf(std::uint32_t) const
{
    return 0;
}

void EnetServerTransport::DisconnectLater(std::uint32_t)
{
}

void EnetServerTransport::Flush()
{
}

void EnetServerTransport::Shutdown()
{
}

std::unique_ptr<ClientTransport> MakeClientTransport()
{
    return std::make_unique<SocketClientTransport>(std::make_unique<web::PageSocket>());
}

} // namespace tg::net
