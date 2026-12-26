// The connection handshake, with untrusted bytes: address-check datagrams,
// the address proof, both sides of the key exchange, and sealed packets.
// The first byte picks which.

#include "FuzzCommon.h"

#include "net/Secure.h"

#include <array>

using namespace tg;

namespace
{

const net::ServerIdentity& Identity()
{
    static const net::ServerIdentity id = net::MakeIdentity();
    return id;
}

} // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    fuzz::Quiet();
    if (!net::CryptoInit())
    {
        std::abort();
    }
    (void)Identity();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size == 0)
    {
        return 0;
    }
    const std::span<const std::uint8_t> rest(data + 1, size - 1);
    std::string error;
    switch (data[0] % 5)
    {
    case 0:
    { // a datagram before ENet: the address check
        if (const auto datagram = net::ParseCookieDatagram(rest))
        {
            static net::CookieMaker cookies;
            const std::array<std::uint8_t, 6> address{127, 0, 0, 1, 0x6b, 0x92};
            (void)cookies.Check(address, datagram->cookie, 1000);
        }
        break;
    }
    case 1: // the central service's address proof
        (void)net::AnswerAddressProof(Identity(), rest);
        break;
    case 2:
    { // the server reading a client's hello
        auto accepted = net::AcceptClient(Identity(), rest, &error);
        if (accepted)
        {
            fuzz::Require(accepted->channel.Valid() && accepted->reply.size() == net::SERVER_HELLO_BYTES,
                          "accepted handshake");
        }
        break;
    }
    case 3:
    { // the client reading a server's answer
        const net::ClientHandshake client;
        net::PublicKey seen{};
        (void)client.Finish(rest, std::nullopt, &seen, &error);
        (void)client.Finish(rest, Identity().publicKey, &seen, &error);
        break;
    }
    case 4:
    { // sealed packets on an established channel
        std::array<std::uint8_t, 32> a{}, b{};
        a.fill(1);
        b.fill(2);
        net::SecureChannel channel(a, b);
        for (std::uint8_t c = 0; c < net::SECURE_CHANNELS; ++c)
        {
            (void)channel.Open(c, rest);
        }
        break;
    }
    }
    return 0;
}
