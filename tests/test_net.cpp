#include "core/BinaryStream.h"
#include "core/Hash.h"
#include "net/Messages.h"
#include "net/Net.h"

#include <doctest/doctest.h>

#include <enet/enet.h>

using namespace tg::net;

TEST_CASE("Hello and Welcome round-trip")
{
    Hello h{kProtocolVersion, "Commander", {"heavy", "chaingun", "rockets", {"scavenger", "ammorack"}, "turbo"}};
    const auto helloBytes = encode(h);
    CHECK(peekType(helloBytes) == MessageType::Hello);
    const auto hello = decodeHello(helloBytes);
    REQUIRE(hello);
    CHECK(hello->protocolVersion == kProtocolVersion);
    CHECK(hello->playerName == "Commander");
    CHECK(hello->loadout == h.loadout);
    CHECK_FALSE(decodeWelcome(helloBytes));

    Welcome w;
    w.clientId = 42;
    w.tickRate = 60;
    w.snapshotInterval = 2;
    w.mapName = "proving_ground";
    w.contentHash = tg::hashBytes(std::vector<std::uint8_t>{1, 2, 3});
    w.manifest = {{ManifestEntry::Kind::Map, "proving_ground", 3477, tg::hashBytes(std::vector<std::uint8_t>{4})},
                  {ManifestEntry::Kind::Model, "props/crate", 11404, tg::hashBytes(std::vector<std::uint8_t>{5})}};
    const auto welcome = decodeWelcome(encode(w));
    REQUIRE(welcome);
    CHECK(welcome->clientId == 42);
    CHECK(welcome->tickRate == 60);
    CHECK(welcome->snapshotInterval == 2);
    CHECK(welcome->mapName == "proving_ground");
    CHECK(welcome->contentHash == w.contentHash);
    CHECK(welcome->manifest == w.manifest);
    CHECK(welcome->teams == 2);

    const auto reject = decodeReject(encode(Reject{"room is full"}));
    REQUIRE(reject);
    CHECK(reject->reason == "room is full");
}

TEST_CASE("Loadout messages round-trip")
{
    LoadoutRequest req{{"light", "shotgun", "designator", {"motors"}, ""}};
    const auto decoded = decodeLoadoutRequest(encode(req));
    REQUIRE(decoded);
    CHECK(decoded->loadout == req.loadout);

    const auto result = decodeLoadoutResult(encode(LoadoutResult{LoadoutResult::Status::Refused, "nope"}));
    REQUIRE(result);
    CHECK(result->status == LoadoutResult::Status::Refused);
    CHECK(result->reason == "nope");

    WireLoadout tooMany{"heavy", "chaingun", "", std::vector<std::string>(kMaxPassives + 1, "armor"), ""};
    CHECK_FALSE(decodeLoadoutRequest(encode(LoadoutRequest{tooMany})));
}

TEST_CASE("Input messages round-trip")
{
    InputMessage msg;
    msg.ackSnapshotTick = 1000;
    msg.viewTick = 994;
    msg.firstSeq = 55;
    for (int i = 0; i < 4; ++i)
        msg.frames.push_back({static_cast<std::int8_t>(127 - i), static_cast<std::int8_t>(-i), 0.5f * i, -0.1f,
                              static_cast<std::uint8_t>(i & 3)});
    const auto decoded = decodeInput(encode(msg));
    REQUIRE(decoded);
    CHECK(decoded->ackSnapshotTick == 1000);
    CHECK(decoded->viewTick == 994);
    CHECK(decoded->firstSeq == 55);
    CHECK(decoded->frames == msg.frames);

    msg.frames.resize(kMaxInputFramesPerMessage + 1);
    CHECK_FALSE(decodeInput(encode(msg)));
}

TEST_CASE("Radar updates round-trip")
{
    RadarUpdate r;
    r.tick = 123456;
    r.jammed = true;
    r.contacts = {{7, -400, 32000, 255, 5}, {300000, 0, -1, 0, 64}};
    const auto bytes = encode(r);
    CHECK(peekType(bytes) == MessageType::RadarUpdate);
    const auto back = decodeRadarUpdate(bytes);
    REQUIRE(back);
    CHECK(back->tick == r.tick);
    CHECK(back->jammed);
    CHECK(back->contacts == r.contacts);
    CHECK_FALSE(decodeRadarUpdate(std::span(bytes).first(bytes.size() - 1)));
    CHECK_FALSE(decodeInput(bytes)); // wrong type
}

TEST_CASE("Malformed messages are rejected")
{
    auto bytes = encode(Hello{kProtocolVersion, "x", {"medium", "blaster", "", {}, ""}, "Main"});
    SUBCASE("truncated")
    {
        bytes.pop_back();
        CHECK_FALSE(decodeHello(bytes));
    }
    SUBCASE("without a room (older clients): still read, so they hear the protocol is wrong")
    {
        bytes.resize(bytes.size() - 5); // the room's length and its 4 bytes
        const auto hello = decodeHello(bytes);
        REQUIRE(hello);
        CHECK(hello->room.empty());
    }
    SUBCASE("trailing bytes")
    {
        bytes.push_back(0);
        CHECK_FALSE(decodeHello(bytes));
    }
    SUBCASE("name too long")
    {
        CHECK_FALSE(decodeHello(encode(Hello{kProtocolVersion, std::string(kMaxPlayerNameLength + 1, 'a'), {"medium", "blaster", "", {}, ""}})));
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
                const auto bytes = encode(Hello{kProtocolVersion, "loopback", {"medium", "blaster", "", {}, ""}});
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
    const auto bytes = encode(list);
    const auto back = decodeRoomList(bytes);
    REQUIRE(back);
    CHECK(*back == list);
    CHECK_FALSE(decodeRoomList(std::span(bytes).first(bytes.size() - 1)));

    CHECK(decodeRoomListRequest(encode(RoomListRequest{true}))->subscribe);
    CHECK(decodeJoinRoom(encode(JoinRoom{42}))->roomId == 42);
    CHECK(decodeLeaveRoom(encode(LeaveRoom{})));
    const auto refused = decodeRoomResult(encode(RoomResult{RoomResult::Status::Refused, 9, "Full is full"}));
    REQUIRE(refused);
    CHECK(refused->status == RoomResult::Status::Refused);
    CHECK(refused->roomId == 9);
    CHECK(refused->reason == "Full is full");
    auto bad = encode(RoomResult{});
    bad[1] = 7; // no such status
    CHECK_FALSE(decodeRoomResult(bad));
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
    const auto bytes = encode(room);
    const auto back = decodeCreateRoom(bytes);
    REQUIRE(back);
    CHECK(*back == room);
    CHECK_FALSE(decodeCreateRoom(std::span(bytes).first(bytes.size() - 1)));
    CHECK(decodeCreateRoom(encode(CreateRoom{}))->scoreLimit == -1);
}
