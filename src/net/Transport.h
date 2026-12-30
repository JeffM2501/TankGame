#pragma once

// How the server and client reach each other: the two interfaces, and the ENet
// transports, with an optional link simulator that adds latency, jitter and
// packet loss for testing bad networks. net/MemoryTransport.h has the other
// kind, for a server in the same program.

#include "net/Net.h"
#include "net/Secure.h"

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

struct _ENetHost;
struct _ENetPeer;

namespace tg::net
{

struct LinkSimulation
{
    int latencyMs = 0;        // added one-way delay, in each direction
    int jitterMs = 0;         // extra random delay 0..jitter (can reorder unreliable packets)
    float lossPercent = 0.0f; // unreliable packets dropped (reliable ones are never dropped)

    [[nodiscard]] bool Enabled() const
    {
        return latencyMs > 0 || jitterMs > 0 || lossPercent > 0.0f;
    }
};

struct TransportEvent
{
    enum class Type
    {
        CONNECTED,
        DISCONNECTED,
        PACKET
    };
    Type type = Type::PACKET;
    std::uint32_t peerId = 0;
    std::vector<std::uint8_t> bytes; // Packet: the message; Connected (server): the client's exchange key
    std::string reason;              // Disconnected: why, when the transport knows
};

// Delays (and maybe drops) packets according to a LinkSimulation.
class LinkSimulator
{
public:
    struct Item
    {
        double releaseAt = 0.0;
        std::uint32_t peerId = 0;
        std::vector<std::uint8_t> bytes;
        bool reliable = false;
        bool connectionEvent = false; // carries a Connected/Disconnected event (never dropped)
        TransportEvent::Type eventType = TransportEvent::Type::PACKET;
        std::string reason;
    };

    void Configure(const LinkSimulation& sim)
    {
        m_sim = sim;
    }
    [[nodiscard]] bool Enabled() const
    {
        return m_sim.Enabled();
    }
    [[nodiscard]] const LinkSimulation& Simulation() const
    {
        return m_sim;
    }
    // Returns false if the packet was dropped.
    bool Push(Item item, double now);
    // Moves items whose time has come into `ready`, in release order.
    void PopReady(double now, std::vector<Item>& ready);

private:
    LinkSimulation m_sim;
    std::deque<Item> m_items; // sorted by releaseAt
    double m_lastReliableRelease = 0.0;
    std::uint32_t m_rng = 0x9E3779B9u;
};

// How one connection is doing.
struct PeerStats
{
    std::uint32_t peerId = 0;
    std::uint32_t pingMs = 0;    // round trip, the link simulation's delay included
    std::uint32_t jitterMs = 0;  // how much it varies
    std::size_t queuedBytes = 0; // reliable data sent but not yet acknowledged
};

// A server's end of every connection.
class ServerTransport
{
public:
    ServerTransport() = default;
    virtual ~ServerTransport() = default;
    ServerTransport(const ServerTransport&) = delete;
    ServerTransport& operator=(const ServerTransport&) = delete;

    // Appends what has happened, waiting up to waitMs for something to.
    virtual void Poll(std::vector<TransportEvent>& out, std::uint32_t waitMs = 0) = 0;
    virtual void Send(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable) = 0;
    [[nodiscard]] virtual std::vector<PeerStats> Stats() const = 0;
    // The peer's IP address as a number (0: no such peer).
    [[nodiscard]] virtual std::uint32_t AddressOf(std::uint32_t peerId) const = 0;
    // Disconnects once queued packets have been sent.
    virtual void DisconnectLater(std::uint32_t peerId) = 0;
    virtual void Flush() = 0;
    virtual void Shutdown() = 0;
};

// A client's end of its connection.
class ClientTransport
{
public:
    ClientTransport() = default;
    virtual ~ClientTransport() = default;
    ClientTransport(const ClientTransport&) = delete;
    ClientTransport& operator=(const ClientTransport&) = delete;

