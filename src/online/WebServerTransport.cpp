#include "online/WebServerTransport.h"

#include "core/FixedTimestep.h"
#include "core/Log.h"
#include "net/Messages.h"
#include "net/SocketClient.h"
#include "online/Pkce.h"

#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocketServer.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>

namespace tg::online
{

namespace
{

// A client is behind when a message has been on its way this much longer than
// its best round trip. Its reports come every 50 ms, and a lost TCP packet
// alone costs a round trip more.
constexpr double BEHIND_SECONDS = 0.25;
constexpr double PING_SECONDS = 1.0;
constexpr double SILENT_SECONDS = 20.0; // no answer to a ping: the connection is dead
// Key exchanges one address may start: a burst, then so many a second (as in net/Transport.cpp).
constexpr double HANDSHAKES_PER_SECOND = 2.0;

bool OnThisComputer(const std::string& origin)
{
    const std::string host = ServiceHost(origin);
    return host == "localhost" || host == "127.0.0.1" || host == "::1";
}

} // namespace

bool CheckWebUrl(std::string_view url, std::string* error)
{
    const std::string text(url);
    const bool secure = text.starts_with("wss://");
    if (!secure && !text.starts_with("ws://"))
    {
        *error = "it must start with wss://";
        return false;
    }
    if (text.size() > 200 || ServiceHost(text).empty() ||
        !std::all_of(text.begin(), text.end(),
                     [](char c)
                     {
                         return c > ' ' && c < 127 && c != '"' && c != '\\' && c != '@' && c != '?' && c != '#';
                     }))
    {
        *error = "it isn't a WebSocket address";
        return false;
    }
    if (!secure && !OnThisComputer(text))
    {
        *error = "browsers only take wss:// from other computers";
        return false;
    }
    return true;
}

std::uint32_t ForwardedAddress(std::string_view header)
{
    std::string text(header.substr(header.rfind(',') + 1)); // npos + 1 is 0: all of it
    std::erase(text, ' ');
    in_addr v4{};
    if (ix::inet_pton(AF_INET, text.c_str(), &v4) == 1)
    {
        return v4.s_addr;
    }
    in6_addr v6{};
    if (ix::inet_pton(AF_INET6, text.c_str(), &v6) != 1)
    {
        return 0;
    }
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&v6);
    std::uint32_t hash = 2166136261u; // FNV-1a over the network half: one household has all of the rest
    for (int i = 0; i < 8; ++i)
    {
        hash = (hash ^ bytes[i]) * 16777619u;
    }
    // Network byte order, so the first byte in memory is the 240-255 one.
    std::uint8_t out[4] = {static_cast<std::uint8_t>(0xF0u | (hash >> 28)), static_cast<std::uint8_t>(hash >> 16),
                           static_cast<std::uint8_t>(hash >> 8), static_cast<std::uint8_t>(hash)};
    std::uint32_t number = 0;
    std::copy(std::begin(out), std::end(out), reinterpret_cast<std::uint8_t*>(&number));
    return number;
}

struct WebServerTransport::Connection
{
    std::weak_ptr<ix::WebSocket> socket;
    std::uint32_t address = 0;
    std::uint32_t peerId = 0;             // Poll()'s thread; 0: no key exchange yet
    std::atomic<std::uint32_t> reported{0}; // what the client says has arrived
    std::atomic<std::uint32_t> pingMs{0}, jitterMs{0}, bestPingMs{0};
    std::atomic<double> heardAt{0.0};
    std::size_t waiting = 0; // Shared::mutex: bytes in `arrived`
    bool counted = false;    // Shared::mutex: in `perAddress`

    void Close(const char* why) const
    {
        if (const auto s = socket.lock())
        {
            s->close(ix::WebSocketCloseConstants::kNormalClosureCode, why);
        }
    }
    void Send(std::span<const std::uint8_t> frame) const
    {
        if (const auto s = socket.lock())
        {
            s->sendBinary(ix::IXWebSocketSendData(reinterpret_cast<const char*>(frame.data()), frame.size()));
        }
    }
};

