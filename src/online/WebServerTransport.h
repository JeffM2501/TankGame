#pragma once

// A game server's end of the browser players' connections: WebSockets
// carrying what net/SocketClient.h describes. It listens on this computer
// only; a web server in front (Caddy, see deploy/) has the certificate and
// passes them on, naming the player's address in X-Forwarded-For.
//
// The WebSocket library runs a thread for each connection. They only queue
// what arrives: everything else happens on the thread that calls Poll(), and
// nothing here waits for a slow client.

#include "net/Transport.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tg::online
{

// Whether a --web-url is one browsers can use: wss://HOST[:PORT]/PATH, or
// ws:// to this machine (for development).
[[nodiscard]] bool CheckWebUrl(std::string_view url, std::string* error);

// The player's address from X-Forwarded-For (the last one, which our own
// proxy added), as a number in network byte order. IPv6 addresses become a
// number in the unused 240.0.0.0/4 range, one per /64 network. 0: not an address.
[[nodiscard]] std::uint32_t ForwardedAddress(std::string_view header);

class WebServerTransport : public net::ServerTransport
{
public:
    struct Config
    {
        net::ServerIdentity identity;
        std::uint16_t port = 0; // 0: one that is free
        std::size_t maxConnections = 256;
        std::size_t maxPerAddress = net::DEFAULT_MAX_PER_ADDRESS;
        // The page players come from ("https://host"); pages on this computer always may.
        std::string origin;
        // Numbers for new connections, shared with the server's other transport.
        std::function<std::uint32_t()> newPeerId;
        double handshakeSeconds = 5.0;
        double closeSeconds = 5.0;
    };

    explicit WebServerTransport(Config config);
    ~WebServerTransport() override;

    bool Listen(std::string* error);
    [[nodiscard]] std::uint16_t Port() const;
    // Whether this connection is one of ours.
    [[nodiscard]] bool Has(std::uint32_t peerId) const
    {
        return m_peers.contains(peerId);
    }

    void Poll(std::vector<net::TransportEvent>& out, std::uint32_t waitMs = 0) override; // never waits
    // Messages that may be lost are left out while the client is behind.
    void Send(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable) override;
    [[nodiscard]] std::vector<net::PeerStats> Stats() const override;
    [[nodiscard]] std::uint32_t AddressOf(std::uint32_t peerId) const override;
    void DisconnectLater(std::uint32_t peerId) override;
    void Flush() override;
    void Shutdown() override;

private:
    struct Connection; // shared with its thread
    struct Shared;
    struct Peer
    {
        std::shared_ptr<Connection> connection;
        net::SecureChannel channel;
        double closeAt = 0.0; // > 0: told to close, and cut then
        double pingAt = 0.0;
        std::uint64_t sent = 0, received = 0;             // bytes of messages; received: as the client says
        std::deque<std::pair<std::uint64_t, double>> way; // what is on its way: `sent` after a message, and when
    };
    struct Allowance
    {
        double left = 0.0, at = 0.0;
    };
    [[nodiscard]] bool MayHandshake(std::uint32_t address, double now);
    void OnArrived(const std::shared_ptr<Connection>& connection, std::vector<std::uint8_t> frame,
                   std::vector<net::TransportEvent>& out);
    void Drop(std::uint32_t peerId, const char* why, std::vector<net::TransportEvent>& out);
    static void TakeReport(Peer& peer);

    Config m_config;
    std::shared_ptr<Shared> m_shared;
    std::map<std::shared_ptr<Connection>, double> m_newcomers; // before their key exchange, and since when
    std::map<std::uint32_t, Peer> m_peers;
    std::map<std::uint32_t, Allowance> m_handshakes; // by address
    std::vector<net::TransportEvent> m_late;         // from outside Poll(): given at the next one
};

} // namespace tg::online
