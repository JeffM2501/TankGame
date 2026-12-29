#include "net/Transport.h"

#include "core/FixedTimestep.h"
#include "core/Log.h"
#include "net/Messages.h"
#include "net/Net.h"

#include <enet/enet.h>

#include <algorithm>
#include <mutex>

namespace tg::net
{

// ---------------------------------------------------------------------------
// LinkSimulator
// ---------------------------------------------------------------------------

bool LinkSimulator::Push(Item item, double now)
{
    auto random01 = [&]
    {
        m_rng = m_rng * 1664525u + 1013904223u;
        return static_cast<double>(m_rng >> 8) / static_cast<double>(1u << 24);
    };
    if (!item.reliable && !item.connectionEvent && random01() * 100.0 < m_sim.lossPercent)
    {
        return false;
    }

    item.releaseAt = now + (m_sim.latencyMs + random01() * m_sim.jitterMs) / 1000.0;
    if (item.reliable || item.connectionEvent)
    {
        // Reliable traffic must stay in order.
        item.releaseAt = std::max(item.releaseAt, m_lastReliableRelease);
        m_lastReliableRelease = item.releaseAt;
    }
    const auto pos = std::upper_bound(m_items.begin(), m_items.end(), item.releaseAt,
                                      [](double t, const Item& i)
                                      {
                                          return t < i.releaseAt;
                                      });
    m_items.insert(pos, std::move(item));
    return true;
}

void LinkSimulator::PopReady(double now, std::vector<Item>& ready)
{
    while (!m_items.empty() && m_items.front().releaseAt <= now)
    {
        ready.push_back(std::move(m_items.front()));
        m_items.pop_front();
    }
}

namespace
{

void DeliverIncoming(LinkSimulator& incoming, std::vector<TransportEvent>& out, TransportEvent ev, bool reliable)
{
    if (!incoming.Enabled())
    {
        out.push_back(std::move(ev));
        return;
    }
    LinkSimulator::Item item;
    item.peerId = ev.peerId;
    item.bytes = std::move(ev.bytes);
    item.reliable = reliable;
    item.connectionEvent = ev.type != TransportEvent::Type::PACKET;
    item.eventType = ev.type;
    item.reason = std::move(ev.reason);
    incoming.Push(std::move(item), MonotonicSeconds());
}

void ReleaseIncoming(LinkSimulator& incoming, std::vector<TransportEvent>& out)
{
    std::vector<LinkSimulator::Item> ready;
    incoming.PopReady(MonotonicSeconds(), ready);
    for (auto& item : ready)
    {
        out.push_back({item.eventType, item.peerId, std::move(item.bytes), std::move(item.reason)});
    }
}

ENetPacket* MakePacket(std::span<const std::uint8_t> bytes, bool reliable)
{
    return enet_packet_create(bytes.data(), bytes.size(), reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
}

std::uint8_t ChannelFor(std::span<const std::uint8_t> bytes, bool reliable)
{
    if (reliable)
    {
        return PeekType(bytes) == MessageType::CONTENT_CHUNK ? CHANNEL_CONTENT : CHANNEL_RELIABLE;
    }
    if (PeekType(bytes) == MessageType::RADAR_UPDATE)
    {
        return CHANNEL_RADAR;
    }
    return CHANNEL_UNRELIABLE;
}

// Goes with a packet until ENet frees it (delivered, or its peer gone).
struct Queued
{
    std::shared_ptr<std::size_t> total;
    std::size_t bytes = 0;
};

void ENET_CALLBACK OnPacketFreed(ENetPacket* packet)
{
    const std::unique_ptr<Queued> q(static_cast<Queued*>(packet->userData));
    *q->total -= q->bytes;
}

// `queued`: counts the packet's bytes for as long as ENet holds it.
void SendPacket(ENetPeer* peer, std::uint8_t channel, std::span<const std::uint8_t> bytes, bool reliable,
                const std::shared_ptr<std::size_t>& queued = nullptr)
{
    ENetPacket* packet = MakePacket(bytes, reliable);
    if (packet && queued && reliable)
    {
        *queued += bytes.size();
        packet->userData = new Queued{queued, bytes.size()};
        packet->freeCallback = OnPacketFreed;
    }
    // A refused packet (peer going away, or over the size limit) is still ours.
    if (packet && enet_peer_send(peer, channel, packet) != 0)
    {
        enet_packet_destroy(packet);
    }
}

// How long a checked address may wait before connecting.
constexpr double VERIFIED_SECONDS = 30.0;
constexpr double COOKIE_PERIOD_SECONDS = 10.0;
constexpr std::size_t MAX_VERIFIED_ADDRESSES = 16384;
// Ports of one IP address remembered at once (the oldest goes): no address
// can fill the table for the others. More when more connections are allowed.
constexpr std::size_t MIN_PORTS_PER_HOST = 64;
// Key exchanges: a burst (enough for all an address may have at once, twice),
// then so many a second; and for all addresses together.
constexpr double HOST_HANDSHAKES_PER_SECOND = 2.0;
constexpr double HANDSHAKES_PER_SECOND = 200.0;
double HandshakeBurst(std::size_t maxPerAddress)
{
    return std::max(8.0, 2.0 * static_cast<double>(maxPerAddress));
}
// What one Poll() handles at most.
constexpr int MAX_EVENTS_PER_POLL = 4096;
constexpr double MAX_POLL_SECONDS = 0.006;
constexpr double ADDRESS_CHECK_SECONDS = 5.0; // client: give up if the server never answers
constexpr double RESEND_SECONDS = 0.25;

// ENet's intercept hook is a plain function: find the transport by its host.
std::mutex g_hostsMutex;
std::map<const ENetHost*, std::pair<EnetServerTransport*, EnetClientTransport*>> g_hosts;

int InterceptHook(ENetHost* host, ENetEvent*)
{
    EnetServerTransport* server = nullptr;
    EnetClientTransport* client = nullptr;
    {
        const std::lock_guard lock(g_hostsMutex);
        const auto it = g_hosts.find(host);
        if (it == g_hosts.end())
        {
            return 0;
        }
        server = it->second.first;
        client = it->second.second;
    }
    return server ? server->Intercept() : client ? client->Intercept() : 0;
}

void RegisterHost(const ENetHost* host, EnetServerTransport* server, EnetClientTransport* client)
{
    const std::lock_guard lock(g_hostsMutex);
    g_hosts[host] = {server, client};
}

void UnregisterHost(const ENetHost* host)
{
    const std::lock_guard lock(g_hostsMutex);
    g_hosts.erase(host);
}

std::uint64_t AddressKey(const ENetAddress& a)
{
    return (static_cast<std::uint64_t>(a.host) << 16) | a.port;
}

std::array<std::uint8_t, 6> AddressBytes(const ENetAddress& a)
{
    return {static_cast<std::uint8_t>(a.host),       static_cast<std::uint8_t>(a.host >> 8),
            static_cast<std::uint8_t>(a.host >> 16), static_cast<std::uint8_t>(a.host >> 24),
            static_cast<std::uint8_t>(a.port),       static_cast<std::uint8_t>(a.port >> 8)};
}

void SendDatagram(ENetHost* host, const ENetAddress& to, std::span<const std::uint8_t> bytes)
{
    ENetBuffer buffer;
    buffer.data = const_cast<std::uint8_t*>(bytes.data());
    buffer.dataLength = bytes.size();
    enet_socket_send(host->socket, &to, &buffer, 1);
}

} // namespace

// ---------------------------------------------------------------------------
// Server
// ---------------------------------------------------------------------------

EnetServerTransport::~EnetServerTransport()
{
    Shutdown();
}

bool EnetServerTransport::Listen(std::uint16_t port, std::size_t maxPeers, std::size_t maxPerAddress)
{
    return ListenOn(ENET_HOST_ANY, port, maxPeers, maxPerAddress);
}

bool EnetServerTransport::ListenLocal(std::size_t maxPeers)
{
    return ListenOn(ENET_HOST_TO_NET_32(0x7F000001u), 0, maxPeers, maxPeers);
}

std::uint16_t EnetServerTransport::Port() const
{
    return m_host ? m_host->address.port : std::uint16_t{0};
}

bool EnetServerTransport::ListenOn(std::uint32_t host, std::uint16_t port, std::size_t maxPeers,
                                   std::size_t maxPerAddress)
{
    if (!CryptoInit())
    {
        return false;
    }
    if (!m_hasIdentity)
    {
        SetIdentity(MakeIdentity());
    }
    ENetAddress address{};
    address.host = host;
    address.port = port;
    m_host = enet_host_create(&address, maxPeers, CHANNEL_COUNT, 0, 0);
    if (!m_host)
    {
        return false;
    }
    m_host->duplicatePeers = maxPerAddress;
    m_maxPerAddress = maxPerAddress;
    m_host->maximumPacketSize = MAX_CLIENT_PACKET_BYTES + SEAL_OVERHEAD;
    m_host->maximumWaitingData = MAX_CLIENT_WAITING_BYTES;
    m_host->intercept = InterceptHook;
    RegisterHost(m_host, this, nullptr);
    return true;
}

void EnetServerTransport::SetLinkSimulation(const LinkSimulation& sim)
{
    m_outgoing.Configure(sim);
    m_incoming.Configure(sim);
}

bool EnetServerTransport::Verified(std::uint64_t address, double now)
{
    const auto it = m_verified.find(address);
    return it != m_verified.end() && it->second > now;
}

void EnetServerTransport::Verify(std::uint32_t host, std::uint16_t port, double now)
{
    const std::uint64_t key = (static_cast<std::uint64_t>(host) << 16) | port;
    if (const auto it = m_verified.find(key); it != m_verified.end())
    {
        // Renewed only once half spent, so repeating an echo costs nothing.
        if (it->second - now < VERIFIED_SECONDS / 2.0)
        {
            it->second = now + VERIFIED_SECONDS;
            m_expiries.emplace_back(it->second, key);
        }
        return;
    }
    ForgetExpired(now);
    const std::size_t maxPorts = std::max(MIN_PORTS_PER_HOST, 4 * m_maxPerAddress);
    const auto existingHost = m_hosts.find(host);
    if (m_verified.size() >= MAX_VERIFIED_ADDRESSES &&
        (existingHost == m_hosts.end() || existingHost->second.ports.size() < maxPorts))
    {
        return; // hundreds of addresses at once: newcomers wait for room
    }
    Host& h = existingHost != m_hosts.end() ? existingHost->second : m_hosts[host];
    if (h.ports.size() >= maxPorts)
    {
        m_verified.erase((static_cast<std::uint64_t>(host) << 16) | h.ports.front());
        h.ports.pop_front();
    }
    m_verified[key] = now + VERIFIED_SECONDS;
    h.ports.push_back(port);
    m_expiries.emplace_back(now + VERIFIED_SECONDS, key);
}

void EnetServerTransport::ForgetExpired(double now)
{
    while (!m_expiries.empty() && m_expiries.front().first <= now)
    {
        const std::uint64_t key = m_expiries.front().second;
        m_expiries.pop_front();
        const auto it = m_verified.find(key);
        if (it == m_verified.end() || it->second > now)
        {
            continue; // pushed out already, or renewed since
        }
        m_verified.erase(it);
        if (const auto h = m_hosts.find(static_cast<std::uint32_t>(key >> 16)); h != m_hosts.end())
        {
            std::erase(h->second.ports, static_cast<std::uint16_t>(key));
        }
    }
    if (now < m_nextHostSweep)
    {
        return;
    }
    m_nextHostSweep = now + 10.0;
    const double full = HandshakeBurst(m_maxPerAddress) / HOST_HANDSHAKES_PER_SECOND;
    std::erase_if(m_hosts,
                  [&](const auto& entry)
                  {
                      return entry.second.ports.empty() &&
                             now - entry.second.handshakesAt > full; // its allowance is whole again
                  });
}

bool EnetServerTransport::MayHandshake(std::uint32_t host, double now)
{
    const auto take = [now](double& left, double& at, double burst, double perSecond)
    {
        left = at == 0.0 ? burst : std::min(burst, left + (now - at) * perSecond);
        at = now;
        if (left < 1.0)
        {
            return false;
        }
        left -= 1.0;
        return true;
    };
    Host& h = m_hosts[host];
    return take(h.handshakes, h.handshakesAt, HandshakeBurst(m_maxPerAddress), HOST_HANDSHAKES_PER_SECOND) &&
           take(m_handshakes, m_handshakesAt, HANDSHAKES_PER_SECOND, HANDSHAKES_PER_SECOND);
}

int EnetServerTransport::Intercept()
{
    const std::span<const std::uint8_t> data(m_host->receivedData, m_host->receivedDataLength);
    const ENetAddress from = m_host->receivedAddress;
    const double now = MonotonicSeconds();
    if (data.size() >= COOKIE_MAGIC.size() && std::equal(COOKIE_MAGIC.begin(), COOKIE_MAGIC.end(), data.begin()))
    {
        // The central service's address proof: answered, a few a second at most
        // (each answer is a signature).
        if (data.size() == PROOF_CHALLENGE_BYTES && data[COOKIE_MAGIC.size()] == PROOF_CHALLENGE)
        {
            if (now - m_proofWindowStart >= 1.0)
            {
                m_proofWindowStart = now;
                m_proofAnswers = 0;
            }
            if (m_proofAnswers < MAX_PROOF_ANSWERS_PER_SECOND)
            {
                if (const auto answer = AnswerAddressProof(m_identity, data))
                {
                    ++m_proofAnswers;
                    SendDatagram(m_host, from, *answer);
                }
            }
            return 1;
        }
        // The address check: nothing is kept until a cookie comes back.
        const auto datagram = ParseCookieDatagram(data);
        if (!datagram)
        {
            return 1;
        }
        const auto window = static_cast<std::uint64_t>(now / COOKIE_PERIOD_SECONDS);
        const auto address = AddressBytes(from);
        if (datagram->kind == COOKIE_REQUEST)
        {
            SendDatagram(m_host, from, CookieMessage(COOKIE_REPLY, m_cookies.Make(address, window)));
        }
        else if (datagram->kind == COOKIE_ECHO && m_cookies.Check(address, datagram->cookie, window))
        {
            Verify(from.host, from.port, now);
        }
        return 1;
    }
    // An ENet packet addressed to no peer is a connection attempt: only from
    // an address that passed the check (ENet then reserves a peer for it).
    if (data.size() >= 2)
    {
        const unsigned peerId = ((static_cast<unsigned>(data[0]) << 8) | data[1]) & ENET_PROTOCOL_MAXIMUM_PEER_ID;
        if (peerId == ENET_PROTOCOL_MAXIMUM_PEER_ID && !Verified(AddressKey(from), now))
        {
            return 1;
        }
    }
    return 0;
}

void EnetServerTransport::Drop(std::uint32_t peerId, const char* why)
{
    const auto it = m_peers.find(peerId);
    if (it == m_peers.end())
    {
        return;
    }
    TG_WARN("dropping connection {}: {}", peerId, why);
    it->second.peer->data = nullptr;
    enet_peer_disconnect_now(it->second.peer, 0);
    const bool known = it->second.ready;
    m_peers.erase(it);
    if (known)
    {
        DeliverIncoming(m_incoming, m_events ? *m_events : m_late,
                        {TransportEvent::Type::DISCONNECTED, peerId, {}, why}, true);
    }
}

void EnetServerTransport::Poll(std::vector<TransportEvent>& out, std::uint32_t waitMs)
{
    if (!m_host)
    {
        return;
    }
    m_events = &out;
    for (TransportEvent& late : m_late)
    {
        out.push_back(std::move(late));
    }
    m_late.clear();
    ENetEvent ev;
    int handled = 0;
    double stopAt = 0.0;
    int got = enet_host_service(m_host, &ev, waitMs);
    while (got > 0)
    {
        if (stopAt == 0.0)
        {
            stopAt = MonotonicSeconds() + MAX_POLL_SECONDS; // from the first event: waiting for it doesn't count
        }
        switch (ev.type)
        {
        case ENET_EVENT_TYPE_CONNECT:
        {
            // Not the game's yet: first the key exchange.
            if (!MayHandshake(ev.peer->address.host, MonotonicSeconds()))
            {
                ev.peer->data = nullptr;
                enet_peer_disconnect_now(ev.peer, 0);
                break;
            }
            const std::uint32_t id = m_nextPeerId++;
            ev.peer->data = reinterpret_cast<void*>(static_cast<std::uintptr_t>(id));
            Peer& peer = m_peers[id];
            peer.peer = ev.peer;
            peer.connectedAt = MonotonicSeconds();
            break;
        }
        case ENET_EVENT_TYPE_RECEIVE:
        {
            const auto id = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(ev.peer->data));
            const std::span<const std::uint8_t> bytes(ev.packet->data, ev.packet->dataLength);
            const bool reliable = (ev.packet->flags & ENET_PACKET_FLAG_RELIABLE) != 0;
            const auto it = m_peers.find(id);
            if (it == m_peers.end())
            {
                enet_packet_destroy(ev.packet);
                break;
            }
            Peer& peer = it->second;
            if (!peer.ready)
            {
                std::string why;
                auto accepted = ev.channelID == CHANNEL_RELIABLE ? AcceptClient(m_identity, bytes, &why) : std::nullopt;
                // The client's exchange key goes with Connected (join tickets name
                // it): copied before the packet is freed.
                std::vector<std::uint8_t> clientKey;
                if (accepted)
                {
                    clientKey.assign(bytes.begin() + 4, bytes.begin() + 4 + 32);
                }
                enet_packet_destroy(ev.packet);
                if (!accepted)
                {
                    Drop(id, "bad key exchange");
                    break;
                }
                SendPacket(peer.peer, CHANNEL_RELIABLE, accepted->reply, true);
                peer.channel = std::move(accepted->channel);
                peer.ready = true;
                DeliverIncoming(m_incoming, out, {TransportEvent::Type::CONNECTED, id, std::move(clientKey), {}}, true);
                break;
            }
            std::vector<std::uint8_t> opened;
            const auto status = peer.channel.OpenPacket(ev.channelID, bytes, !reliable, &opened);
            enet_packet_destroy(ev.packet);
            if (status == SecureChannel::OpenStatus::STALE && !reliable)
            {
                break; // out-of-order or duplicate unreliable packet: ignore without dropping
            }
            if (status != SecureChannel::OpenStatus::OK)
            {
                Drop(id, "a packet failed its check");
                break;
            }
            DeliverIncoming(m_incoming, out, {TransportEvent::Type::PACKET, id, std::move(opened), {}}, reliable);
            break;
        }
        case ENET_EVENT_TYPE_DISCONNECT:
        {
            const auto id = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(ev.peer->data));
            ev.peer->data = nullptr;
            const auto it = m_peers.find(id);
            if (it != m_peers.end())
            {
                const bool known = it->second.ready;
                m_peers.erase(it);
                if (known)
                {
                    DeliverIncoming(m_incoming, out, {TransportEvent::Type::DISCONNECTED, id, {}, {}}, true);
                }
            }
            break;
        }
        default:
            break;
        }
        if (++handled >= MAX_EVENTS_PER_POLL || MonotonicSeconds() >= stopAt)
        {
            break;
        }
        got = enet_host_service(m_host, &ev, 0);
    }
    // Connections that never finish their key exchange are dropped, and so
    // are those told to close that linger.
    const double now = MonotonicSeconds();
    ForgetExpired(now);
    std::vector<std::uint32_t> stalled, closing;
    for (const auto& [id, peer] : m_peers)
    {
        if (!peer.ready && now - peer.connectedAt > m_handshakeSeconds)
        {
            stalled.push_back(id);
        }
        else if (peer.closeAt > 0.0 && now >= peer.closeAt)
        {
            closing.push_back(id);
        }
    }
    for (const std::uint32_t id : stalled)
    {
        Drop(id, "no key exchange in time");
    }
    for (const std::uint32_t id : closing)
    {
        Drop(id, "told to close, and didn't");
    }
    ReleaseIncoming(m_incoming, out);
    m_events = nullptr;
}

