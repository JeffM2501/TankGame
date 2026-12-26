// Join tickets, as a game server reads them from a Hello. Signed fields
// that parse must sign and parse again to the same ticket.

#include "FuzzCommon.h"

#include "net/Secure.h"
#include "net/Ticket.h"

#include <sodium.h>

using namespace tg;

namespace
{

struct Keys
{
    net::PublicKey server{};
    net::PublicKey signer{};
    std::array<std::uint8_t, 64> secret{};
};

const Keys& GetKeys()
{
    static const Keys k = []
    {
        Keys out;
        out.server.fill(7);
        crypto_sign_keypair(out.signer.data(), out.secret.data());
        return out;
    }();
    return k;
}

} // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
    fuzz::Quiet();
    if (!net::CryptoInit())
    {
        std::abort();
    }
    (void)GetKeys();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::uint8_t> bytes(data, size);
    net::TicketChecker checker(GetKeys().server);
    checker.SetKeys({{1, GetKeys().signer}, {2, GetKeys().signer}});
    net::Ticket out;
    (void)checker.Check(bytes, {}, 1'900'000'000, &out);
    if (const auto parsed = net::ParseTicket(bytes))
    {
        const auto signedAgain = net::SignTicket(*parsed, GetKeys().secret);
        const auto again = net::ParseTicket(signedAgain);
        fuzz::Require(again.has_value(), "re-signed ticket parses");
        fuzz::Require(again->id == parsed->id && again->accountId == parsed->accountId &&
                          again->expires == parsed->expires && again->name == parsed->name &&
                          again->keyId == parsed->keyId,
                      "re-signed ticket is the same");
    }
    return 0;
}
