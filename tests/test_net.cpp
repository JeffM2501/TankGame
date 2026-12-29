#include "core/BinaryStream.h"
#include "core/Hash.h"
#include "net/Messages.h"
#include "net/Net.h"
#include "net/Transport.h"

#include <doctest/doctest.h>

#include <enet/enet.h>

#include <string>
#include <vector>

using namespace tg::net;

TEST_CASE("Hello and Welcome round-trip")
{
    Hello h{PROTOCOL_VERSION, "Commander", {"heavy", "chaingun", "rockets", {"scavenger", "ammorack"}, "turbo"}};
    const auto helloBytes = Encode(h);
    CHECK(PeekType(helloBytes) == MessageType::HELLO);
    const auto hello = DecodeHello(helloBytes);
    REQUIRE(hello);
    CHECK(hello->protocolVersion == PROTOCOL_VERSION);
    CHECK(hello->playerName == "Commander");
    CHECK(hello->loadout == h.loadout);
    CHECK_FALSE(DecodeWelcome(helloBytes));

    Welcome w;
    w.clientId = 42;
    w.tickRate = 60;
    w.snapshotInterval = 2;
    w.mapName = "proving_ground";
    w.contentHash = tg::HashBytes(std::vector<std::uint8_t>{1, 2, 3});
    w.weapons = {{"cannon", "damage", 60.0f}, {"mortar", "gravity", 0.5f}};
    w.manifest = {{ManifestEntry::Kind::MAP, "proving_ground", 3477, tg::HashBytes(std::vector<std::uint8_t>{4})},
                  {ManifestEntry::Kind::MODEL, "props/crate", 11404, tg::HashBytes(std::vector<std::uint8_t>{5})}};
    const auto welcome = DecodeWelcome(Encode(w));
    REQUIRE(welcome);
    CHECK(welcome->clientId == 42);
    CHECK(welcome->tickRate == 60);
    CHECK(welcome->snapshotInterval == 2);
    CHECK(welcome->mapName == "proving_ground");
    CHECK(welcome->contentHash == w.contentHash);
    CHECK(welcome->manifest == w.manifest);
    CHECK(welcome->teams == 2);
    CHECK(welcome->weapons == w.weapons);

    const auto reject = DecodeReject(Encode(Reject{"room is full"}));
    REQUIRE(reject);
    CHECK(reject->reason == "room is full");
}

TEST_CASE("Loadout messages round-trip")
{
    LoadoutRequest req{{"light", "shotgun", "designator", {"motors"}, ""}};
    const auto decoded = DecodeLoadoutRequest(Encode(req));
    REQUIRE(decoded);
    CHECK(decoded->loadout == req.loadout);

    const auto result = DecodeLoadoutResult(Encode(LoadoutResult{LoadoutResult::Status::REFUSED, "nope"}));
    REQUIRE(result);
    CHECK(result->status == LoadoutResult::Status::REFUSED);
    CHECK(result->reason == "nope");

    WireLoadout tooMany{"heavy", "chaingun", "", std::vector<std::string>(MAX_PASSIVES + 1, "armor"), ""};
    CHECK_FALSE(DecodeLoadoutRequest(Encode(LoadoutRequest{tooMany})));
}

TEST_CASE("Input messages round-trip")
{
    InputMessage msg;
    msg.ackSnapshotTick = 1000;
    msg.viewTick = 994;
    msg.firstSeq = 55;
    for (int i = 0; i < 4; ++i)
    {
        msg.frames.push_back({static_cast<std::int8_t>(127 - i), static_cast<std::int8_t>(-i), 0.5f * i, -0.1f,
                              static_cast<std::uint8_t>(i & 3)});
    }
    const auto decoded = DecodeInput(Encode(msg));
    REQUIRE(decoded);
    CHECK(decoded->ackSnapshotTick == 1000);
    CHECK(decoded->viewTick == 994);
    CHECK(decoded->firstSeq == 55);
    CHECK(decoded->frames == msg.frames);

    msg.frames.resize(MAX_INPUT_FRAMES_PER_MESSAGE + 1);
    CHECK_FALSE(DecodeInput(Encode(msg)));
}