void EnetServerTransport::SendNow(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable)
{
    const auto it = m_peers.find(peerId);
    if (it == m_peers.end() || !it->second.ready)
    {
        return;
    }
    const std::uint8_t channel = ChannelFor(bytes, reliable);
    const auto sealed = it->second.channel.Seal(channel, bytes);
    // ENet has one size limit for both directions, and the server sends bigger
    // messages than it accepts. Receiving only happens in Poll().
    m_host->maximumPacketSize = MAX_SERVER_PACKET_BYTES + SEAL_OVERHEAD;
    SendPacket(it->second.peer, channel, sealed, reliable, it->second.queued);
    m_host->maximumPacketSize = MAX_CLIENT_PACKET_BYTES + SEAL_OVERHEAD;
    if (*it->second.queued > MAX_CLIENT_QUEUED_BYTES)
    {
        Drop(peerId, "it isn't taking what it is sent");
    }
}

std::vector<PeerStats> EnetServerTransport::Stats() const
{
    std::vector<PeerStats> out;
    out.reserve(m_peers.size());
    // The simulator delays both directions, unseen by ENet.
    const std::uint32_t delay = 2 * static_cast<std::uint32_t>(std::max(0, m_outgoing.Simulation().latencyMs));
    const std::uint32_t jitter = static_cast<std::uint32_t>(std::max(0, m_outgoing.Simulation().jitterMs));
    for (const auto& [id, peer] : m_peers)
    {
        if (peer.ready)
        {
            out.push_back(
                {id, peer.peer->roundTripTime + delay, peer.peer->roundTripTimeVariance + jitter, *peer.queued});
        }
    }
    return out;
}

