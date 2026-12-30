#include "net/MemoryTransport.h"

#include "core/Log.h"

#include <utility>

namespace tg::net
{

struct MemoryLink
{
    bool open = true;       // the server is there
    std::uint32_t peer = 0; // the connected client; 0: none
    std::uint32_t nextPeer = 1;
    std::vector<TransportEvent> toServer, toClient;

    // Either side ends the connection; both hear of it, after what was already sent.
    void Close(const char* reason)
    {
        if (peer == 0)
        {
            return;
        }
        toServer.push_back({TransportEvent::Type::DISCONNECTED, peer, {}, {}});
        toClient.push_back({TransportEvent::Type::DISCONNECTED, 0, {}, reason});
        peer = 0;
    }
};

namespace
{

void Take(std::vector<TransportEvent>& from, std::vector<TransportEvent>& out)
{
    for (TransportEvent& ev : from)
    {
        out.push_back(std::move(ev));
    }
    from.clear();
}

class MemoryClientTransport : public ClientTransport
{
public:
    explicit MemoryClientTransport(std::shared_ptr<MemoryLink> link) : m_link(std::move(link))
    {
    }
    ~MemoryClientTransport() override
    {
        Disconnect();
    }

    // The address means nothing here.
    bool Connect(const std::string&, std::uint16_t, const std::optional<PublicKey>&) override
    {
        if (!m_link->open || m_link->peer != 0)
        {
            return false;
        }
        m_peer = m_link->peer = m_link->nextPeer++;
        m_link->toClient.clear();
        m_link->toClient.push_back({TransportEvent::Type::CONNECTED, 0, {}, {}});
        m_link->toServer.push_back({TransportEvent::Type::CONNECTED, m_peer, {m_key.begin(), m_key.end()}, {}});
        return true;
    }
    const PublicKey& PrepareKey() override
    {
        return m_key;
    }
    void SetLinkSimulation(const LinkSimulation&) override
    {
        TG_WARN("a match inside the program has no link to simulate");
    }
    void Poll(std::vector<TransportEvent>& out, std::uint32_t) override
    {
        if (m_peer != 0 && (Connected() || m_link->peer == 0)) // what is there may be a later client's
        {
            Take(m_link->toClient, out);
        }
        if (!Connected())
        {
            m_peer = 0;
        }
    }
    void Send(std::span<const std::uint8_t> bytes, bool) override
    {
        if (Connected())
        {
            m_link->toServer.push_back({TransportEvent::Type::PACKET, m_peer, {bytes.begin(), bytes.end()}, {}});
        }
    }
    void Disconnect() override
    {
        if (Connected())
        {
            m_link->Close("");
            m_link->toClient.clear(); // whoever hangs up isn't told
        }
        m_peer = 0;
    }
    [[nodiscard]] bool Connected() const override
    {
        return m_peer != 0 && m_link->peer == m_peer;
    }
    [[nodiscard]] const std::optional<PublicKey>& GetServerIdentity() const override
    {
        return m_noIdentity;
    }
    [[nodiscard]] std::uint32_t RoundTripMs() const override
    {
        return 0;
    }

private:
    std::shared_ptr<MemoryLink> m_link;
    std::uint32_t m_peer = 0;
    PublicKey m_key{};                       // no key exchange: nobody is in between
    std::optional<PublicKey> m_noIdentity{}; // nor a server that needs to prove itself
};

} // namespace

MemoryServerTransport::MemoryServerTransport() : m_link(std::make_shared<MemoryLink>())
{
}

MemoryServerTransport::~MemoryServerTransport()
{
    Shutdown();
}

std::unique_ptr<ClientTransport> MemoryServerTransport::MakeClient() const
{
    return std::make_unique<MemoryClientTransport>(m_link);
}

void MemoryServerTransport::Poll(std::vector<TransportEvent>& out, std::uint32_t)
{
    Take(m_link->toServer, out);
}

void MemoryServerTransport::Send(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool)
{
    if (peerId != 0 && peerId == m_link->peer)
    {
        m_link->toClient.push_back({TransportEvent::Type::PACKET, 0, {bytes.begin(), bytes.end()}, {}});
    }
}

std::vector<PeerStats> MemoryServerTransport::Stats() const
{
    if (m_link->peer == 0)
    {
        return {};
    }
    PeerStats stats;
    stats.peerId = m_link->peer;
    for (const TransportEvent& ev : m_link->toClient) // downloads wait for the client by this
    {
        stats.queuedBytes += ev.bytes.size();
    }
    return {stats};
}

std::uint32_t MemoryServerTransport::AddressOf(std::uint32_t peerId) const
{
    return peerId != 0 && peerId == m_link->peer ? 0x0100007Fu : 0; // network byte order, as ENet has it
}

void MemoryServerTransport::DisconnectLater(std::uint32_t peerId)
{
    if (peerId != 0 && peerId == m_link->peer)
    {
        m_link->Close("");
    }
}

void MemoryServerTransport::Shutdown()
{
    m_link->Close("the server stopped");
    m_link->open = false;
}

} // namespace tg::net