TEST_CASE("Radar updates round-trip")
{
    RadarUpdate r;
    r.tick = 123456;
    r.jammed = true;
    r.contacts = {{7, -400, 32000, 255, 5}, {300000, 0, -1, 0, 64}};
    const auto bytes = Encode(r);
    CHECK(PeekType(bytes) == MessageType::RADAR_UPDATE);
    const auto back = DecodeRadarUpdate(bytes);
    REQUIRE(back);
    CHECK(back->tick == r.tick);
    CHECK(back->jammed);
    CHECK(back->contacts == r.contacts);
    CHECK_FALSE(DecodeRadarUpdate(std::span(bytes).first(bytes.size() - 1)));
    CHECK_FALSE(DecodeInput(bytes)); // wrong type
}

TEST_CASE("Malformed messages are rejected")
{
    auto bytes = Encode(Hello{PROTOCOL_VERSION, "x", {"medium", "blaster", "", {}, ""}, "Main"});
    SUBCASE("truncated")
    {
        bytes.pop_back();
        CHECK_FALSE(DecodeHello(bytes));
    }
    SUBCASE("without a room (older clients): still read, so they hear the protocol is wrong")
    {
        bytes.resize(bytes.size() - 5 - 2); // the room's length and its 4 bytes, and the (empty) ticket's length
        const auto hello = DecodeHello(bytes);
        REQUIRE(hello);
        CHECK(hello->room.empty());
    }
    SUBCASE("a ticket: kept as sent, and limited")
    {
        Hello withTicket{
            PROTOCOL_VERSION, "x", {"medium", "blaster", "", {}, ""}, "Main", std::vector<std::uint8_t>(300, 7)};
        auto ticketed = Encode(withTicket);
        const auto back = DecodeHello(ticketed);
        REQUIRE(back);
        CHECK(back->ticket == withTicket.ticket);
        ticketed.pop_back();
        CHECK_FALSE(DecodeHello(ticketed));
        // A length past the limit is refused even with the bytes there.
        auto huge = Encode(Hello{PROTOCOL_VERSION, "x", {"medium", "blaster", "", {}, ""}, "Main"});
        huge.resize(huge.size() - 2);
        huge.push_back(0x01);
        huge.push_back(0x02); // 513
        huge.resize(huge.size() + 513, 0);
        CHECK_FALSE(DecodeHello(huge));
    }
    SUBCASE("trailing bytes")
    {
        bytes.push_back(0);
        CHECK_FALSE(DecodeHello(bytes));
    }
    SUBCASE("name too long")
    {
        CHECK_FALSE(DecodeHello(Encode(
            Hello{PROTOCOL_VERSION, std::string(MAX_PLAYER_NAME_LENGTH + 1, 'a'), {"medium", "blaster", "", {}, ""}})));
    }
    SUBCASE("empty packet")
    {
        CHECK_FALSE(PeekType({}));
        CHECK_FALSE(DecodeHello({}));
    }
}

