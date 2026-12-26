#include "net/Transport.h"

#include "core/FixedTimestep.h"
#include "core/Log.h"
#include "net/Messages.h"
#include "net/Net.h"

#include <enet/enet.h>

#include <algorithm>
#include <mutex>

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
    item.reason = std::move(ev.reason);
    incoming.push(std::move(item), monotonicSeconds());
}

void releaseIncoming(LinkSimulator& incoming, std::vector<TransportEvent>& out)
{
    std::vector<LinkSimulator::Item> ready;
    incoming.popReady(monotonicSeconds(), ready);
    for (auto& item : ready)
        out.push_back({item.eventType, item.peerId, std::move(item.bytes), std::move(item.reason)});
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

// Goes with a packet until ENet frees it (delivered, or its peer gone).
struct Queued {
    std::shared_ptr<std::size_t> total;
    std::size_t bytes = 0;
};

void ENET_CALLBACK onPacketFreed(ENetPacket* packet)
{
    const std::unique_ptr<Queued> q(static_cast<Queued*>(packet->userData));
    *q->total -= q->bytes;
}

// `queued`: counts the packet's bytes for as long as ENet holds it.
void sendPacket(ENetPeer* peer, std::uint8_t channel, std::span<const std::uint8_t> bytes, bool reliable,
                const std::shared_ptr<std::size_t>& queued = nullptr)
{
    ENetPacket* packet = makePacket(bytes, reliable);
    if (packet && queued && reliable) {
        *queued += bytes.size();
        packet->userData = new Queued{queued, bytes.size()};
        packet->freeCallback = onPacketFreed;
    }
    // A refused packet (peer going away, or over the size limit) is still ours.
    if (packet && enet_peer_send(peer, channel, packet) != 0)
        enet_packet_destroy(packet);
}

// How long a checked address may wait before connecting.
constexpr double kVerifiedSeconds = 30.0;
constexpr double kCookiePeriodSeconds = 10.0;
constexpr std::size_t kMaxVerifiedAddresses = 16384;
// Ports of one IP address remembered at once (the oldest goes): no address
// can fill the table for the others. More when more connections are allowed.
constexpr std::size_t kMinPortsPerHost = 64;
// Key exchanges: a burst (enough for all an address may have at once, twice),
// then so many a second; and for all addresses together.
constexpr double kHostHandshakesPerSecond = 2.0;
constexpr double kHandshakesPerSecond = 200.0;
double handshakeBurst(std::size_t maxPerAddress)
{
    return std::max(8.0, 2.0 * static_cast<double>(maxPerAddress));
}
// What one poll() handles at most.
constexpr int kMaxEventsPerPoll = 4096;
constexpr double kMaxPollSeconds = 0.006;
constexpr double kAddressCheckSeconds = 5.0; // client: give up if the server never answers
constexpr double kResendSeconds = 0.25;

// ENet's intercept hook is a plain function: find the transport by its host.
std::mutex g_hostsMutex;
std::map<const ENetHost*, std::pair<EnetServerTransport*, EnetClientTransport*>> g_hosts;

int interceptHook(ENetHost* host, ENetEvent*)
{
    EnetServerTransport* server = nullptr;
    EnetClientTransport* client = nullptr;
    {
        const std::lock_guard lock(g_hostsMutex);
        const auto it = g_hosts.find(host);
        if (it == g_hosts.end())
            return 0;
        server = it->second.first;
        client = it->second.second;
    }
    return server ? server->intercept() : client ? client->intercept() : 0;
}

void registerHost(const ENetHost* host, EnetServerTransport* server, EnetClientTransport* client)
{
    const std::lock_guard lock(g_hostsMutex);
    g_hosts[host] = {server, client};
}

void unregisterHost(const ENetHost* host)
{
    const std::lock_guard lock(g_hostsMutex);
    g_hosts.erase(host);
}

std::uint64_t addressKey(const ENetAddress& a)
{
    return (static_cast<std::uint64_t>(a.host) << 16) | a.port;
}

std::array<std::uint8_t, 6> addressBytes(const ENetAddress& a)
{
    return {static_cast<std::uint8_t>(a.host), static_cast<std::uint8_t>(a.host >> 8),
            static_cast<std::uint8_t>(a.host >> 16), static_cast<std::uint8_t>(a.host >> 24),
            static_cast<std::uint8_t>(a.port), static_cast<std::uint8_t>(a.port >> 8)};
}

void sendDatagram(ENetHost* host, const ENetAddress& to, std::span<const std::uint8_t> bytes)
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
    shutdown();
}