// What the connections' threads and Poll() both use.
struct WebServerTransport::Shared
{
    struct Arrival
    {
        enum class Kind
        {
            OPENED,
            MESSAGE,
            CLOSED
        };
        std::shared_ptr<Connection> from;
        Kind kind = Kind::MESSAGE;
        std::vector<std::uint8_t> bytes;
    };

    std::mutex mutex;
    std::vector<Arrival> arrived;
    std::map<std::uint32_t, std::size_t> perAddress;
    std::size_t maxPerAddress = 0;
    std::string origin;
    std::unique_ptr<ix::WebSocketServer> server;

    // On the connection's own thread.
    void OnMessage(const std::shared_ptr<Connection>& c, const ix::WebSocketMessagePtr& msg)
    {
        switch (msg->type)
        {
        case ix::WebSocketMessageType::Open:
            OnOpen(c, msg->openInfo);
            break;
        case ix::WebSocketMessageType::Message:
            OnBytes(c, msg->str, msg->binary);
            break;
        case ix::WebSocketMessageType::Pong:
            OnPong(*c, msg->str);
            break;
        case ix::WebSocketMessageType::Close:
        case ix::WebSocketMessageType::Error:
        {
            const std::lock_guard lock(mutex);
            if (c->counted)
            {
                c->counted = false;
                if (--perAddress[c->address] == 0)
                {
                    perAddress.erase(c->address);
                }
                arrived.push_back({c, Arrival::Kind::CLOSED, {}});
            }
            break;
        }
        default:
            break;
        }
    }

    void OnOpen(const std::shared_ptr<Connection>& c, const ix::WebSocketOpenInfo& info)
    {
        const auto s = c->socket.lock();
        if (!s)
        {
            return;
        }
        s->setBlockingSend(false); // a slow client must never hold up the game
        const auto header = [&](const char* name)
        {
            const auto it = info.headers.find(name);
            return it == info.headers.end() ? std::string() : it->second;
        };
        // Browsers always say which page is asking: other sites may not use their visitors' connections.
        if (const std::string from = header("Origin"); !from.empty() && from != origin && !OnThisComputer(from))
        {
            c->Close("not from this page");
            return;
        }
        // Only programs on this computer reach us, so whoever filled this in is our own proxy.
        const std::string forwarded = header("X-Forwarded-For");
        c->address = ForwardedAddress(forwarded.empty() ? std::string("127.0.0.1") : forwarded);
        c->heardAt = MonotonicSeconds();
        const std::lock_guard lock(mutex);
        std::size_t& count = perAddress[c->address];
        if (c->address == 0 || count >= maxPerAddress)
        {
            if (count == 0)
            {
                perAddress.erase(c->address);
            }
            c->Close("too many connections");
            return;
        }
        ++count;
        c->counted = true;
        arrived.push_back({c, Arrival::Kind::OPENED, {}});
    }

    void OnBytes(const std::shared_ptr<Connection>& c, const std::string& text, bool binary)
    {
        const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
        if (!binary || bytes.empty())
        {
            c->Close("unexpected message");
            return;
        }
        if (const auto value = net::CounterOf(bytes))
        {
            if (bytes[0] == net::FRAME_RECEIVED)
            {
                c->reported = *value;
            }
            else if (const auto s = c->socket.lock(); s && s->bufferedAmount() < 1024)
            {
                c->Send(bytes); // at once: it is there to time the trip
            }
            return;
        }
        const std::lock_guard lock(mutex);
        if (!c->counted)
        {
            return; // turned away already
        }
        c->waiting += bytes.size();
        if (c->waiting > net::MAX_CLIENT_WAITING_BYTES)
        {
            c->Close("too much at once");
            return;
        }
        arrived.push_back({c, Arrival::Kind::MESSAGE, {bytes.begin(), bytes.end()}});
    }

