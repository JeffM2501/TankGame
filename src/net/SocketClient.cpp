#include "net/SocketClient.h"

#include "core/FixedTimestep.h"
#include "core/Log.h"
#include "net/Messages.h"

#include <format>
#include <utility>

namespace tg::net
{

namespace
{

constexpr double CONNECT_SECONDS = 8.0;
constexpr double REPORT_SECONDS = 0.05; // how often the server hears what has arrived
constexpr double ECHO_SECONDS = 1.0;
constexpr std::size_t MAX_UNSENT_BYTES = 16 * 1024; // past this, inputs are left out: newer ones repeat them

std::uint32_t NowMs()
{
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(MonotonicSeconds() * 1000.0));
}

std::vector<std::uint8_t> Frame(std::uint8_t channel, std::span<const std::uint8_t> bytes)
{
    std::vector<std::uint8_t> out;
    out.reserve(bytes.size() + 1);
    out.push_back(channel);
    out.insert(out.end(), bytes.begin(), bytes.end());
    return out;
}

} // namespace

std::vector<std::uint8_t> CounterFrame(std::uint8_t kind, std::uint32_t value)
{
    return {kind, static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
            static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)};
}

std::optional<std::uint32_t> CounterOf(std::span<const std::uint8_t> frame)
{
    if (frame.size() != COUNTER_FRAME_BYTES || (frame[0] != FRAME_RECEIVED && frame[0] != FRAME_ECHO))
    {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(frame[1]) | (static_cast<std::uint32_t>(frame[2]) << 8) |
           (static_cast<std::uint32_t>(frame[3]) << 16) | (static_cast<std::uint32_t>(frame[4]) << 24);
}

SocketClientTransport::SocketClientTransport(std::unique_ptr<MessageSocket> socket) : m_socket(std::move(socket))
{
}

SocketClientTransport::~SocketClientTransport()
{
    Disconnect();
}

const PublicKey& SocketClientTransport::PrepareKey()
{
    if (!m_handshake)
    {
        m_handshake = std::make_unique<ClientHandshake>();
    }
    return m_handshake->GetPublicKey();
}

void SocketClientTransport::SetLinkSimulation(const LinkSimulation&)
{
    TG_WARN("the link simulation doesn't cover WebSocket connections");
}

bool SocketClientTransport::Connect(const std::string& host, std::uint16_t port,
                                    const std::optional<PublicKey>& expected)
{
    if (m_state != State::IDLE || !CryptoInit())
    {
        return false;
    }
    PrepareKey();
    m_expected = expected;
    const std::string url = host.find("://") != std::string::npos ? host : std::format("ws://{}:{}", host, port);
    if (!m_socket->Open(url))
    {
        return false;
    }
    m_received = m_reported = 0;
    m_startedAt = MonotonicSeconds();
    m_state = State::OPENING;
    return true;
}

void SocketClientTransport::Fail(std::vector<TransportEvent>& out, const std::string& why)
{
    TG_WARN("connection failed: {}", why);
    m_socket->Close();
    m_state = State::IDLE;
    out.push_back({TransportEvent::Type::DISCONNECTED, 0, {}, why});
}

bool SocketClientTransport::OnFrame(std::span<const std::uint8_t> frame, std::vector<TransportEvent>& out)
{
    if (const auto sentAt = CounterOf(frame))
    {
        m_roundTripMs = NowMs() - *sentAt;
        return true;
    }
    if (frame.empty() || frame[0] >= CHANNEL_COUNT)
    {
        Fail(out, "the server sent something unexpected");
        return false;
    }
    m_received += static_cast<std::uint32_t>(frame.size()); // as the server counts it: no FRAME_ messages
    const std::uint8_t channel = frame[0];
    const auto bytes = frame.subspan(1);
    if (m_state == State::KEY_EXCHANGE)
    {
        std::string why;
        PublicKey identity{};
        auto secure =
            channel == CHANNEL_RELIABLE ? m_handshake->Finish(bytes, m_expected, &identity, &why) : std::nullopt;
        if (!secure)
        {
            Fail(out, why.empty() ? std::string("the server's key exchange is malformed") : why);
            return false;
        }
        m_channel = std::move(*secure);
        m_serverIdentity = identity;
        m_handshake.reset();
        m_state = State::READY;
        out.push_back({TransportEvent::Type::CONNECTED, 0, {}, {}});
        return true;
    }
    auto opened = m_channel.Open(channel, bytes);
    if (!opened)
    {
        Fail(out, "a packet from the server failed its check");
        return false;
    }
    out.push_back({TransportEvent::Type::PACKET, 0, std::move(*opened), {}});
    return true;
}

void SocketClientTransport::Poll(std::vector<TransportEvent>& out, std::uint32_t)
{
    if (m_state == State::IDLE)
    {
        return;
    }
    const double now = MonotonicSeconds();
    const auto socket = m_socket->GetState(); // before taking messages: none can follow a close seen here
    if (m_state == State::OPENING && socket == MessageSocket::State::OPEN)
    {
        m_socket->Send(Frame(CHANNEL_RELIABLE, m_handshake->MakeHello()));
        m_state = State::KEY_EXCHANGE;
    }
    std::vector<std::uint8_t> frame;
    while (m_state != State::OPENING && m_socket->Take(frame))
    {
        if (!OnFrame(frame, out))
        {
            return;
        }
    }
    if (socket == MessageSocket::State::CLOSED)
    {
        const bool wasReady = m_state == State::READY;
        m_state = State::IDLE;
        out.push_back({TransportEvent::Type::DISCONNECTED, 0, {}, wasReady ? "" : "no answer from the server"});
        return;
    }
    if (m_state != State::READY)
    {
        if (now - m_startedAt > CONNECT_SECONDS)
        {
            Fail(out, "no answer from the server");
        }
        return;
    }
    if (m_received != m_reported && now - m_reportedAt >= REPORT_SECONDS)
    {
        m_socket->Send(CounterFrame(FRAME_RECEIVED, m_received));
        m_reported = m_received;
        m_reportedAt = now;
    }
    if (now - m_echoAt >= ECHO_SECONDS)
    {
        m_socket->Send(CounterFrame(FRAME_ECHO, NowMs()));
        m_echoAt = now;
    }
}

void SocketClientTransport::Send(std::span<const std::uint8_t> bytes, bool reliable)
{
    if (m_state != State::READY || (!reliable && m_socket->Unsent() > MAX_UNSENT_BYTES))
    {
        return;
    }
    const std::uint8_t channel = ChannelFor(bytes, reliable);
    m_socket->Send(Frame(channel, m_channel.Seal(channel, bytes)));
}

void SocketClientTransport::Disconnect()
{
    if (m_state != State::IDLE)
    {
        m_socket->Close();
        m_state = State::IDLE;
    }
}

} // namespace tg::net