bool EnetServerTransport::listen(std::uint16_t port, std::size_t maxPeers, std::size_t maxPerAddress)
{
    if (!cryptoInit())
        return false;
    if (!m_hasIdentity)
        setIdentity(makeIdentity());
    ENetAddress address{};
    address.host = ENET_HOST_ANY;
    address.port = port;
    m_host = enet_host_create(&address, maxPeers, kChannelCount, 0, 0);
    if (!m_host)
        return false;
    m_host->duplicatePeers = maxPerAddress;
    m_maxPerAddress = maxPerAddress;
    m_host->maximumPacketSize = kMaxClientPacketBytes + kSealOverhead;
    m_host->maximumWaitingData = kMaxClientWaitingBytes;
    m_host->intercept = interceptHook;
    registerHost(m_host, this, nullptr);
    return true;
}

void EnetServerTransport::setLinkSimulation(const LinkSimulation& sim)
{
    m_outgoing.configure(sim);
    m_incoming.configure(sim);
}

bool EnetServerTransport::verified(std::uint64_t address, double now)
{
    const auto it = m_verified.find(address);
    return it != m_verified.end() && it->second > now;
}

void EnetServerTransport::verify(std::uint32_t host, std::uint16_t port, double now)
{
    const std::uint64_t key = (static_cast<std::uint64_t>(host) << 16) | port;
    if (const auto it = m_verified.find(key); it != m_verified.end()) {
        // Renewed only once half spent, so repeating an echo costs nothing.
        if (it->second - now < kVerifiedSeconds / 2.0) {
            it->second = now + kVerifiedSeconds;
            m_expiries.emplace_back(it->second, key);
        }
        return;
    }
    forgetExpired(now);
    Host& h = m_hosts[host];
    if (h.ports.size() >= std::max(kMinPortsPerHost, 4 * m_maxPerAddress)) {
        m_verified.erase((static_cast<std::uint64_t>(host) << 16) | h.ports.front());
        h.ports.pop_front();
    }
    if (m_verified.size() >= kMaxVerifiedAddresses)
        return; // hundreds of addresses at once: newcomers wait for room
    m_verified[key] = now + kVerifiedSeconds;
    h.ports.push_back(port);
    m_expiries.emplace_back(now + kVerifiedSeconds, key);
}

void EnetServerTransport::forgetExpired(double now)
{
    while (!m_expiries.empty() && m_expiries.front().first <= now) {
        const std::uint64_t key = m_expiries.front().second;
        m_expiries.pop_front();
        const auto it = m_verified.find(key);
        if (it == m_verified.end() || it->second > now)
            continue; // pushed out already, or renewed since
        m_verified.erase(it);
        if (const auto h = m_hosts.find(static_cast<std::uint32_t>(key >> 16)); h != m_hosts.end())
            std::erase(h->second.ports, static_cast<std::uint16_t>(key));
    }
    if (now < m_nextHostSweep)
        return;
    m_nextHostSweep = now + 10.0;
    const double full = handshakeBurst(m_maxPerAddress) / kHostHandshakesPerSecond;
    std::erase_if(m_hosts, [&](const auto& entry) {
        return entry.second.ports.empty() && now - entry.second.handshakesAt > full; // its allowance is whole again
    });
}

bool EnetServerTransport::mayHandshake(std::uint32_t host, double now)
{
    const auto take = [now](double& left, double& at, double burst, double perSecond) {
        left = at == 0.0 ? burst : std::min(burst, left + (now - at) * perSecond);
        at = now;
        if (left < 1.0)
            return false;
        left -= 1.0;
        return true;
    };
    Host& h = m_hosts[host];
    return take(h.handshakes, h.handshakesAt, handshakeBurst(m_maxPerAddress), kHostHandshakesPerSecond) &&
           take(m_handshakes, m_handshakesAt, kHandshakesPerSecond, kHandshakesPerSecond);
}