std::uint32_t EnetServerTransport::AddressOf(std::uint32_t peerId) const
{
    const auto it = m_peers.find(peerId);
    return it == m_peers.end() ? 0 : it->second.peer->address.host;
}

void EnetServerTransport::Send(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable)
{
    if (!m_outgoing.Enabled())
    {
        return SendNow(peerId, bytes, reliable);
    }
    m_outgoing.Push({0.0,
                     peerId,
                     std::vector<std::uint8_t>(bytes.begin(), bytes.end()),
                     reliable,
                     false,
                     TransportEvent::Type::PACKET,
                     {}},
                    MonotonicSeconds());
}

void EnetServerTransport::DisconnectLater(std::uint32_t peerId)
{
    const auto it = m_peers.find(peerId);
    if (it == m_peers.end() || it->second.closeAt > 0.0)
    {
        return;
    }
    it->second.closeAt = MonotonicSeconds() + m_closeSeconds;
    enet_peer_disconnect_later(it->second.peer, 0);
}

void EnetServerTransport::Flush()
{
    if (!m_host)
    {
        return;
    }
    std::vector<LinkSimulator::Item> ready;
    m_outgoing.PopReady(MonotonicSeconds(), ready);
    for (const auto& item : ready)
    {
        SendNow(item.peerId, item.bytes, item.reliable);
    }
    enet_host_flush(m_host);
}