    // Starts connecting. With `expected`, the server must prove it holds that
    // identity key; without it any key is taken (a server named by address).
    virtual bool Connect(const std::string& host, std::uint16_t port,
                         const std::optional<PublicKey>& expected = std::nullopt) = 0;
    // Makes the exchange key the next Connect() uses, so a join ticket can
    // name it first.
    virtual const PublicKey& PrepareKey() = 0;
    virtual void SetLinkSimulation(const LinkSimulation& sim) = 0;
    virtual void Poll(std::vector<TransportEvent>& out, std::uint32_t waitMs = 0) = 0;
    virtual void Send(std::span<const std::uint8_t> bytes, bool reliable) = 0;
    virtual void Disconnect() = 0;
    [[nodiscard]] virtual bool Connected() const = 0;
    // The server's identity key, once it has proved it holds it.
    [[nodiscard]] virtual const std::optional<PublicKey>& GetServerIdentity() const = 0;
    [[nodiscard]] virtual std::uint32_t RoundTripMs() const = 0;
};

// What this program reaches servers with: ENet, or in the browser version a
// WebSocket (net/SocketClient.h).
[[nodiscard]] std::unique_ptr<ClientTransport> MakeClientTransport();

// Both ENet transports encrypt everything they carry (see net/Secure.h): the
// address check and key exchange run before the game sees Connected, and a
// packet that fails its check ends the connection.
class EnetServerTransport : public ServerTransport
{
public:
    EnetServerTransport() = default;
    ~EnetServerTransport() override;

    // The key the server proves itself with (call before Listen(); without
    // it, a fresh one is made, as tests want).
    void SetIdentity(const ServerIdentity& identity)
    {
        m_identity = identity;
        m_hasIdentity = true;
    }
    [[nodiscard]] const PublicKey& IdentityKey() const
    {
        return m_identity.publicKey;
    }
    // Connections that haven't finished their key exchange by then are dropped.
    void SetHandshakeTimeout(double seconds)
    {
        m_handshakeSeconds = seconds;
    }
    // A connection told to close (DisconnectLater) is cut by then, sent or not.
    void SetCloseTimeout(double seconds)
    {
        m_closeSeconds = seconds;
    }
    // At most maxPerAddress connections from one IP address; further ones get
    // no answer. Client packets over MAX_CLIENT_PACKET_BYTES are dropped unread.
    bool Listen(std::uint16_t port, std::size_t maxPeers, std::size_t maxPerAddress = DEFAULT_MAX_PER_ADDRESS);
    // Listens on 127.0.0.1 alone, on a port that is free: only this computer can connect.
    bool ListenLocal(std::size_t maxPeers);
    // A number for a new connection, for another transport of the same server to use.
    [[nodiscard]] std::uint32_t NewPeerId()
    {
        return m_nextPeerId++;
    }
    // The port it listens on (0: it doesn't).
    [[nodiscard]] std::uint16_t Port() const;
    void SetLinkSimulation(const LinkSimulation& sim);
    // Waits up to waitMs for network activity, then appends events. Handles a
    // bounded amount at a time, so a flood can't keep the caller from its
    // other work; the rest waits for the next call.
    void Poll(std::vector<TransportEvent>& out, std::uint32_t waitMs = 0) override;
    // A peer with more than MAX_CLIENT_QUEUED_BYTES waiting is dropped.
    void Send(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable) override;
    [[nodiscard]] std::vector<PeerStats> Stats() const override;
    [[nodiscard]] std::uint32_t AddressOf(std::uint32_t peerId) const override;
    void DisconnectLater(std::uint32_t peerId) override;
    void Flush() override;
    void Shutdown() override;

