// Join tickets, as a game server reads them from a Hello. Signed fields
// that parse must sign and parse again to the same ticket.

#include "FuzzCommon.h"

#include "net/Secure.h"
#include "net/Ticket.h"

#include <sodium.h>

using namespace tg;

namespace {

struct Keys {
    net::PublicKey server{};
    net::PublicKey signer{};
    std::array<std::uint8_t, 64> secret{};
};

const Keys& keys()
{
    static const Keys k = [] {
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
    fuzz::quiet();
    if (!net::cryptoInit())
        std::abort();
    (void)keys();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    const std::span<const std::uint8_t> bytes(data, size);
    net::TicketChecker checker(keys().server);
    checker.setKeys({{1, keys().signer}, {2, keys().signer}});
    net::Ticket out;
    (void)checker.check(bytes, {}, 1'900'000'000, &out);
    if (const auto parsed = net::parseTicket(bytes)) {
        const auto signedAgain = net::signTicket(*parsed, keys().secret);
        const auto again = net::parseTicket(signedAgain);
        fuzz::require(again.has_value(), "re-signed ticket parses");
        fuzz::require(again->id == parsed->id && again->accountId == parsed->accountId &&
                          again->expires == parsed->expires && again->name == parsed->name &&
                          again->keyId == parsed->keyId,
                      "re-signed ticket is the same");
    }
    return 0;
}