    static void OnPong(Connection& c, const std::string& payload)
    {
        const auto sentAt = net::CounterOf({reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()});
        if (!sentAt)
        {
            return;
        }
        const double now = MonotonicSeconds();
        const std::uint32_t trip =
            static_cast<std::uint32_t>(static_cast<std::uint64_t>(now * 1000.0)) - *sentAt;
        if (trip > 60'000)
        {
            return; // not one of ours
        }
        const std::uint32_t before = c.pingMs;
        const bool first = c.bestPingMs == 0;
        const std::uint32_t off = first ? 0 : before > trip ? before - trip : trip - before;
        c.jitterMs = (c.jitterMs * 3 + off) / 4;
        c.pingMs = first ? trip : (before * 7 + trip) / 8;
        c.bestPingMs = first ? std::max(trip, 1u) : std::min<std::uint32_t>(c.bestPingMs, std::max(trip, 1u));
        c.heardAt = now;
    }
};

WebServerTransport::WebServerTransport(Config config)
    : m_config(std::move(config)), m_shared(std::make_shared<Shared>())
{
    m_shared->maxPerAddress = m_config.maxPerAddress;
    m_shared->origin = m_config.origin;
}

WebServerTransport::~WebServerTransport()
{
    Shutdown();
}

bool WebServerTransport::Listen(std::string* error)
{
    if (!net::CryptoInit() || !ix::initNetSystem())
    {
        *error = "no secure random numbers or sockets here";
        return false;
    }
    auto server = std::make_unique<ix::WebSocketServer>(m_config.port, "127.0.0.1", 64, m_config.maxConnections);
    server->disablePerMessageDeflate();
    server->setMaxMessageSize(net::MAX_CLIENT_PACKET_BYTES + net::SEAL_OVERHEAD + 1);
    server->setLogCallback(
        [](ix::LogLevel, const std::string& message)
        {
            TG_DEBUG("web players: {}", message);
        });
    Shared* shared = m_shared.get(); // outlives the server: Shutdown() waits for its threads
    server->setOnConnectionCallback(
        [shared](std::weak_ptr<ix::WebSocket> socket, std::shared_ptr<ix::ConnectionState>)
        {
            const auto connection = std::make_shared<Connection>();
            connection->socket = socket;
            if (const auto s = socket.lock())
            {
                s->setOnMessageCallback(
                    [shared, connection](const ix::WebSocketMessagePtr& msg)
                    {
                        shared->OnMessage(connection, msg);
                    });
            }
        });
    if (const auto [listening, why] = server->listen(); !listening)
    {
        *error = why;
        return false;
    }
    server->start();
    m_shared->server = std::move(server);
    return true;
}

std::uint16_t WebServerTransport::Port() const
{
    return m_shared->server ? static_cast<std::uint16_t>(m_shared->server->getPort()) : std::uint16_t{0};
}

bool WebServerTransport::MayHandshake(std::uint32_t address, double now)
{
    const double burst = std::max(8.0, 2.0 * static_cast<double>(m_config.maxPerAddress));
    std::erase_if(m_handshakes,
                  [&](const auto& entry)
                  {
                      return now - entry.second.at > burst / HANDSHAKES_PER_SECOND; // whole again
                  });
    const auto [it, isNew] = m_handshakes.try_emplace(address, Allowance{burst, now});
    Allowance& a = it->second;
    a.left = std::min(burst, a.left + (now - a.at) * HANDSHAKES_PER_SECOND);
    a.at = now;
    if (a.left < 1.0)
    {
        return false;
    }
    a.left -= 1.0;
    return true;
}

void WebServerTransport::Drop(std::uint32_t peerId, const char* why, std::vector<net::TransportEvent>& out)
{
    const auto it = m_peers.find(peerId);
    if (it == m_peers.end())
    {
        return;
    }
    TG_WARN("dropping connection {}: {}", peerId, why);
    it->second.connection->Close(why);
    it->second.connection->peerId = 0;
    m_peers.erase(it);
    out.push_back({net::TransportEvent::Type::DISCONNECTED, peerId, {}, why});
}

void WebServerTransport::OnArrived(const std::shared_ptr<Connection>& connection, std::vector<std::uint8_t> frame,
                                   std::vector<net::TransportEvent>& out)
{
    const std::uint8_t channel = frame[0];
    const auto bytes = std::span<const std::uint8_t>(frame).subspan(1);
    if (connection->peerId != 0)
    {
        const auto it = m_peers.find(connection->peerId);
        if (it == m_peers.end())
        {
            return;
        }
        auto opened = channel < net::CHANNEL_COUNT ? it->second.channel.Open(channel, bytes) : std::nullopt;
        if (!opened)
        {
            Drop(connection->peerId, "a packet failed its check", out);
            return;
        }
        out.push_back({net::TransportEvent::Type::PACKET, connection->peerId, std::move(*opened), {}});
        return;
    }
    if (m_newcomers.erase(connection) == 0)
    {
        return; // dropped already: this was on its way
    }
    std::string why;
    auto accepted = channel == net::CHANNEL_RELIABLE && MayHandshake(connection->address, MonotonicSeconds())
                        ? net::AcceptClient(m_config.identity, bytes, &why)
                        : std::nullopt;
    if (!accepted)
    {
        connection->Close("bad key exchange");
        return;
    }
    const std::uint32_t id = m_config.newPeerId();
    Peer& peer = m_peers[id];
    peer.connection = connection;
    peer.channel = std::move(accepted->channel);
    connection->peerId = id;
    std::vector<std::uint8_t> reply{net::CHANNEL_RELIABLE};
    reply.insert(reply.end(), accepted->reply.begin(), accepted->reply.end());
    peer.sent += reply.size();
    peer.way.emplace_back(peer.sent, MonotonicSeconds());
    connection->Send(reply);
    // The client's exchange key goes with it: join tickets name it.
    out.push_back({net::TransportEvent::Type::CONNECTED, id, {bytes.begin() + 4, bytes.begin() + 4 + 32}, {}});
}

void WebServerTransport::Poll(std::vector<net::TransportEvent>& out, std::uint32_t)
{
    for (net::TransportEvent& late : std::exchange(m_late, {}))
    {
        out.push_back(std::move(late));
    }
    std::vector<Shared::Arrival> arrived;
    {
        const std::lock_guard lock(m_shared->mutex);
        arrived.swap(m_shared->arrived);
        for (const Shared::Arrival& a : arrived)
        {
            a.from->waiting = 0;
        }
    }
    const double now = MonotonicSeconds();
    for (Shared::Arrival& a : arrived)
    {
        switch (a.kind)
        {
        case Shared::Arrival::Kind::OPENED:
            m_newcomers.emplace(a.from, now);
            break;
        case Shared::Arrival::Kind::MESSAGE:
            OnArrived(a.from, std::move(a.bytes), out);
            break;
        case Shared::Arrival::Kind::CLOSED:
            m_newcomers.erase(a.from);
            if (a.from->peerId != 0 && m_peers.erase(a.from->peerId) != 0)
            {
                out.push_back({net::TransportEvent::Type::DISCONNECTED, a.from->peerId, {}, {}});
            }
            break;
        }
    }
    std::erase_if(m_newcomers,
                  [&](const auto& entry)
                  {
                      const bool late = now - entry.second > m_config.handshakeSeconds;
                      if (late)
                      {
                          entry.first->Close("no key exchange in time");
                      }
                      return late;
                  });
    std::vector<std::pair<std::uint32_t, const char*>> gone;
    for (const auto& [id, peer] : m_peers)
    {
        if (peer.closeAt > 0.0 && now >= peer.closeAt)
        {
            gone.emplace_back(id, "told to close, and didn't");
        }
        else if (now - peer.connection->heardAt > SILENT_SECONDS)
        {
            gone.emplace_back(id, "it stopped answering");
        }
    }
    for (const auto& [id, why] : gone)
    {
        Drop(id, why, out);
    }
}

void WebServerTransport::TakeReport(Peer& peer)
{
    // The report is the low half of a count that never passes what was sent.
    const std::uint32_t missing = static_cast<std::uint32_t>(peer.sent) - peer.connection->reported;
    if (missing > peer.sent - peer.received)
    {
        return; // nothing new, or more than we sent
    }
    peer.received = peer.sent - missing;
    while (!peer.way.empty() && peer.way.front().first <= peer.received)
    {
        peer.way.pop_front();
    }
}

void WebServerTransport::Send(std::uint32_t peerId, std::span<const std::uint8_t> bytes, bool reliable)
{
    const auto it = m_peers.find(peerId);
    if (it == m_peers.end() || it->second.closeAt > 0.0)
    {
        return;
    }
    Peer& peer = it->second;
    TakeReport(peer);
    const double now = MonotonicSeconds();
    if (!reliable && !peer.way.empty() &&
        now - peer.way.front().second > BEHIND_SECONDS + peer.connection->bestPingMs / 1000.0)
    {
        return;
    }
    const std::uint8_t channel = net::ChannelFor(bytes, reliable);
    const auto sealed = peer.channel.Seal(channel, bytes);
    std::vector<std::uint8_t> frame;
    frame.reserve(sealed.size() + 1);
    frame.push_back(channel);
    frame.insert(frame.end(), sealed.begin(), sealed.end());
    peer.sent += frame.size();
    peer.way.emplace_back(peer.sent, now);
    peer.connection->Send(frame);
    if (peer.sent - peer.received > net::MAX_CLIENT_QUEUED_BYTES)
    {
        Drop(peerId, "it isn't taking what it is sent", m_late);
    }
}

std::vector<net::PeerStats> WebServerTransport::Stats() const
{
    std::vector<net::PeerStats> out;
    out.reserve(m_peers.size());
    for (const auto& [id, peer] : m_peers)
    {
        out.push_back({id, peer.connection->pingMs, peer.connection->jitterMs,
                       static_cast<std::size_t>(peer.sent - peer.received)});
    }
    return out;
}

std::uint32_t WebServerTransport::AddressOf(std::uint32_t peerId) const
{
    const auto it = m_peers.find(peerId);
    return it == m_peers.end() ? 0 : it->second.connection->address;
}

void WebServerTransport::DisconnectLater(std::uint32_t peerId)
{
    const auto it = m_peers.find(peerId);
    if (it == m_peers.end() || it->second.closeAt > 0.0)
    {
        return;
    }
    it->second.closeAt = MonotonicSeconds() + m_config.closeSeconds;
    it->second.connection->Close("bye"); // goes out after what was sent before
}

void WebServerTransport::Flush()
{
    const double now = MonotonicSeconds();
    for (auto& [id, peer] : m_peers)
    {
        TakeReport(peer);
        if (now >= peer.pingAt && peer.closeAt == 0.0)
        {
            peer.pingAt = now + PING_SECONDS;
            if (const auto s = peer.connection->socket.lock())
            {
                const auto frame = net::CounterFrame(
                    net::FRAME_ECHO, static_cast<std::uint32_t>(static_cast<std::uint64_t>(now * 1000.0)));
                s->ping(std::string(frame.begin(), frame.end()));
            }
        }
    }
}

void WebServerTransport::Shutdown()
{
    if (m_shared->server)
    {
        m_shared->server->stop(); // ends the connections and waits for their threads
        m_shared->server.reset();
    }
    m_newcomers.clear();
    m_peers.clear();
}

} // namespace tg::online