TEST_CASE("ENet handshake over loopback")
{
    EnetLibrary lib;
    REQUIRE(lib.Ok());

    ENetAddress serverAddr{};
    serverAddr.host = ENET_HOST_ANY;
    serverAddr.port = 0; // let the OS pick
    ENetHost* server = enet_host_create(&serverAddr, 4, CHANNEL_COUNT, 0, 0);
    REQUIRE(server);
    ENetHost* client = enet_host_create(nullptr, 1, CHANNEL_COUNT, 0, 0);
    REQUIRE(client);

    ENetAddress connectAddr{};
    enet_address_set_host(&connectAddr, "127.0.0.1");
    connectAddr.port = server->address.port;
    REQUIRE(connectAddr.port != 0);
    ENetPeer* toServer = enet_host_connect(client, &connectAddr, CHANNEL_COUNT, 0);
    REQUIRE(toServer);

    bool helloReceived = false;
    for (int i = 0; i < 200 && !helloReceived; ++i)
    {
        ENetEvent ev;
        while (enet_host_service(client, &ev, 0) > 0)
        {
            if (ev.type == ENET_EVENT_TYPE_CONNECT)
            {
                const auto bytes = Encode(Hello{PROTOCOL_VERSION, "loopback", {"medium", "blaster", "", {}, ""}});
                enet_peer_send(toServer, CHANNEL_RELIABLE,
                               enet_packet_create(bytes.data(), bytes.size(), ENET_PACKET_FLAG_RELIABLE));
            }
        }
        while (enet_host_service(server, &ev, 5) > 0)
        {
            if (ev.type == ENET_EVENT_TYPE_RECEIVE)
            {
                const auto hello = DecodeHello({ev.packet->data, ev.packet->dataLength});
                helloReceived = hello && hello->playerName == "loopback";
                enet_packet_destroy(ev.packet);
            }
        }
    }
    CHECK(helloReceived);

    enet_host_destroy(client);
    enet_host_destroy(server);
}

TEST_CASE("The server limits connections per address and packet sizes")
{
    EnetLibrary lib;
    REQUIRE(lib.Ok());

    // Borrow a free port from the OS.
    ENetAddress any{};
    any.host = ENET_HOST_ANY;
    any.port = 0;
    ENetHost* probe = enet_host_create(&any, 1, CHANNEL_COUNT, 0, 0);
    REQUIRE(probe);
    const std::uint16_t port = probe->address.port;
    enet_host_destroy(probe);

    EnetServerTransport server;
    REQUIRE(server.Listen(port, 16, 2));

    std::vector<TransportEvent> serverEvents;
    EnetClientTransport clients[3];
    std::vector<TransportEvent> clientEvents[3];
    const auto pump = [&](int rounds)
    {
        for (int i = 0; i < rounds; ++i)
        {
            for (int c = 0; c < 3; ++c)
            {
                clients[c].Poll(clientEvents[c]);
            }
            server.Poll(serverEvents, 2);
            server.Flush();
        }
    };

    // Two connections from this address fit; the third gets no answer.
    REQUIRE(clients[0].Connect("127.0.0.1", port));
    REQUIRE(clients[1].Connect("127.0.0.1", port));
    for (int i = 0; i < 200 && !(clients[0].Connected() && clients[1].Connected()); ++i)
    {
        pump(1);
    }
    REQUIRE(clients[0].Connected());
    REQUIRE(clients[1].Connected());
    REQUIRE(clients[2].Connect("127.0.0.1", port));
    pump(100);
    CHECK_FALSE(clients[2].Connected());

    // The largest messages each side may send get through...
    ContentRequest request;
    request.entries.assign(MAX_MANIFEST_ENTRIES, 1);
    const auto largest = Encode(request);
    CHECK(largest.size() <= MAX_CLIENT_PACKET_BYTES);
    Welcome welcome;
    welcome.manifest.assign(MAX_MANIFEST_ENTRIES, {ManifestEntry::Kind::MODEL, std::string(256, 'm'), 1, {}});
    const auto fullWelcome = Encode(welcome);
    CHECK(fullWelcome.size() <= MAX_SERVER_PACKET_BYTES);

    serverEvents.clear();
    clientEvents[0].clear();
    clients[0].Send(largest, true);
    for (int i = 0; i < 500 && serverEvents.empty(); ++i)
    {
        pump(1);
    }
    REQUIRE(serverEvents.size() == 1);
    CHECK(serverEvents[0].bytes == largest);

    server.Send(serverEvents[0].peerId, fullWelcome, true);
    for (int i = 0; i < 3000 && clientEvents[0].empty(); ++i)
    {
        pump(1);
    }
    REQUIRE(clientEvents[0].size() == 1);
    CHECK(clientEvents[0][0].bytes == fullWelcome);

    // ...but the server ignores a client message over the limit, whole or in
    // fragments, even straight after sending a big one itself.
    serverEvents.clear();
    clients[1].Send(std::vector<std::uint8_t>(MAX_CLIENT_PACKET_BYTES + 1), true);
    pump(100);
    CHECK(serverEvents.empty());
}

