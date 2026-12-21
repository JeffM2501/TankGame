#include "core/BinaryStream.h"
#include "net/Messages.h"
#include "net/Net.h"

#include <doctest/doctest.h>

#include <enet/enet.h>

using namespace tg::net;

TEST_CASE("Hello and Welcome round-trip")
{
    const auto helloBytes = encode(Hello{kProtocolVersion, "Commander"});
    CHECK(peekType(helloBytes) == MessageType::Hello);
    const auto hello = decodeHello(helloBytes);
    REQUIRE(hello);
    CHECK(hello->protocolVersion == kProtocolVersion);
    CHECK(hello->playerName == "Commander");
    CHECK_FALSE(decodeWelcome(helloBytes));

    const auto welcomeBytes = encode(Welcome{42, 60});
    const auto welcome = decodeWelcome(welcomeBytes);
    REQUIRE(welcome);
    CHECK(welcome->clientId == 42);
    CHECK(welcome->tickRate == 60);
}

TEST_CASE("Malformed messages are rejected")
{
    auto bytes = encode(Hello{kProtocolVersion, "x"});
    SUBCASE("truncated")
    {
        bytes.pop_back();
        CHECK_FALSE(decodeHello(bytes));
    }
    SUBCASE("trailing bytes")
    {
        bytes.push_back(0);
        CHECK_FALSE(decodeHello(bytes));
    }
    SUBCASE("name too long")
    {
        CHECK_FALSE(decodeHello(encode(Hello{kProtocolVersion, std::string(kMaxPlayerNameLength + 1, 'a')})));
    }
    SUBCASE("empty packet")
    {
        CHECK_FALSE(peekType({}));
        CHECK_FALSE(decodeHello({}));
    }
}

TEST_CASE("ENet handshake over loopback")
{
    EnetLibrary lib;
    REQUIRE(lib.ok());

    ENetAddress serverAddr{};
    serverAddr.host = ENET_HOST_ANY;
    serverAddr.port = 0; // let the OS pick
    ENetHost* server = enet_host_create(&serverAddr, 4, kChannelCount, 0, 0);
    REQUIRE(server);
    ENetHost* client = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
    REQUIRE(client);

    ENetAddress connectAddr{};
    enet_address_set_host(&connectAddr, "127.0.0.1");
    connectAddr.port = server->address.port;
    REQUIRE(connectAddr.port != 0);
    ENetPeer* toServer = enet_host_connect(client, &connectAddr, kChannelCount, 0);
    REQUIRE(toServer);

    bool helloReceived = false;
    for (int i = 0; i < 200 && !helloReceived; ++i) {
        ENetEvent ev;
        while (enet_host_service(client, &ev, 0) > 0) {
            if (ev.type == ENET_EVENT_TYPE_CONNECT) {
                const auto bytes = encode(Hello{kProtocolVersion, "loopback"});
                enet_peer_send(toServer, kChannelReliable,
                               enet_packet_create(bytes.data(), bytes.size(), ENET_PACKET_FLAG_RELIABLE));
            }
        }
        while (enet_host_service(server, &ev, 5) > 0) {
            if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                const auto hello = decodeHello({ev.packet->data, ev.packet->dataLength});
                helloReceived = hello && hello->playerName == "loopback";
                enet_packet_destroy(ev.packet);
            }
        }
    }
    CHECK(helloReceived);

    enet_host_destroy(client);
    enet_host_destroy(server);
}
