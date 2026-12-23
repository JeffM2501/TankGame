#include "net/Transport.h"

#include "core/FixedTimestep.h"
#include "core/Log.h"
#include "net/Messages.h"
#include "net/Net.h"

#include <enet/enet.h>

#include <algorithm>

namespace tg::net {

// ---------------------------------------------------------------------------
// LinkSimulator
// ---------------------------------------------------------------------------

bool LinkSimulator::push(Item item, double now)
{
    auto random01 = [&] {
        m_rng = m_rng * 1664525u + 1013904223u;
        return static_cast<double>(m_rng >> 8) / static_cast<double>(1u << 24);
    };
    if (!item.reliable && !item.connectionEvent && random01() * 100.0 < m_sim.lossPercent)
        return false;

    item.releaseAt = now + (m_sim.latencyMs + random01() * m_sim.jitterMs) / 1000.0;
    if (item.reliable || item.connectionEvent) {
        // Reliable traffic must stay in order.
        item.releaseAt = std::max(item.releaseAt, m_lastReliableRelease);
        m_lastReliableRelease = item.releaseAt;
    }
    const auto pos = std::upper_bound(m_items.begin(), m_items.end(), item.releaseAt,
                                      [](double t, const Item& i) { return t < i.releaseAt; });
    m_items.insert(pos, std::move(item));
    return true;
}

void LinkSimulator::popReady(double now, std::vector<Item>& ready)
{
    while (!m_items.empty() && m_items.front().releaseAt <= now) {
        ready.push_back(std::move(m_items.front()));
        m_items.pop_front();
    }
}

namespace {

void deliverIncoming(LinkSimulator& incoming, std::vector<TransportEvent>& out, TransportEvent ev, bool reliable)
{
    if (!incoming.enabled()) {
        out.push_back(std::move(ev));
        return;
    }
    LinkSimulator::Item item;
    item.peerId = ev.peerId;
    item.bytes = std::move(ev.bytes);
    item.reliable = reliable;
    item.connectionEvent = ev.type != TransportEvent::Type::Packet;
    item.eventType = ev.type;
    incoming.push(std::move(item), monotonicSeconds());
}

void releaseIncoming(LinkSimulator& incoming, std::vector<TransportEvent>& out)
{
    std::vector<LinkSimulator::Item> ready;
    incoming.popReady(monotonicSeconds(), ready);
    for (auto& item : ready)
        out.push_back({item.eventType, item.peerId, std::move(item.bytes)});
}

ENetPacket* makePacket(std::span<const std::uint8_t> bytes, bool reliable)
{
    return enet_packet_create(bytes.data(), bytes.size(), reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
}

std::uint8_t channelFor(std::span<const std::uint8_t> bytes, bool reliable)
{
    if (reliable)
        return peekType(bytes) == MessageType::ContentChunk ? kChannelContent : kChannelReliable;
    if (peekType(bytes) == MessageType::RadarUpdate)
        return kChannelRadar;
    return kChannelUnreliable;
}

void sendPacket(ENetPeer* peer, std::span<const std::uint8_t> bytes, bool reliable)
{
    ENetPacket* packet = makePacket(bytes, reliable);
    // A refused packet (peer going away, or over the size limit) is still ours.
    if (packet && enet_peer_send(peer, channelFor(bytes, reliable), packet) != 0)
        enet_packet_destroy(packet);
}

} // namespace

// ---------------------------------------------------------------------------
// Server
// ---------------------------------------------------------------------------

EnetServerTransport::~EnetServerTransport()
{
    shutdown();
}

bool EnetServerTransport::listen(std::uint16_t port, std::size_t maxPeers, std::size_t maxPerAddress)
{
    ENetAddress address{};
    address.host = ENET_HOST_ANY;
    address.port = port;
    m_host = enet_host_create(&address, maxPeers, kChannelCount, 0, 0);
    if (!m_host)
        return false;
    m_host->duplicatePeers = maxPerAddress;
    m_host->maximumPacketSize = kMaxClientPacketBytes;
    m_host->maximumWaitingData = kMaxClientWaitingBytes;
    return true;
}

void EnetServerTransport::setLinkSimulation(const LinkSimulation& sim)
{
    m_outgoing.configure(sim);
    m_incoming.configure(sim);
}

void EnetServerTransport::poll(std::vector<TransportEvent>& out, std::uint32_t waitMs)
{
    if (!m_host)
        return;
    ENetEvent ev;
    int got = enet_host_service(m_host, &ev, waitMs);
    while (got > 0) {
        switch (ev.type) {
        case ENET_EVENT_TYPE_CONNECT: {
            const std::uint32_t id = m_nextPeerId++;
            ev.peer->data = reinterpret_cast<void*>(static_cast<std::uintptr_t>(id));
            m_peers[id] = ev.peer;
            deliverIncoming(m_incoming, out, {TransportEvent::Type::Connected, id, {}}, true);
            break;
        }
        case ENET_EVENT_TYPE_RECEIVE: {
            const auto id = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(ev.peer->data));
            TransportEvent packet{TransportEvent::Type::Packet, id,
                                  std::vector<std::uint8_t>(ev.packet->data, ev.packet->data + ev.packet->dataLength)};
            const bool reliable = (ev.packet->flags & ENET_PACKET_FLAG_RELIABLE) != 0;
            enet_packet_destroy(ev.packet);
            if (id != 0)
                deliverIncoming(m_incoming, out, std::move(packet), reliable);
            break;
        }
        case ENET_EVENT_TYPE_DISCONNECT: {
            const auto id = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(ev.peer->data));
            ev.peer->data = nullptr;
            if (id != 0) {
                m_peers.erase(id);
                deliverIncoming(m_incoming, out, {TransportEvent::Type::Disconnected, id, {}}, true);
            }
            break;
        }
        default:
            break;
        }
        got = enet_host_service(m_host, &ev, 0);
    }
    releaseIncoming(m_incoming, out);
}