void EnetServerTransport::Shutdown()
{
    if (!m_host)
    {
        return;
    }
    for (auto& [id, peer] : m_peers)
    {
        enet_peer_disconnect_now(peer.peer, 0);
    }
    m_peers.clear();
    UnregisterHost(m_host);
    enet_host_destroy(m_host);
    m_host = nullptr;
}

// ---------------------------------------------------------------------------
// Client
// ---------------------------------------------------------------------------

EnetClientTransport::~EnetClientTransport()
{
    Disconnect();
    if (m_host)
    {
        UnregisterHost(m_host);
        enet_host_destroy(m_host);
    }
}

bool EnetClientTransport::Connect(const std::string& host, std::uint16_t port, const std::optional<PublicKey>& expected)
{
    if (!CryptoInit())
    {
        return false;
    }
    m_host = enet_host_create(nullptr, 1, CHANNEL_COUNT, 0, 0);
    if (!m_host)
    {
        return false;
    }
    m_host->maximumPacketSize = MAX_SERVER_PACKET_BYTES + SEAL_OVERHEAD;
    m_host->maximumWaitingData = MAX_SERVER_WAITING_BYTES;
    m_host->intercept = InterceptHook;
    RegisterHost(m_host, nullptr, this);
    ENetAddress address{};
    if (enet_address_set_host(&address, host.c_str()) != 0)
    {
        TG_ERROR("cannot resolve '{}'", host);
        return false;
    }
    address.port = port;
    m_serverHost = address.host;
    m_serverPort = port;
    m_expected = expected;
    if (!m_handshake)
    {
        m_handshake = std::make_unique<ClientHandshake>(); // else the one PrepareKey() made
    }
    m_state = State::ADDRESS_CHECK;
    m_startedAt = m_lastSent = MonotonicSeconds();
    SendDatagram(m_host, address, CookieRequest());
    return true;
}

