// Browser players' connections: net/SocketClient.h against online/WebServerTransport.h.
#include "core/FixedTimestep.h"
#include "net/Messages.h"
#include "net/SocketClient.h"
#include "online/Pkce.h"
#include "online/WebServerTransport.h"

#include <doctest/doctest.h>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

using namespace tg;
using namespace tg::net;
using tg::online::CheckWebUrl;
using tg::online::ForwardedAddress;
using tg::online::WebServerTransport;

namespace
{

// The browser's WebSocket, played by the desktop library.
class TestSocket : public MessageSocket
{
public:
    explicit TestSocket(ix::WebSocketHttpHeaders headers = {}, std::atomic<bool>* asleep = nullptr)
        : m_headers(std::move(headers)), m_asleep(asleep)
    {
    }
    ~TestSocket() override
    {
        m_ending = true;
        m_socket.stop();
    }
    bool Open(const std::string& url) override
    {
        ix::initNetSystem();
        m_socket.setUrl(url);
        m_socket.setExtraHeaders(m_headers);
        m_socket.disableAutomaticReconnection();
        m_socket.disablePerMessageDeflate();
        m_socket.setOnMessageCallback(
            [this](const ix::WebSocketMessagePtr& msg)
            {
                while (m_asleep != nullptr && *m_asleep && !m_ending)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5)); // reads nothing: the link fills up
                }
                const std::lock_guard lock(m_mutex);
                if (msg->type == ix::WebSocketMessageType::Open)
                {
                    m_state = State::OPEN;
                }
                else if (msg->type == ix::WebSocketMessageType::Message)
                {
                    m_arrived.emplace_back(msg->str.begin(), msg->str.end());
                }
                else if (msg->type == ix::WebSocketMessageType::Close || msg->type == ix::WebSocketMessageType::Error)
                {
                    m_state = State::CLOSED;
                }
            });
        m_socket.start();
        return true;
    }
    [[nodiscard]] State GetState() const override
    {
        const std::lock_guard lock(m_mutex);
        return m_state;
    }
    bool Take(std::vector<std::uint8_t>& out) override
    {
        const std::lock_guard lock(m_mutex);
        if (m_arrived.empty())
        {
            return false;
        }
        out = std::move(m_arrived.front());
        m_arrived.pop_front();
        return true;
    }
    void Send(std::span<const std::uint8_t> bytes) override
    {
        m_socket.sendBinary(std::string(bytes.begin(), bytes.end()));
    }
    [[nodiscard]] std::size_t Unsent() const override
    {
        return m_socket.bufferedAmount();
    }
    void Close() override
    {
        m_socket.close();
    }

private:
    ix::WebSocketHttpHeaders m_headers;
    std::atomic<bool>* m_asleep;
    std::atomic<bool> m_ending{false};
    mutable std::mutex m_mutex;
    State m_state = State::OPENING;
    std::deque<std::vector<std::uint8_t>> m_arrived;
    ix::WebSocket m_socket;
};

struct Rig
{
    ServerIdentity identity = MakeIdentity();
    std::uint32_t nextId = 100;
    std::unique_ptr<WebServerTransport> server;
    std::vector<TransportEvent> serverEvents, clientEvents;