int EnetServerTransport::intercept()
{
    const std::span<const std::uint8_t> data(m_host->receivedData, m_host->receivedDataLength);
    const ENetAddress from = m_host->receivedAddress;
    const double now = monotonicSeconds();
    if (data.size() >= kCookieMagic.size() && std::equal(kCookieMagic.begin(), kCookieMagic.end(), data.begin())) {
        // The central service's address proof: answered, a few a second at most
        // (each answer is a signature).
        if (data.size() == kProofChallengeBytes && data[kCookieMagic.size()] == kProofChallenge) {
            if (now - m_proofWindowStart >= 1.0) {
                m_proofWindowStart = now;
                m_proofAnswers = 0;
            }
            if (m_proofAnswers < kMaxProofAnswersPerSecond) {
                if (const auto answer = answerAddressProof(m_identity, data)) {
                    ++m_proofAnswers;
                    sendDatagram(m_host, from, *answer);
                }
            }
            return 1;
        }
        // The address check: nothing is kept until a cookie comes back.
        const auto datagram = parseCookieDatagram(data);
        if (!datagram)
            return 1;
        const auto window = static_cast<std::uint64_t>(now / kCookiePeriodSeconds);
        const auto address = addressBytes(from);
        if (datagram->kind == kCookieRequest) {
            sendDatagram(m_host, from, cookieMessage(kCookieReply, m_cookies.make(address, window)));
        } else if (datagram->kind == kCookieEcho && m_cookies.check(address, datagram->cookie, window)) {
            verify(from.host, from.port, now);
        }
        return 1;
    }
    // An ENet packet addressed to no peer is a connection attempt: only from
    // an address that passed the check (ENet then reserves a peer for it).
    if (data.size() >= 2) {
        const unsigned peerId = ((static_cast<unsigned>(data[0]) << 8) | data[1]) & ENET_PROTOCOL_MAXIMUM_PEER_ID;
        if (peerId == ENET_PROTOCOL_MAXIMUM_PEER_ID && !verified(addressKey(from), now))
            return 1;
    }
    return 0;
}

void EnetServerTransport::drop(std::uint32_t peerId, const char* why)
{
    const auto it = m_peers.find(peerId);
    if (it == m_peers.end())
        return;
    TG_WARN("dropping connection {}: {}", peerId, why);
    it->second.peer->data = nullptr;
    enet_peer_disconnect_now(it->second.peer, 0);
    const bool known = it->second.ready;
    m_peers.erase(it);
    if (known)
        deliverIncoming(m_incoming, m_events ? *m_events : m_late,
                        {TransportEvent::Type::Disconnected, peerId, {}, why}, true);
}

