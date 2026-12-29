#include "game/LocalServer.h"

#include "core/FixedTimestep.h"
#include "core/Log.h"
#include "sim/SimConfig.h"

#include <algorithm>
#include <vector>

namespace tg::game
{

std::unique_ptr<LocalServer> LocalServer::Start(const sim::Defs& defs, const std::filesystem::path& dataDir,
                                                const RoomSpec& room, std::string* error)
{
    std::unique_ptr<LocalServer> server(new LocalServer(defs, dataDir));
    if (!server->m_rooms.AddRoom(room, error))
    {
        return nullptr;
    }
    if (!server->m_transport.ListenLocal(1))
    {
        if (error)
        {
            *error = "can't start a match on this computer: no free UDP port";
        }
        return nullptr;
    }
    server->m_port = server->m_transport.Port();
    for (const std::string& line : server->m_rooms.GetRoom(0).Description())
    {
        TG_INFO("bot match: {}", line);
    }
    server->m_thread = std::thread(&LocalServer::Run, server.get());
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

void LocalServer::Run()
{
    FixedTimestep clock(sim::TICK_RATE);
    double last = MonotonicSeconds();
    std::vector<net::TransportEvent> events;
    while (!m_quit)
    {
        events.clear();
        const double waitMs = clock.TimeUntilNextTick() * 1000.0;
        m_transport.Poll(events, waitMs > 1.0 ? static_cast<std::uint32_t>(waitMs) : 0);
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
                m_rooms.OnConnect(ev.peerId, key, m_transport.AddressOf(ev.peerId));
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
        const int ticks = clock.Advance(now - last);
        last = now;
        if (ticks > 0)
        {
            for (const net::PeerStats& s : m_transport.Stats())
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
            m_transport.Send(packet.clientId, packet.bytes, packet.reliable);
            if (packet.disconnectAfter)
            {
                m_transport.DisconnectLater(packet.clientId);
            }
        }
        m_transport.Flush();
    }
    m_transport.Shutdown();
}

} // namespace tg::game
