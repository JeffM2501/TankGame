// Every game message decoder, with untrusted bytes. Whatever decodes must
// encode, and that must decode again to the same bytes (encode(decode(x))
// is stable after one round).

#include "FuzzCommon.h"

#include "net/Messages.h"

using namespace tg;

namespace
{

template <typename Decode>
void RoundTrip(std::span<const std::uint8_t> bytes, Decode decode, const char* name)
{
    const auto first = decode(bytes);
    if (!first)
    {
        return;
    }
    const auto encoded = net::Encode(*first);
    const auto second = decode(encoded);
    fuzz::Require(second.has_value(), name);
    fuzz::Require(net::Encode(*second) == encoded, name);
}

} // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    fuzz::Quiet();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::uint8_t> bytes(data, size);
    (void)net::PeekType(bytes);
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeHello(b);
        },
        "Hello");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeWelcome(b);
        },
        "Welcome");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeReject(b);
        },
        "Reject");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeInput(b);
        },
        "Input");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeLoadoutRequest(b);
        },
        "LoadoutRequest");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeLoadoutResult(b);
        },
        "LoadoutResult");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeRadarUpdate(b);
        },
        "RadarUpdate");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeContentRequest(b);
        },
        "ContentRequest");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeContentChunk(b);
        },
        "ContentChunk");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeReady(b);
        },
        "Ready");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeJoined(b);
        },
        "Joined");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeHudMessage(b);
        },
        "HudMessage");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeRoomListRequest(b);
        },
        "RoomListRequest");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeRoomList(b);
        },
        "RoomList");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeJoinRoom(b);
        },
        "JoinRoom");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeLeaveRoom(b);
        },
        "LeaveRoom");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeRoomResult(b);
        },
        "RoomResult");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeCreateRoom(b);
        },
        "CreateRoom");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeChatSend(b);
        },
        "ChatSend");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeBlockList(b);
        },
        "BlockList");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeChatMessage(b);
        },
        "ChatMessage");
    RoundTrip(
        bytes,
        [](auto b)
        {
            return net::DecodeReportPlayer(b);
        },
        "ReportPlayer");
    return 0;
}