void EnetServerTransport::poll(std::vector<TransportEvent>& out, std::uint32_t waitMs)
{
    if (!m_host)
        return;
    m_events = &out;
    for (TransportEvent& late : m_late)
        out.push_back(std::move(late));
    m_late.clear();
    ENetEvent ev;
    int handled = 0;
    double stopAt = 0.0;
    int got = enet_host_service(m_host, &ev, waitMs);
    while (got > 0) {
        if (stopAt == 0.0)
            stopAt = monotonicSeconds() + kMaxPollSeconds; // from the first event: waiting for it doesn't count
        switch (ev.type) {
        case ENET_EVENT_TYPE_CONNECT: {
            // Not the game's yet: first the key exchange.
            if (!mayHandshake(ev.peer->address.host, monotonicSeconds())) {
                ev.peer->data = nullptr;
                enet_peer_disconnect_now(ev.peer, 0);
                break;
            }
            const std::uint32_t id = m_nextPeerId++;
            ev.peer->data = reinterpret_cast<void*>(static_cast<std::uintptr_t>(id));
            Peer& peer = m_peers[id];
            peer.peer = ev.peer;
            peer.connectedAt = monotonicSeconds();
            break;
        }
        case ENET_EVENT_TYPE_RECEIVE: {
            const auto id = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(ev.peer->data));
            const std::span<const std::uint8_t> bytes(ev.packet->data, ev.packet->dataLength);
            const bool reliable = (ev.packet->flags & ENET_PACKET_FLAG_RELIABLE) != 0;
            const auto it = m_peers.find(id);
            if (it == m_peers.end()) {
                enet_packet_destroy(ev.packet);
                break;
            }
            Peer& peer = it->second;
            if (!peer.ready) {
                std::string why;
                auto accepted = ev.channelID == kChannelReliable ? acceptClient(m_identity, bytes, &why) : std::nullopt;
                // The client's exchange key goes with Connected (join tickets name
                // it): copied before the packet is freed.
                std::vector<std::uint8_t> clientKey;
                if (accepted)
                    clientKey.assign(bytes.begin() + 4, bytes.begin() + 4 + 32);
                enet_packet_destroy(ev.packet);
                if (!accepted) {
                    drop(id, "bad key exchange");
                    break;
                }
                sendPacket(peer.peer, kChannelReliable, accepted->reply, true);
                peer.channel = std::move(accepted->channel);
                peer.ready = true;
                deliverIncoming(m_incoming, out, {TransportEvent::Type::Connected, id, std::move(clientKey), {}}, true);
                break;
            }
            auto opened = peer.channel.open(ev.channelID, bytes);
            enet_packet_destroy(ev.packet);
            if (!opened) {
                drop(id, "a packet failed its check");
                break;
            }
            deliverIncoming(m_incoming, out, {TransportEvent::Type::Packet, id, std::move(*opened), {}}, reliable);
            break;
        }
        case ENET_EVENT_TYPE_DISCONNECT: {
            const auto id = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(ev.peer->data));
            ev.peer->data = nullptr;
            const auto it = m_peers.find(id);
            if (it != m_peers.end()) {
                const bool known = it->second.ready;
                m_peers.erase(it);
                if (known)
                    deliverIncoming(m_incoming, out, {TransportEvent::Type::Disconnected, id, {}, {}}, true);
            }
            break;
        }
        default:
            break;
        }
        if (++handled >= kMaxEventsPerPoll || monotonicSeconds() >= stopAt)
            break;
        got = enet_host_service(m_host, &ev, 0);
    }
    // Connections that never finish their key exchange are dropped, and so
    // are those told to close that linger.
    const double now = monotonicSeconds();
    forgetExpired(now);
    std::vector<std::uint32_t> stalled, closing;
    for (const auto& [id, peer] : m_peers) {
        if (!peer.ready && now - peer.connectedAt > m_handshakeSeconds)
            stalled.push_back(id);
        else if (peer.closeAt > 0.0 && now >= peer.closeAt)
            closing.push_back(id);
    }
    for (const std::uint32_t id : stalled)
        drop(id, "no key exchange in time");
    for (const std::uint32_t id : closing)
        drop(id, "told to close, and didn't");
    releaseIncoming(m_incoming, out);
    m_events = nullptr;
}

void EnetServerTransport::sendNow(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable)
{
    const auto it = m_peers.find(peerId);
    if (it == m_peers.end() || !it->second.ready)
        return;
    const std::uint8_t channel = channelFor(bytes, reliable);
    const auto sealed = it->second.channel.seal(channel, bytes);
    // ENet has one size limit for both directions, and the server sends bigger
    // messages than it accepts. Receiving only happens in poll().
    m_host->maximumPacketSize = kMaxServerPacketBytes + kSealOverhead;
    sendPacket(it->second.peer, channel, sealed, reliable, it->second.queued);
    m_host->maximumPacketSize = kMaxClientPacketBytes + kSealOverhead;
    if (*it->second.queued > kMaxClientQueuedBytes)
        drop(peerId, "it isn't taking what it is sent");
}

