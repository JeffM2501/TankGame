#include "game/LocalServer.h"

#include "core/Log.h"
#include "net/MemoryTransport.h"

#include <algorithm>
#include <vector>

namespace tg::game
{

std::unique_ptr<LocalServer> LocalServer::Start(const sim::Defs& defs, const std::filesystem::path& dataDir,
                                                const RoomSpec& room, std::string* error, Runs runs)
{
    std::unique_ptr<LocalServer> server(new LocalServer(defs, dataDir));
    if (!server->m_rooms.AddRoom(room, error))
    {
        return nullptr;
    }
    if (runs == Runs::STEPPED)
    {
        server->m_transport = std::make_unique<net::MemoryServerTransport>();
    }
    else
    {
        auto transport = std::make_unique<net::EnetServerTransport>();
        if (!transport->ListenLocal(1))
        {
            if (error)
            {
                *error = "can't start a match on this computer: no free UDP port";
            }
            return nullptr;
        }
        server->m_port = transport->Port();
        server->m_transport = std::move(transport);
    }
    for (const std::string& line : server->m_rooms.GetRoom(0).Description())
    {
        TG_INFO("bot match: {}", line);
    }
    server->m_last = MonotonicSeconds();
    if (runs == Runs::THREADED)
    {
        server->m_thread = std::thread(&LocalServer::Run, server.get());
    }
    return server;
}

LocalServer::~LocalServer()
{
    m_quit = true;
    if (m_thread.joinable())
    {
        m_thread.join();
    }
}

std::unique_ptr<net::ClientTransport> LocalServer::MakeClientTransport() const
{
    if (const auto* memory = dynamic_cast<const net::MemoryServerTransport*>(m_transport.get()))
    {
        return memory->MakeClient();
    }
    return net::MakeClientTransport();
}

void LocalServer::Step()
{
    if (Stepped())
    {
        Serve(0);
    }
}

void LocalServer::Run()
{
    while (!m_quit)
    {
        const double waitMs = m_clock.TimeUntilNextTick() * 1000.0;
        Serve(waitMs > 1.0 ? static_cast<std::uint32_t>(waitMs) : 0);
    }
    m_transport->Shutdown();
}

void LocalServer::Serve(std::uint32_t waitMs)
{
    std::vector<net::TransportEvent> events;
    m_transport->Poll(events, waitMs);
    for (const net::TransportEvent& ev : events)
    {
        switch (ev.type)
        {
        case net::TransportEvent::Type::CONNECTED:
        {
            net::PublicKey key{};
            if (ev.bytes.size() == key.size())
            {
                std::copy(ev.bytes.begin(), ev.bytes.end(), key.begin());
            }
            m_rooms.OnConnect(ev.peerId, key, m_transport->AddressOf(ev.peerId));
            break;
        }
        case net::TransportEvent::Type::DISCONNECTED:
            m_rooms.OnDisconnect(ev.peerId);
            break;
        case net::TransportEvent::Type::PACKET:
            m_rooms.OnPacket(ev.peerId, ev.bytes);
            break;
        }
    }
    const double now = MonotonicSeconds();
    const int ticks = m_clock.Advance(now - m_last);
    m_last = now;
    if (ticks > 0)
    {
        for (const net::PeerStats& s : m_transport->Stats())
        {
            m_rooms.SetLink(s.peerId, {s.pingMs, s.jitterMs, s.queuedBytes});
        }
    }
    for (int i = 0; i < ticks; ++i)
    {
        m_rooms.Tick();
    }
    (void)m_rooms.TakeResults(); // no accounts here to keep them
    for (const auto& packet : m_rooms.TakeOutgoing())
    {
        m_transport->Send(packet.clientId, packet.bytes, packet.reliable);
        if (packet.disconnectAfter)
        {
            m_transport->DisconnectLater(packet.clientId);
        }
    }
    m_transport->Flush();
}

} // namespace tg::game