int EnetClientTransport::Intercept()
{
    const std::span<const std::uint8_t> data(m_host->receivedData, m_host->receivedDataLength);
    if (data.size() < COOKIE_MAGIC.size() || !std::equal(COOKIE_MAGIC.begin(), COOKIE_MAGIC.end(), data.begin()))
    {
        return 0;
    }
    const ENetAddress from = m_host->receivedAddress;
    const auto datagram = ParseCookieDatagram(data);
    if (datagram && datagram->kind == COOKIE_REPLY && from.host == m_serverHost && from.port == m_serverPort &&
        m_state == State::ADDRESS_CHECK && !m_cookie)
    {
        m_cookie = datagram->cookie;
    }
    return 1;
}

void EnetClientTransport::SetLinkSimulation(const LinkSimulation& sim)
{
    m_outgoing.Configure(sim);
    m_incoming.Configure(sim);
}

void EnetClientTransport::Fail(std::vector<TransportEvent>& out, const std::string& why)
{
    TG_WARN("connection failed: {}", why);
    if (m_peer)
    {
        enet_peer_disconnect_now(m_peer, 0);
        m_peer = nullptr;
    }
    m_state = State::IDLE;
    DeliverIncoming(m_incoming, out, {TransportEvent::Type::DISCONNECTED, 0, {}, why}, true);
}

