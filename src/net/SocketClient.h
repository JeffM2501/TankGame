#pragma once

// A client's connection over a WebSocket, for programs that can't send UDP:
// the browser version (docs/WEB.md, milestone 5). online/WebServerTransport.h
// is the server's end.
//
// The key exchange and the sealing are those of the ENet transports (see
// net/Secure.h), so join tickets and server keys work the same. The address
// check isn't needed: TCP has done it. Every message starts with a byte that
// says what it is: a channel (Net.h), followed by what ENet would have
// carried on it, or one of the FRAME_ kinds below.
//
// TCP delivers late rather than never, so a slow link would fill up with
// snapshots nobody needs any more. The client therefore reports how much has
// reached the game, and the server holds snapshots back from one that is behind.

#include "net/Transport.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tg::net
{

// Client to server: u32, how many bytes of messages have arrived so far (it wraps).
inline constexpr std::uint8_t FRAME_RECEIVED = 0xA0;
// Client to server: u32, anything. The server sends the same message back.
inline constexpr std::uint8_t FRAME_ECHO = 0xA1;
inline constexpr std::size_t COUNTER_FRAME_BYTES = 5;

[[nodiscard]] std::vector<std::uint8_t> CounterFrame(std::uint8_t kind, std::uint32_t value);
// The value of a FRAME_ message; nullopt if it isn't one.
[[nodiscard]] std::optional<std::uint32_t> CounterOf(std::span<const std::uint8_t> frame);

// A WebSocket carrying binary messages, however this program comes by one.
class MessageSocket
{
public:
    enum class State
    {
        OPENING,
        OPEN,
        CLOSED
    };

    MessageSocket() = default;
    virtual ~MessageSocket() = default;
    MessageSocket(const MessageSocket&) = delete;
    MessageSocket& operator=(const MessageSocket&) = delete;

    virtual bool Open(const std::string& url) = 0;
    [[nodiscard]] virtual State GetState() const = 0;
    // The next message that arrived; false: none waiting. Those from before it closed can still be taken.
    virtual bool Take(std::vector<std::uint8_t>& out) = 0;
    virtual void Send(std::span<const std::uint8_t> bytes) = 0;
    // Bytes given to Send() that haven't left yet.
    [[nodiscard]] virtual std::size_t Unsent() const = 0;
    virtual void Close() = 0;
};

class SocketClientTransport : public ClientTransport
{
public:
    explicit SocketClientTransport(std::unique_ptr<MessageSocket> socket);
    ~SocketClientTransport() override;

    // `host`: a ws:// or wss:// address (then the port isn't used), or a host for ws://host:port.
    bool Connect(const std::string& host, std::uint16_t port,
                 const std::optional<PublicKey>& expected = std::nullopt) override;
    const PublicKey& PrepareKey() override;
    void SetLinkSimulation(const LinkSimulation& sim) override;
    void Poll(std::vector<TransportEvent>& out, std::uint32_t waitMs = 0) override; // never waits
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
    [[nodiscard]] std::uint32_t RoundTripMs() const override
    {
        return m_roundTripMs;
    }

private:
    enum class State
    {
        IDLE,
        OPENING,
        KEY_EXCHANGE,
        READY
    };
    void Fail(std::vector<TransportEvent>& out, const std::string& why);
    // False: the connection was ended.
    bool OnFrame(std::span<const std::uint8_t> frame, std::vector<TransportEvent>& out);

    std::unique_ptr<MessageSocket> m_socket;
    State m_state = State::IDLE;
    std::unique_ptr<ClientHandshake> m_handshake;
    std::optional<PublicKey> m_expected, m_serverIdentity;
    SecureChannel m_channel;
    std::uint32_t m_received = 0, m_reported = 0;
    double m_startedAt = 0.0, m_reportedAt = 0.0, m_echoAt = 0.0;
    std::uint32_t m_roundTripMs = 0;
};

} // namespace tg::net