std::vector<PeerStats> EnetServerTransport::stats() const
{
    std::vector<PeerStats> out;
    out.reserve(m_peers.size());
    // The simulator delays both directions, unseen by ENet.
    const std::uint32_t delay = 2 * static_cast<std::uint32_t>(std::max(0, m_outgoing.simulation().latencyMs));
    const std::uint32_t jitter = static_cast<std::uint32_t>(std::max(0, m_outgoing.simulation().jitterMs));
    for (const auto& [id, peer] : m_peers)
        if (peer.ready)
            out.push_back({id, peer.peer->roundTripTime + delay, peer.peer->roundTripTimeVariance + jitter, *peer.queued});
    return out;
}

std::uint32_t EnetServerTransport::addressOf(std::uint32_t peerId) const
{
    const auto it = m_peers.find(peerId);
    return it == m_peers.end() ? 0 : it->second.peer->address.host;
}

void EnetServerTransport::send(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable)
{
    if (!m_outgoing.enabled())
        return sendNow(peerId, bytes, reliable);
    m_outgoing.push({0.0, peerId, std::vector<std::uint8_t>(bytes.begin(), bytes.end()), reliable, false,
                     TransportEvent::Type::Packet, {}},
                    monotonicSeconds());
}

void EnetServerTransport::disconnectLater(std::uint32_t peerId)
{
    const auto it = m_peers.find(peerId);
    if (it == m_peers.end() || it->second.closeAt > 0.0)
        return;
    it->second.closeAt = monotonicSeconds() + m_closeSeconds;
    enet_peer_disconnect_later(it->second.peer, 0);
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
        enet_peer_disconnect_now(peer.peer, 0);
    m_peers.clear();
    unregisterHost(m_host);
    enet_host_destroy(m_host);
    m_host = nullptr;
}

// ---------------------------------------------------------------------------
// Client
// ---------------------------------------------------------------------------

EnetClientTransport::~EnetClientTransport()
{
    disconnect();
    if (m_host) {
        unregisterHost(m_host);
        enet_host_destroy(m_host);
    }
}

bool EnetClientTransport::connect(const std::string& host, std::uint16_t port, const std::optional<PublicKey>& expected)
{
    if (!cryptoInit())
        return false;
    m_host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
    if (!m_host)
        return false;
    m_host->maximumPacketSize = kMaxServerPacketBytes + kSealOverhead;
    m_host->maximumWaitingData = kMaxServerWaitingBytes;
    m_host->intercept = interceptHook;
    registerHost(m_host, nullptr, this);
    ENetAddress address{};
    if (enet_address_set_host(&address, host.c_str()) != 0) {
        TG_ERROR("cannot resolve '{}'", host);
        return false;
    }
    address.port = port;
    m_serverHost = address.host;
    m_serverPort = port;
    m_expected = expected;
    if (!m_handshake)
        m_handshake = std::make_unique<ClientHandshake>(); // else the one prepareKey() made
    m_state = State::AddressCheck;
    m_startedAt = m_lastSent = monotonicSeconds();
    sendDatagram(m_host, address, cookieRequest());
    return true;
}

int EnetClientTransport::intercept()
{
    const std::span<const std::uint8_t> data(m_host->receivedData, m_host->receivedDataLength);
    if (data.size() < kCookieMagic.size() || !std::equal(kCookieMagic.begin(), kCookieMagic.end(), data.begin()))
        return 0;
    const ENetAddress from = m_host->receivedAddress;
    const auto datagram = parseCookieDatagram(data);
    if (datagram && datagram->kind == kCookieReply && from.host == m_serverHost && from.port == m_serverPort &&
        m_state == State::AddressCheck && !m_cookie)
        m_cookie = datagram->cookie;
    return 1;
}

void EnetClientTransport::setLinkSimulation(const LinkSimulation& sim)
{
    m_outgoing.configure(sim);
    m_incoming.configure(sim);
}

void EnetClientTransport::fail(std::vector<TransportEvent>& out, const std::string& why)
{
    TG_WARN("connection failed: {}", why);
    if (m_peer) {
        enet_peer_disconnect_now(m_peer, 0);
        m_peer = nullptr;
    }
    m_state = State::Idle;
    deliverIncoming(m_incoming, out, {TransportEvent::Type::Disconnected, 0, {}, why}, true);
}