void EnetServerTransport::sendNow(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable)
{
    const auto it = m_peers.find(peerId);
    if (it == m_peers.end())
        return;
    // ENet has one size limit for both directions, and the server sends bigger
    // messages than it accepts. Receiving only happens in poll().
    m_host->maximumPacketSize = kMaxServerPacketBytes;
    sendPacket(it->second, bytes, reliable);
    m_host->maximumPacketSize = kMaxClientPacketBytes;
}

void EnetServerTransport::send(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable)
{
    if (!m_outgoing.enabled())
        return sendNow(peerId, bytes, reliable);
    m_outgoing.push({0.0, peerId, std::vector<std::uint8_t>(bytes.begin(), bytes.end()), reliable}, monotonicSeconds());
}

void EnetServerTransport::disconnectLater(std::uint32_t peerId)
{
    const auto it = m_peers.find(peerId);
    if (it != m_peers.end())
        enet_peer_disconnect_later(it->second, 0);
}

void EnetServerTransport::flush()
{
    if (!m_host)
        return;
    std::vector<LinkSimulator::Item> ready;
    m_outgoing.popReady(monotonicSeconds(), ready);
    for (const auto& item : ready)
        sendNow(item.peerId, item.bytes, item.reliable);
    enet_host_flush(m_host);
}

void EnetServerTransport::shutdown()
{
    if (!m_host)
        return;
    for (auto& [id, peer] : m_peers)
        enet_peer_disconnect_now(peer, 0);
    m_peers.clear();
    enet_host_destroy(m_host);
    m_host = nullptr;
}

// ---------------------------------------------------------------------------
// Client
// ---------------------------------------------------------------------------

EnetClientTransport::~EnetClientTransport()
{
    disconnect();
    if (m_host)
        enet_host_destroy(m_host);
}

bool EnetClientTransport::connect(const std::string& host, std::uint16_t port)
{
    m_host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
    if (!m_host)
        return false;
    m_host->maximumPacketSize = kMaxServerPacketBytes;
    m_host->maximumWaitingData = kMaxServerWaitingBytes;
    ENetAddress address{};
    if (enet_address_set_host(&address, host.c_str()) != 0) {
        TG_ERROR("cannot resolve '{}'", host);
        return false;
    }
    address.port = port;
    m_peer = enet_host_connect(m_host, &address, kChannelCount, 0);
    return m_peer != nullptr;
}

void EnetClientTransport::setLinkSimulation(const LinkSimulation& sim)
{
    m_outgoing.configure(sim);
    m_incoming.configure(sim);
}

void EnetClientTransport::poll(std::vector<TransportEvent>& out, std::uint32_t waitMs)
{
    if (!m_host)
        return;
    ENetEvent ev;
    int got = enet_host_service(m_host, &ev, waitMs);
    while (got > 0) {
        switch (ev.type) {
        case ENET_EVENT_TYPE_CONNECT:
            m_connected = true;
            deliverIncoming(m_incoming, out, {TransportEvent::Type::Connected, 0, {}}, true);
            break;
        case ENET_EVENT_TYPE_RECEIVE: {
            TransportEvent packet{TransportEvent::Type::Packet, 0,
                                  std::vector<std::uint8_t>(ev.packet->data, ev.packet->data + ev.packet->dataLength)};
            const bool reliable = (ev.packet->flags & ENET_PACKET_FLAG_RELIABLE) != 0;
            enet_packet_destroy(ev.packet);
            deliverIncoming(m_incoming, out, std::move(packet), reliable);
            break;
        }
        case ENET_EVENT_TYPE_DISCONNECT:
            m_connected = false;
            m_peer = nullptr;
            deliverIncoming(m_incoming, out, {TransportEvent::Type::Disconnected, 0, {}}, true);
            break;
        default:
            break;
        }
        got = enet_host_service(m_host, &ev, 0);
    }
    releaseIncoming(m_incoming, out);

    std::vector<LinkSimulator::Item> ready;
    m_outgoing.popReady(monotonicSeconds(), ready);
    for (const auto& item : ready)
        sendNow(item.bytes, item.reliable);
    enet_host_flush(m_host);
}

void EnetClientTransport::sendNow(std::span<const std::uint8_t> bytes, bool reliable)
{
    if (m_peer && m_connected)
        sendPacket(m_peer, bytes, reliable);
}

void EnetClientTransport::send(std::span<const std::uint8_t> bytes, bool reliable)
{
    if (!m_outgoing.enabled())
        return sendNow(bytes, reliable);
    m_outgoing.push({0.0, 0, std::vector<std::uint8_t>(bytes.begin(), bytes.end()), reliable}, monotonicSeconds());
}

void EnetClientTransport::disconnect()
{
    if (m_peer) {
        enet_peer_disconnect_now(m_peer, 0);
        m_peer = nullptr;
    }
    m_connected = false;
}

std::uint32_t EnetClientTransport::roundTripMs() const
{
    return m_peer ? m_peer->roundTripTime : 0;
}

} // namespace tg::net
