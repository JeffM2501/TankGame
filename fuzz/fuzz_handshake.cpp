// The connection handshake, with untrusted bytes: address-check datagrams,
// the address proof, both sides of the key exchange, and sealed packets.
// The first byte picks which.

#include "FuzzCommon.h"

#include "net/Secure.h"

#include <array>

using namespace tg;

namespace {

const net::ServerIdentity& identity()
{
    static const net::ServerIdentity id = net::makeIdentity();
    return id;
}

} // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    fuzz::quiet();
    if (!net::cryptoInit())
        std::abort();
    (void)identity();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size == 0)
        return 0;
    const std::span<const std::uint8_t> rest(data + 1, size - 1);
    std::string error;
    switch (data[0] % 5) {
    case 0: { // a datagram before ENet: the address check
        if (const auto datagram = net::parseCookieDatagram(rest)) {
            static net::CookieMaker cookies;
            const std::array<std::uint8_t, 6> address{127, 0, 0, 1, 0x6b, 0x92};
            (void)cookies.check(address, datagram->cookie, 1000);
        }
        break;
    }
    case 1: // the central service's address proof
        (void)net::answerAddressProof(identity(), rest);
        break;
    case 2: { // the server reading a client's hello
        auto accepted = net::acceptClient(identity(), rest, &error);
        if (accepted)
            fuzz::require(accepted->channel.valid() && accepted->reply.size() == net::kServerHelloBytes,
                          "accepted handshake");
        break;
    }
    case 3: { // the client reading a server's answer
        const net::ClientHandshake client;
        net::PublicKey seen{};
        (void)client.finish(rest, std::nullopt, &seen, &error);
        (void)client.finish(rest, identity().publicKey, &seen, &error);
        break;
    }
    case 4: { // sealed packets on an established channel
        std::array<std::uint8_t, 32> a{}, b{};
        a.fill(1);
        b.fill(2);
        net::SecureChannel channel(a, b);
        for (std::uint8_t c = 0; c < net::kSecureChannels; ++c)
            (void)channel.open(c, rest);
        break;
    }
    }
    return 0;
}