TEST_CASE("Room messages round-trip")
{
    RoomList list;
    list.yourRoom = 3;
    RoomInfo lobby;
    lobby.id = 1;
    lobby.name = "Lobby";
    lobby.mapName = "proving_ground";
    lobby.mode = 3;
    lobby.players = 4;
    RoomInfo ctf;
    ctf.id = 3;
    ctf.name = "Twin Bases CTF";
    ctf.mapName = "twin_bases";
    ctf.mode = 2;
    ctf.teams = 2;
    ctf.players = 7;
    ctf.bots = 5;
    ctf.maxPlayers = 32;
    ctf.scoreLimit = 3;
    ctf.timeLimit = 900.0f;
    ctf.elapsed = 61.0f;
    ctf.intermission = true;
    ctf.permanent = false;
    ctf.scores = {2, -1};
    list.rooms = {lobby, ctf};
    const auto bytes = Encode(list);
    const auto back = DecodeRoomList(bytes);
    REQUIRE(back);
    CHECK(*back == list);
    CHECK_FALSE(DecodeRoomList(std::span(bytes).first(bytes.size() - 1)));

    // What players may open, for the create-room screen.
    list.offer.enabled = true;
    list.offer.maps = {"twin_bases", "gatehouse"};
    list.offer.modes = {0, 2};
    list.offer.scripts = {"examples/kill_points"};
    list.offer.maxBots = 6;
    list.offer.maxScoreLimit = 25;
    list.offer.maxTimeLimit = 1200.0f;
    const auto offered = Encode(list);
    const auto backOffer = DecodeRoomList(offered);
    REQUIRE(backOffer);
    CHECK(*backOffer == list);
    CHECK_FALSE(DecodeRoomList(std::span(offered).first(offered.size() - 1)));

    CHECK(DecodeRoomListRequest(Encode(RoomListRequest{true}))->subscribe);
    CHECK(DecodeJoinRoom(Encode(JoinRoom{42}))->roomId == 42);
    CHECK(DecodeLeaveRoom(Encode(LeaveRoom{})));
    const auto refused = DecodeRoomResult(Encode(RoomResult{RoomResult::Status::REFUSED, 9, "Full is full"}));
    REQUIRE(refused);
    CHECK(refused->status == RoomResult::Status::REFUSED);
    CHECK(refused->roomId == 9);
    CHECK(refused->reason == "Full is full");
    auto bad = Encode(RoomResult{});
    bad[1] = 7; // no such status
    CHECK_FALSE(DecodeRoomResult(bad));
}

TEST_CASE("CreateRoom round-trips")
{
    CreateRoom room;
    room.name = "Ann's room";
    room.map = "twin_bases";
    room.mode = 2;
    room.teams = 2;
    room.friendlyFire = true;
    room.scoreLimit = 5;
    room.timeLimit = 600.0f;
    room.bots = 4;
    room.botSkill = 0;
    room.scripts = {"examples/kill_points", "examples/sudden_death"};
    const auto bytes = Encode(room);
    const auto back = DecodeCreateRoom(bytes);
    REQUIRE(back);
    CHECK(*back == room);
    CHECK_FALSE(DecodeCreateRoom(std::span(bytes).first(bytes.size() - 1)));
    CHECK(DecodeCreateRoom(Encode(CreateRoom{}))->scoreLimit == -1);
}