    explicit Rig(const std::function<void(WebServerTransport::Config&)>& change = {})
    {
        REQUIRE(CryptoInit());
        WebServerTransport::Config config;
        config.identity = identity;
        config.newPeerId = [this]
        {
            return nextId++;
        };
        if (change)
        {
            change(config);
        }
        server = std::make_unique<WebServerTransport>(std::move(config));
        std::string why;
        REQUIRE_MESSAGE(server->Listen(&why), why);
        REQUIRE(server->Port() != 0);
    }
    bool Pump(ClientTransport* client, const std::function<bool()>& done, double seconds = 5.0)
    {
        const double end = MonotonicSeconds() + seconds;
        while (MonotonicSeconds() < end)
        {
            server->Poll(serverEvents);
            server->Flush();
            if (client != nullptr)
            {
                client->Poll(clientEvents);
            }
            if (done())
            {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }
    static std::size_t Count(const std::vector<TransportEvent>& events, TransportEvent::Type type)
    {
        return static_cast<std::size_t>(std::count_if(events.begin(), events.end(),
                                                      [&](const auto& e)
                                                      {
                                                          return e.type == type;
                                                      }));
    }
};

using Type = TransportEvent::Type;

std::unique_ptr<SocketClientTransport> Client(ix::WebSocketHttpHeaders headers = {},
                                              std::atomic<bool>* asleep = nullptr)
{
    return std::make_unique<SocketClientTransport>(std::make_unique<TestSocket>(std::move(headers), asleep));
}

} // namespace

TEST_CASE("A browser's connection: key exchange, messages both ways, round trip, leaving")
{
    Rig rig;
    auto client = Client();
    const PublicKey key = client->PrepareKey();
    REQUIRE(client->Connect("127.0.0.1", rig.server->Port(), rig.identity.publicKey));
    REQUIRE(rig.Pump(client.get(),
                     [&]
                     {
                         return client->Connected();
                     }));
    CHECK(client->GetServerIdentity() == rig.identity.publicKey);
    REQUIRE(rig.serverEvents.size() == 1);
    CHECK(rig.serverEvents[0].type == Type::CONNECTED);
    CHECK(rig.serverEvents[0].bytes == std::vector<std::uint8_t>(key.begin(), key.end())); // join tickets name it
    const std::uint32_t id = rig.serverEvents[0].peerId;
    CHECK(id == 100);
    CHECK(rig.server->Has(id));
    CHECK(!rig.server->Has(id + 1));
    CHECK(rig.server->AddressOf(id) == ForwardedAddress("127.0.0.1"));
    rig.serverEvents.clear();
    rig.clientEvents.clear();

    const std::vector<std::uint8_t> small{1, 2, 3};
    std::vector<std::uint8_t> big(1'500'000); // more than a socket takes at once
    for (std::size_t i = 0; i < big.size(); ++i)
    {
        big[i] = static_cast<std::uint8_t>(i * 31 >> 3);
    }
    client->Send(small, true);
    client->Send(small, false);
    rig.server->Send(id, big, true);
    rig.server->Send(id, small, false);
    REQUIRE(rig.Pump(client.get(),
                     [&]
                     {
                         return rig.serverEvents.size() == 2 && rig.clientEvents.size() == 2;
                     }));
    CHECK(rig.serverEvents[0].bytes == small);
    CHECK(rig.serverEvents[1].bytes == small);
    CHECK(rig.clientEvents[0].bytes == big);
    CHECK(rig.clientEvents[1].bytes == small);
    // What has arrived is reported, so nothing is waiting any more.
    CHECK(rig.Pump(client.get(),
                   [&]
                   {
                       rig.server->Send(id, small, false);
                       return rig.server->Stats().at(0).queuedBytes < 1000;
                   }));
    CHECK(client->RoundTripMs() < 100);
    // Still so after the echoes that time the trip, which aren't counted.
    const double later = MonotonicSeconds() + 1.5;
    rig.Pump(client.get(),
             [&]
             {
                 return MonotonicSeconds() > later;
             });
    rig.server->Send(id, small, false);
    CHECK(rig.Pump(client.get(),
                   [&]
                   {
                       return rig.server->Stats().at(0).queuedBytes == 0;
                   }));

    client->Disconnect();
    REQUIRE(rig.Pump(nullptr,
                     [&]
                     {
                         return Rig::Count(rig.serverEvents, Type::DISCONNECTED) == 1;
                     }));
    CHECK(!rig.server->Has(id));
}

TEST_CASE("A browser won't join a server that has another key")
{
    Rig rig;
    auto client = Client();
    REQUIRE(client->Connect("127.0.0.1", rig.server->Port(), MakeIdentity().publicKey));
    REQUIRE(rig.Pump(client.get(),
                     [&]
                     {
                         return !rig.clientEvents.empty();
                     }));
    CHECK(rig.clientEvents[0].type == Type::DISCONNECTED);
    CHECK(!client->Connected());
}

TEST_CASE("A slow browser misses snapshots, and nothing waits for it")
{
    Rig rig;
    std::atomic<bool> asleep{false};
    auto client = Client({}, &asleep);
    REQUIRE(client->Connect("127.0.0.1", rig.server->Port()));
    REQUIRE(rig.Pump(client.get(),
                     [&]
                     {
                         return client->Connected();
                     }));
    const std::uint32_t id = rig.serverEvents.at(0).peerId;
    rig.clientEvents.clear();
    asleep = true;
    const std::vector<std::uint8_t> snapshot(10'000, 7);
    double longest = 0.0;
    std::size_t waiting = 0;
    const double start = MonotonicSeconds();
    REQUIRE(rig.Pump(nullptr,
                     [&]
                     {
                         const double before = MonotonicSeconds();
                         rig.server->Send(id, snapshot, false);
                         longest = std::max(longest, MonotonicSeconds() - before);
                         if (before - start < 1.0)
                         {
                             waiting = rig.server->Stats().at(0).queuedBytes;
                         }
                         return before - start > 2.0;
                     }));
    CHECK(rig.server->Stats().at(0).queuedBytes == waiting); // no more after a while
    CHECK(longest < 0.2);
    CHECK(rig.server->Has(id));
    CHECK(rig.server->Stats().at(0).queuedBytes > 0);
    CHECK(rig.server->Stats().at(0).queuedBytes < MAX_CLIENT_QUEUED_BYTES);
    // Awake again, it catches up and gets new ones.
    asleep = false;
    REQUIRE(rig.Pump(client.get(),
                     [&]
                     {
                         return rig.server->Stats().at(0).queuedBytes == 0;
                     }));
    rig.clientEvents.clear();
    CHECK(rig.Pump(client.get(),
                   [&]
                   {
                       rig.server->Send(id, snapshot, false);
                       return rig.clientEvents.size() > 5;
                   }));
    // One that must not be lost is sent all the same, and too many of them end the connection.
    asleep = true;
    REQUIRE(rig.Pump(nullptr,
                     [&]
                     {
                         rig.server->Send(id, std::vector<std::uint8_t>(500'000, 1), true);
                         return !rig.server->Has(id);
                     }));
    rig.server->Poll(rig.serverEvents);
    CHECK(Rig::Count(rig.serverEvents, Type::DISCONNECTED) == 1);
    asleep = false;
}

TEST_CASE("Who may connect as a browser: pages, addresses, key exchanges in time")
{
    Rig rig(
        [](WebServerTransport::Config& c)
        {
            c.origin = "https://game.example";
            c.maxPerAddress = 2;
            c.handshakeSeconds = 0.3;
        });
    const auto joins = [&](ix::WebSocketHttpHeaders headers, std::unique_ptr<SocketClientTransport>& client)
    {
        rig.clientEvents.clear();
        client = Client(std::move(headers));
        REQUIRE(client->Connect("127.0.0.1", rig.server->Port()));
        REQUIRE(rig.Pump(client.get(),
                         [&]
                         {
                             return !rig.clientEvents.empty();
                         }));
        return rig.clientEvents[0].type == Type::CONNECTED;
    };
    std::unique_ptr<SocketClientTransport> a, b, c, d, e;
    CHECK(joins({{"Origin", "https://game.example"}, {"X-Forwarded-For", "203.0.113.7"}}, a));
    CHECK(!joins({{"Origin", "https://elsewhere.example"}, {"X-Forwarded-For", "203.0.113.8"}}, b));
    // The last address is the one our own proxy saw; the player could have written the others.
    CHECK(joins({{"Origin", "http://localhost:8080"}, {"X-Forwarded-For", "9.9.9.9, 203.0.113.7"}}, b));
    CHECK(!joins({{"X-Forwarded-For", "203.0.113.7"}}, c)); // the third from there
    CHECK(joins({{"X-Forwarded-For", "203.0.113.9"}}, c));
    CHECK(!joins({{"X-Forwarded-For", "nonsense"}}, d));
    const std::uint32_t id = rig.serverEvents.at(0).peerId;
    CHECK(rig.server->AddressOf(id) == ForwardedAddress("203.0.113.7"));
    // Leaving makes room.
    a->Disconnect();
    REQUIRE(rig.Pump(nullptr,
                     [&]
                     {
                         return !rig.server->Has(id);
                     }));
    CHECK(joins({{"X-Forwarded-For", "203.0.113.7"}}, a));

    // Silence, and rubbish.
    for (const bool rubbish : {false, true})
    {
        TestSocket raw;
        raw.Open("ws://127.0.0.1:" + std::to_string(rig.server->Port()));
        REQUIRE(rig.Pump(nullptr,
                         [&]
                         {
                             return raw.GetState() == MessageSocket::State::OPEN;
                         }));
        if (rubbish)
        {
            raw.Send(std::vector<std::uint8_t>(60, 9));
        }
        CHECK(rig.Pump(nullptr,
                       [&]
                       {
                           return raw.GetState() == MessageSocket::State::CLOSED;
                       }));
    }
}

TEST_CASE("The server ends a browser's connection after its last message")
{
    Rig rig;
    auto client = Client();
    REQUIRE(client->Connect("127.0.0.1", rig.server->Port()));
    REQUIRE(rig.Pump(client.get(),
                     [&]
                     {
                         return client->Connected();
                     }));
    const std::uint32_t id = rig.serverEvents.at(0).peerId;
    rig.clientEvents.clear();
    rig.server->Send(id, std::vector<std::uint8_t>{42}, true);
    rig.server->DisconnectLater(id);
    REQUIRE(rig.Pump(client.get(),
                     [&]
                     {
                         return rig.clientEvents.size() == 2 && !rig.server->Has(id);
                     }));
    CHECK(rig.clientEvents[0].bytes == std::vector<std::uint8_t>{42});
    CHECK(rig.clientEvents[1].type == Type::DISCONNECTED);
}

TEST_CASE("Addresses: what a server may tell browsers, and who the proxy says is there")
{
    std::string why;
    CHECK(CheckWebUrl("wss://game.example/play/socket", &why));
    CHECK(CheckWebUrl("wss://game.example:8443/play/socket", &why));
    CHECK(CheckWebUrl("ws://localhost:27651", &why));
    CHECK(CheckWebUrl("ws://127.0.0.1:27651/x", &why));
    for (const char* bad : {"", "https://game.example/", "ws://game.example/", "wss://", "wss:///x",
                            "wss://a@game.example/", "wss://game.example/a b", "ws://localhost.example/"})
    {
        CAPTURE(bad);
        why.clear();
        CHECK(!CheckWebUrl(bad, &why));
        CHECK(!why.empty());
    }
    CHECK(online::ServiceHost("wss://game.example:8443/play/socket") == "game.example");
    CHECK(online::ServiceHost("wss://game.example/play/socket") == "game.example");

    CHECK(ForwardedAddress("1.2.3.4") != 0);
    CHECK(ForwardedAddress("8.8.8.8,1.2.3.4") == ForwardedAddress(" 1.2.3.4 "));
    CHECK(ForwardedAddress("") == 0);
    CHECK(ForwardedAddress("1.2.3.4.5") == 0);
    // One network's addresses count as one, and none looks like an IPv4 one.
    CHECK(ForwardedAddress("2001:db8:1:2::1") == ForwardedAddress("2001:db8:1:2:ffff::9"));
    CHECK(ForwardedAddress("2001:db8:1:2::1") != ForwardedAddress("2001:db8:1:3::1"));
    CHECK((ForwardedAddress("2001:db8:1:2::1") & 0xF0u) == 0xF0u);
}
