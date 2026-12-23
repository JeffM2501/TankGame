// Every game message decoder, with untrusted bytes. Whatever decodes must
// encode, and that must decode again to the same bytes (encode(decode(x))
// is stable after one round).

#include "FuzzCommon.h"

#include "net/Messages.h"

using namespace tg;

namespace {

template <typename Decode>
void roundTrip(std::span<const std::uint8_t> bytes, Decode decode, const char* name)
{
    const auto first = decode(bytes);
    if (!first)
        return;
    const auto encoded = net::encode(*first);
    const auto second = decode(encoded);
    fuzz::require(second.has_value(), name);
    fuzz::require(net::encode(*second) == encoded, name);
}

} // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    fuzz::quiet();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::uint8_t> bytes(data, size);
    (void)net::peekType(bytes);
    roundTrip(bytes, [](auto b) { return net::decodeHello(b); }, "Hello");
    roundTrip(bytes, [](auto b) { return net::decodeWelcome(b); }, "Welcome");
    roundTrip(bytes, [](auto b) { return net::decodeReject(b); }, "Reject");
    roundTrip(bytes, [](auto b) { return net::decodeInput(b); }, "Input");
    roundTrip(bytes, [](auto b) { return net::decodeLoadoutRequest(b); }, "LoadoutRequest");
    roundTrip(bytes, [](auto b) { return net::decodeLoadoutResult(b); }, "LoadoutResult");
    roundTrip(bytes, [](auto b) { return net::decodeRadarUpdate(b); }, "RadarUpdate");
    roundTrip(bytes, [](auto b) { return net::decodeContentRequest(b); }, "ContentRequest");
    roundTrip(bytes, [](auto b) { return net::decodeContentChunk(b); }, "ContentChunk");
    roundTrip(bytes, [](auto b) { return net::decodeReady(b); }, "Ready");
    roundTrip(bytes, [](auto b) { return net::decodeJoined(b); }, "Joined");
    roundTrip(bytes, [](auto b) { return net::decodeHudMessage(b); }, "HudMessage");
    roundTrip(bytes, [](auto b) { return net::decodeRoomListRequest(b); }, "RoomListRequest");
    roundTrip(bytes, [](auto b) { return net::decodeRoomList(b); }, "RoomList");
    roundTrip(bytes, [](auto b) { return net::decodeJoinRoom(b); }, "JoinRoom");
    roundTrip(bytes, [](auto b) { return net::decodeLeaveRoom(b); }, "LeaveRoom");
    roundTrip(bytes, [](auto b) { return net::decodeRoomResult(b); }, "RoomResult");
    roundTrip(bytes, [](auto b) { return net::decodeCreateRoom(b); }, "CreateRoom");
    roundTrip(bytes, [](auto b) { return net::decodeChatSend(b); }, "ChatSend");
    roundTrip(bytes, [](auto b) { return net::decodeBlockList(b); }, "BlockList");
    roundTrip(bytes, [](auto b) { return net::decodeChatMessage(b); }, "ChatMessage");
    roundTrip(bytes, [](auto b) { return net::decodeReportPlayer(b); }, "ReportPlayer");
    return 0;
}
