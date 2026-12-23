#pragma once

// ENet transports for server and client, with an optional link simulator that
// adds latency, jitter and packet loss for testing bad networks.

#include "net/Net.h"

#include <cstdint>
#include <deque>
#include <map>
#include <span>
#include <string>
#include <vector>

struct _ENetHost;
struct _ENetPeer;

namespace tg::net {

struct LinkSimulation {
    int latencyMs = 0;        // added one-way delay, in each direction
    int jitterMs = 0;         // extra random delay 0..jitter (can reorder unreliable packets)
    float lossPercent = 0.0f; // unreliable packets dropped (reliable ones are never dropped)

    [[nodiscard]] bool enabled() const { return latencyMs > 0 || jitterMs > 0 || lossPercent > 0.0f; }
};

struct TransportEvent {
    enum class Type { Connected, Disconnected, Packet };
    Type type = Type::Packet;
    std::uint32_t peerId = 0;
    std::vector<std::uint8_t> bytes;
};

// Delays (and maybe drops) packets according to a LinkSimulation.
class LinkSimulator {
public:
    struct Item {
        double releaseAt = 0.0;
        std::uint32_t peerId = 0;
        std::vector<std::uint8_t> bytes;
        bool reliable = false;
        bool connectionEvent = false; // carries a Connected/Disconnected event (never dropped)
        TransportEvent::Type eventType = TransportEvent::Type::Packet;
    };

    void configure(const LinkSimulation& sim) { m_sim = sim; }
    [[nodiscard]] bool enabled() const { return m_sim.enabled(); }
    // Returns false if the packet was dropped.
    bool push(Item item, double now);
    // Moves items whose time has come into `ready`, in release order.
    void popReady(double now, std::vector<Item>& ready);

private:
    LinkSimulation m_sim;
    std::deque<Item> m_items; // sorted by releaseAt
    double m_lastReliableRelease = 0.0;
    std::uint32_t m_rng = 0x9E3779B9u;
};

class EnetServerTransport {
public:
    EnetServerTransport() = default;
    ~EnetServerTransport();
    EnetServerTransport(const EnetServerTransport&) = delete;
    EnetServerTransport& operator=(const EnetServerTransport&) = delete;

    // At most maxPerAddress connections from one IP address; further ones get
    // no answer. Client packets over kMaxClientPacketBytes are dropped unread.
    bool listen(std::uint16_t port, std::size_t maxPeers, std::size_t maxPerAddress = kDefaultMaxPerAddress);
    void setLinkSimulation(const LinkSimulation& sim);
    // Waits up to waitMs for network activity, then appends events.
    void poll(std::vector<TransportEvent>& out, std::uint32_t waitMs = 0);
    void send(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable);
    // Disconnects once queued packets have been sent.
    void disconnectLater(std::uint32_t peerId);
    void flush();
    void shutdown();

private:
    void sendNow(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable);

    _ENetHost* m_host = nullptr;
    std::map<std::uint32_t, _ENetPeer*> m_peers;
    std::uint32_t m_nextPeerId = 1;
    LinkSimulator m_outgoing;
    LinkSimulator m_incoming;
};

class EnetClientTransport {
public:
    EnetClientTransport() = default;
    ~EnetClientTransport();
    EnetClientTransport(const EnetClientTransport&) = delete;
    EnetClientTransport& operator=(const EnetClientTransport&) = delete;

    bool connect(const std::string& host, std::uint16_t port);
    void setLinkSimulation(const LinkSimulation& sim);
    void poll(std::vector<TransportEvent>& out, std::uint32_t waitMs = 0);
    void send(std::span<const std::uint8_t> bytes, bool reliable);
    void disconnect();
    [[nodiscard]] bool connected() const { return m_connected; }
    // Round-trip time as measured by ENet (ms).
    [[nodiscard]] std::uint32_t roundTripMs() const;

private:
    void sendNow(std::span<const std::uint8_t> bytes, bool reliable);

    _ENetHost* m_host = nullptr;
    _ENetPeer* m_peer = nullptr;
    bool m_connected = false;
    LinkSimulator m_outgoing;
    LinkSimulator m_incoming;
};

} // namespace tg::net