void EnetClientTransport::poll(std::vector<TransportEvent>& out, std::uint32_t waitMs)
{
    if (!m_host)
        return;
    const double now = monotonicSeconds();
    ENetAddress server{};
    server.host = m_serverHost;
    server.port = m_serverPort;
    if (m_state == State::AddressCheck) {
        if (!m_peer && now - m_startedAt > kAddressCheckSeconds)
            return fail(out, "no answer from the server");
        if (now - m_lastSent >= kResendSeconds) {
            // Lost datagrams: ask again, or echo again while ENet connects.
            sendDatagram(m_host, server, m_cookie ? cookieMessage(kCookieEcho, *m_cookie) : cookieRequest());
            m_lastSent = now;
        }
    }
    ENetEvent ev;
    int got = enet_host_service(m_host, &ev, waitMs);
    while (got > 0) {
        switch (ev.type) {
        case ENET_EVENT_TYPE_CONNECT:
            // ENet is up; now the key exchange.
            m_state = State::KeyExchange;
            sendPacket(m_peer, kChannelReliable, m_handshake->hello(), true);
            break;
        case ENET_EVENT_TYPE_RECEIVE: {
            const std::span<const std::uint8_t> bytes(ev.packet->data, ev.packet->dataLength);
            const bool reliable = (ev.packet->flags & ENET_PACKET_FLAG_RELIABLE) != 0;
            const std::uint8_t channel = ev.channelID;
            if (m_state == State::KeyExchange) {
                std::string why;
                PublicKey identity{};
                auto secure = channel == kChannelReliable ? m_handshake->finish(bytes, m_expected, &identity, &why)
                                                          : std::nullopt;
                enet_packet_destroy(ev.packet);
                if (!secure) {
                    fail(out, why.empty() ? std::string("the server's key exchange is malformed") : why);
                    break;
                }
                m_channel = std::move(*secure);
                m_serverIdentity = identity;
                m_handshake.reset();
                m_state = State::Ready;
                deliverIncoming(m_incoming, out, {TransportEvent::Type::Connected, 0, {}, {}}, true);
                break;
            }
            auto opened = m_state == State::Ready ? m_channel.open(channel, bytes) : std::nullopt;
            enet_packet_destroy(ev.packet);
            if (!opened) {
                if (m_state == State::Ready)
                    fail(out, "a packet from the server failed its check");
                break;
            }
            deliverIncoming(m_incoming, out, {TransportEvent::Type::Packet, 0, std::move(*opened), {}}, reliable);
            break;
        }
        case ENET_EVENT_TYPE_DISCONNECT: {
            const bool wasReady = m_state == State::Ready;
            m_peer = nullptr;
            if (m_state != State::Idle) {
                m_state = State::Idle;
                deliverIncoming(m_incoming, out,
                                {TransportEvent::Type::Disconnected, 0, {}, wasReady ? "" : "no answer from the server"},
                                true);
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
    if (m_state == State::AddressCheck && m_cookie && !m_peer) {
        sendDatagram(m_host, server, cookieMessage(kCookieEcho, *m_cookie));
        m_lastSent = monotonicSeconds();
        m_peer = enet_host_connect(m_host, &server, kChannelCount, 0);
        if (!m_peer)
            fail(out, "cannot open a connection");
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
    if (!m_peer || m_state != State::Ready)
        return;
    const std::uint8_t channel = channelFor(bytes, reliable);
    sendPacket(m_peer, channel, m_channel.seal(channel, bytes), reliable);
}

void EnetClientTransport::send(std::span<const std::uint8_t> bytes, bool reliable)
{
    if (!m_outgoing.enabled())
        return sendNow(bytes, reliable);
    m_outgoing.push({0.0, 0, std::vector<std::uint8_t>(bytes.begin(), bytes.end()), reliable, false,
                     TransportEvent::Type::Packet, {}},
                    monotonicSeconds());
}

void EnetClientTransport::disconnect()
{
    if (m_peer) {
        enet_peer_disconnect_now(m_peer, 0);
        m_peer = nullptr;
    }
    m_state = State::Idle;
}

std::uint32_t EnetClientTransport::roundTripMs() const
{
    return m_peer ? m_peer->roundTripTime : 0;
}

} // namespace tg::net
