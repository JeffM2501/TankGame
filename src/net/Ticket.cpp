#include "net/Ticket.h"

#include <sodium.h>

#include <algorithm>
#include <cstring>

namespace tg::net {

namespace {

constexpr std::array<std::uint8_t, 4> kTicketMagic{'T', 'G', 'T', '1'};
constexpr std::size_t kFixedBytes = 105;
constexpr std::size_t kSignatureBytes = 64;

template <typename T> T readLe(const std::uint8_t* p)
{
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i)
        v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    return static_cast<T>(v);
}

template <typename T> void writeLe(std::vector<std::uint8_t>& out, T value)
{
    const auto v = static_cast<std::uint64_t>(value);
    for (std::size_t i = 0; i < sizeof(T); ++i)
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}

} // namespace

std::optional<Ticket> parseTicket(std::span<const std::uint8_t> bytes)
{
    if (bytes.size() < kFixedBytes + kSignatureBytes || bytes.size() > kMaxTicketBytes ||
        !std::equal(kTicketMagic.begin(), kTicketMagic.end(), bytes.begin()))
        return std::nullopt;
    const std::size_t nameLength = bytes[104];
    if (bytes.size() != kFixedBytes + nameLength + kSignatureBytes)
        return std::nullopt;
    Ticket t;
    const std::uint8_t* p = bytes.data();
    t.keyId = readLe<std::uint32_t>(p + 4);
    std::memcpy(t.id.data(), p + 8, 16);
    t.accountId = readLe<std::int64_t>(p + 24);
    std::memcpy(t.serverKey.data(), p + 32, 32);
    std::memcpy(t.clientKey.data(), p + 64, 32);
    t.expires = readLe<std::int64_t>(p + 96);
    t.name.assign(reinterpret_cast<const char*>(p + kFixedBytes), nameLength);
    return t;
}

std::vector<std::uint8_t> signTicket(const Ticket& t, const std::array<std::uint8_t, 64>& signingKey)
{
    cryptoInit();
    std::vector<std::uint8_t> out(kTicketMagic.begin(), kTicketMagic.end());
    writeLe(out, t.keyId);
    out.insert(out.end(), t.id.begin(), t.id.end());
    writeLe(out, t.accountId);
    out.insert(out.end(), t.serverKey.begin(), t.serverKey.end());
    out.insert(out.end(), t.clientKey.begin(), t.clientKey.end());
    writeLe(out, t.expires);
    const std::size_t nameLength = std::min<std::size_t>(t.name.size(), 255);
    out.push_back(static_cast<std::uint8_t>(nameLength));
    out.insert(out.end(), t.name.begin(), t.name.begin() + static_cast<std::ptrdiff_t>(nameLength));
    std::array<std::uint8_t, kSignatureBytes> signature{};
    crypto_sign_detached(signature.data(), nullptr, out.data(), out.size(), signingKey.data());
    out.insert(out.end(), signature.begin(), signature.end());
    return out;
}

TicketChecker::Result TicketChecker::check(std::span<const std::uint8_t> bytes, const PublicKey& connectionKey,
                                           std::int64_t now, Ticket* out)
{
    cryptoInit();
    const auto ticket = parseTicket(bytes);
    if (!ticket)
        return Result::Malformed;
    const auto key = m_keys.find(ticket->keyId);
    if (key == m_keys.end())
        return Result::UnknownKey;
    const auto body = bytes.first(bytes.size() - kSignatureBytes);
    if (crypto_sign_verify_detached(bytes.data() + body.size(), body.data(), body.size(), key->second.data()) != 0)
        return Result::BadSignature;
    if (sodium_memcmp(ticket->serverKey.data(), m_serverKey.data(), m_serverKey.size()) != 0)
        return Result::OtherServer;
    if (ticket->expires + m_skew < now)
        return Result::Expired;
    if (sodium_memcmp(ticket->clientKey.data(), connectionKey.data(), connectionKey.size()) != 0)
        return Result::OtherConnection;
    std::erase_if(m_used, [&](const auto& entry) { return entry.second + m_skew < now; });
    if (!m_used.emplace(ticket->id, ticket->expires).second)
        return Result::Reused;
    if (out)
        *out = *ticket;
    return Result::Ok;
}

const char* TicketChecker::describe(Result result)
{
    switch (result) {
    case Result::Ok: return "ok";
    case Result::Malformed: return "a malformed join ticket";
    case Result::UnknownKey: return "a join ticket signed with a key this server doesn't know";
    case Result::BadSignature: return "a join ticket with a bad signature";
    case Result::OtherServer: return "a join ticket for another server";
    case Result::Expired: return "an expired join ticket";
    case Result::OtherConnection: return "a join ticket for another connection";
    case Result::Reused: return "a join ticket that was already used";
    }
    return "a bad join ticket";
}

} // namespace tg::net