void EnetClientTransport::Poll(std::vector<TransportEvent>& out, std::uint32_t waitMs)
{
    if (!m_host)
    {
        return;
    }
    const double now = MonotonicSeconds();
    ENetAddress server{};
    server.host = m_serverHost;
    server.port = m_serverPort;
    if (m_state == State::ADDRESS_CHECK)
    {
        if (!m_peer && now - m_startedAt > ADDRESS_CHECK_SECONDS)
        {
            return Fail(out, "no answer from the server");
        }
        if (now - m_lastSent >= RESEND_SECONDS)
        {
            // Lost datagrams: ask again, or echo again while ENet connects.
            SendDatagram(m_host, server, m_cookie ? CookieMessage(COOKIE_ECHO, *m_cookie) : CookieRequest());
            m_lastSent = now;
        }
    }
    ENetEvent ev;
    int got = enet_host_service(m_host, &ev, waitMs);
    while (got > 0)
    {
        switch (ev.type)
        {
        case ENET_EVENT_TYPE_CONNECT:
            // ENet is up; now the key exchange.
            m_state = State::KEY_EXCHANGE;
            SendPacket(m_peer, CHANNEL_RELIABLE, m_handshake->MakeHello(), true);
            break;
        case ENET_EVENT_TYPE_RECEIVE:
        {
            const std::span<const std::uint8_t> bytes(ev.packet->data, ev.packet->dataLength);
            const bool reliable = (ev.packet->flags & ENET_PACKET_FLAG_RELIABLE) != 0;
            const std::uint8_t channel = ev.channelID;
            if (m_state == State::KEY_EXCHANGE)
            {
                std::string why;
                PublicKey identity{};
                auto secure = channel == CHANNEL_RELIABLE ? m_handshake->Finish(bytes, m_expected, &identity, &why)
                                                          : std::nullopt;
                enet_packet_destroy(ev.packet);
                if (!secure)
                {
                    Fail(out, why.empty() ? std::string("the server's key exchange is malformed") : why);
                    break;
                }
                m_channel = std::move(*secure);
                m_serverIdentity = identity;
                m_handshake.reset();
                m_state = State::READY;
                DeliverIncoming(m_incoming, out, {TransportEvent::Type::CONNECTED, 0, {}, {}}, true);
                break;
            }
            std::vector<std::uint8_t> opened;
            const auto status = m_state == State::READY ? m_channel.OpenPacket(channel, bytes, !reliable, &opened)
                                                        : SecureChannel::OpenStatus::INVALID;
            enet_packet_destroy(ev.packet);
            if (status == SecureChannel::OpenStatus::STALE && !reliable && m_state == State::READY)
            {
                break; // out-of-order or duplicate unreliable packet: ignore without disconnecting
            }
            if (status != SecureChannel::OpenStatus::OK)
            {
                if (m_state == State::READY)
                {
                    Fail(out, "a packet from the server failed its check");
                }
                break;
            }
            DeliverIncoming(m_incoming, out, {TransportEvent::Type::PACKET, 0, std::move(opened), {}}, reliable);
            break;
        }
        case ENET_EVENT_TYPE_DISCONNECT:
        {
            const bool wasReady = m_state == State::READY;
            m_peer = nullptr;
            if (m_state != State::IDLE)
            {
                m_state = State::IDLE;
                DeliverIncoming(
                    m_incoming, out,
                    {TransportEvent::Type::DISCONNECTED, 0, {}, wasReady ? "" : "no answer from the server"}, true);
            }
            break;
        }
        default:
            break;
        }
        got = enet_host_service(m_host, &ev, 0);
    }
    // The cookie came back: echo it, then open the ENet connection (ENet
    // retries its connect, so it gets through once the echo has).
    if (m_state == State::ADDRESS_CHECK && m_cookie && !m_peer)
    {
        SendDatagram(m_host, server, CookieMessage(COOKIE_ECHO, *m_cookie));
        m_lastSent = MonotonicSeconds();
        m_peer = enet_host_connect(m_host, &server, CHANNEL_COUNT, 0);
        if (!m_peer)
        {
            Fail(out, "cannot open a connection");
        }
    }
    ReleaseIncoming(m_incoming, out);

    std::vector<LinkSimulator::Item> ready;
    m_outgoing.PopReady(MonotonicSeconds(), ready);
    for (const auto& item : ready)
    {
        SendNow(item.bytes, item.reliable);
    }
    enet_host_flush(m_host);
}

void EnetClientTransport::SendNow(std::span<const std::uint8_t> bytes, bool reliable)
{
    if (!m_peer || m_state != State::READY)
    {
        return;
    }
    const std::uint8_t channel = ChannelFor(bytes, reliable);
    SendPacket(m_peer, channel, m_channel.Seal(channel, bytes), reliable);
}

void EnetClientTransport::Send(std::span<const std::uint8_t> bytes, bool reliable)
{
    if (!m_outgoing.Enabled())
    {
        return SendNow(bytes, reliable);
    }
    m_outgoing.Push({0.0,
                     0,
                     std::vector<std::uint8_t>(bytes.begin(), bytes.end()),
                     reliable,
                     false,
                     TransportEvent::Type::PACKET,
                     {}},
                    MonotonicSeconds());
}

void EnetClientTransport::Disconnect()
{
    if (m_peer)
    {
        enet_peer_disconnect_now(m_peer, 0);
        m_peer = nullptr;
    }
    m_state = State::IDLE;
}

std::uint32_t EnetClientTransport::RoundTripMs() const
{
    return m_peer ? m_peer->roundTripTime : 0;
}

} // namespace tg::net