    // For the raw-datagram hook (see Transport.cpp); not for callers.
    int Intercept();

private:
    struct Peer
    {
        _ENetPeer* peer = nullptr;
        bool ready = false; // key exchange done; the game knows it
        double connectedAt = 0.0;
        double closeAt = 0.0;                                                   // > 0: told to close, and cut then
        std::shared_ptr<std::size_t> queued = std::make_shared<std::size_t>(0); // reliable bytes ENet holds for it
        SecureChannel channel;
    };
    // One IP address: the ports of it that passed the address check (oldest
    // first), and how many key exchanges it may still start.
    struct Host
    {
        std::deque<std::uint16_t> ports;
        double handshakes = 0.0;
        double handshakesAt = 0.0;
    };
    bool ListenOn(std::uint32_t host, std::uint16_t port, std::size_t maxPeers, std::size_t maxPerAddress);
    void SendNow(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable);
    void Drop(std::uint32_t peerId, const char* why); // ends a connection that broke the rules
    [[nodiscard]] bool Verified(std::uint64_t address, double now);
    void Verify(std::uint32_t host, std::uint16_t port, double now);
    void ForgetExpired(double now); // checked addresses, and hosts with nothing left to remember
    // Whether this address may start another key exchange (each costs a signature and more).
    [[nodiscard]] bool MayHandshake(std::uint32_t host, double now);
    static constexpr int MAX_PROOF_ANSWERS_PER_SECOND = 20;
    double m_proofWindowStart = 0.0;
    int m_proofAnswers = 0;

    _ENetHost* m_host = nullptr;
    ServerIdentity m_identity;
    bool m_hasIdentity = false;
    double m_handshakeSeconds = 5.0;
    double m_closeSeconds = 5.0;
    std::size_t m_maxPerAddress = DEFAULT_MAX_PER_ADDRESS;
    CookieMaker m_cookies;
    std::unordered_map<std::uint64_t, double> m_verified;    // address -> until when it may connect
    std::deque<std::pair<double, std::uint64_t>> m_expiries; // when to look at each again, in order
    std::unordered_map<std::uint32_t, Host> m_hosts;
    double m_nextHostSweep = 0.0;
    double m_handshakes = 0.0, m_handshakesAt = 0.0; // the same allowance for everyone together
    std::vector<TransportEvent> m_late;              // from outside Poll(): given at the next one
    std::map<std::uint32_t, Peer> m_peers;
    std::uint32_t m_nextPeerId = 1;
    std::vector<TransportEvent>* m_events = nullptr; // during Poll()
    LinkSimulator m_outgoing;
    LinkSimulator m_incoming;
};

class EnetClientTransport : public ClientTransport
{
public:
    EnetClientTransport() = default;
    ~EnetClientTransport() override;

    bool Connect(const std::string& host, std::uint16_t port,
                 const std::optional<PublicKey>& expected = std::nullopt) override;
    const PublicKey& PrepareKey() override
    {
        if (!m_handshake)
        {
            m_handshake = std::make_unique<ClientHandshake>();
        }
        return m_handshake->GetPublicKey();
    }
    void SetLinkSimulation(const LinkSimulation& sim) override;
    void Poll(std::vector<TransportEvent>& out, std::uint32_t waitMs = 0) override;
    void Send(std::span<const std::uint8_t> bytes, bool reliable) override;
    void Disconnect() override;
    [[nodiscard]] bool Connected() const override
    {
        return m_state == State::READY;
    }
    [[nodiscard]] const std::optional<PublicKey>& GetServerIdentity() const override
    {
        return m_serverIdentity;
    }
    // Round-trip time as measured by ENet (ms).
    [[nodiscard]] std::uint32_t RoundTripMs() const override;

    // For the raw-datagram hook (see Transport.cpp); not for callers.
    int Intercept();

private:
    enum class State
    {
        IDLE,
        ADDRESS_CHECK,
        KEY_EXCHANGE,
        READY
    };
    void SendNow(std::span<const std::uint8_t> bytes, bool reliable);
    void Fail(std::vector<TransportEvent>& out, const std::string& why);

    _ENetHost* m_host = nullptr;
    _ENetPeer* m_peer = nullptr;
    State m_state = State::IDLE;
    std::uint32_t m_serverHost = 0; // ENet's address, network byte order
    std::uint16_t m_serverPort = 0;
    double m_startedAt = 0.0, m_lastSent = 0.0;
    std::optional<std::array<std::uint8_t, COOKIE_BYTES>> m_cookie;
    std::unique_ptr<ClientHandshake> m_handshake;
    std::optional<PublicKey> m_expected;
    std::optional<PublicKey> m_serverIdentity;
    SecureChannel m_channel;
    LinkSimulator m_outgoing;
    LinkSimulator m_incoming;
};

} // namespace tg::net
