#include "net/Ticket.h"

#include <sodium.h>

#include <algorithm>
#include <cstring>

namespace tg::net
{

namespace
{

constexpr std::array<std::uint8_t, 4> TICKET_MAGIC{'T', 'G', 'T', '1'};
constexpr std::size_t FIXED_BYTES = 105;
constexpr std::size_t SIGNATURE_BYTES = 64;

template <typename T>
T ReadLe(const std::uint8_t* p)
{
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i)
    {
        v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    }
    return static_cast<T>(v);
}

template <typename T>
void WriteLe(std::vector<std::uint8_t>& out, T value)
{
    const auto v = static_cast<std::uint64_t>(value);
    for (std::size_t i = 0; i < sizeof(T); ++i)
    {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

} // namespace

std::optional<Ticket> ParseTicket(std::span<const std::uint8_t> bytes)
{
    if (bytes.size() < FIXED_BYTES + SIGNATURE_BYTES || bytes.size() > MAX_TICKET_BYTES ||
        !std::equal(TICKET_MAGIC.begin(), TICKET_MAGIC.end(), bytes.begin()))
    {
        return std::nullopt;
    }
    const std::size_t nameLength = bytes[104];
    if (bytes.size() != FIXED_BYTES + nameLength + SIGNATURE_BYTES)
    {
        return std::nullopt;
    }
    Ticket t;
    const std::uint8_t* p = bytes.data();
    t.keyId = ReadLe<std::uint32_t>(p + 4);
    std::memcpy(t.id.data(), p + 8, 16);
    t.accountId = ReadLe<std::int64_t>(p + 24);
    std::memcpy(t.serverKey.data(), p + 32, 32);
    std::memcpy(t.clientKey.data(), p + 64, 32);
    t.expires = ReadLe<std::int64_t>(p + 96);
    t.name.assign(reinterpret_cast<const char*>(p + FIXED_BYTES), nameLength);
    return t;
}

std::vector<std::uint8_t> SignTicket(const Ticket& t, const std::array<std::uint8_t, 64>& signingKey)
{
    CryptoInit();
    std::vector<std::uint8_t> out(TICKET_MAGIC.begin(), TICKET_MAGIC.end());
    WriteLe(out, t.keyId);
    out.insert(out.end(), t.id.begin(), t.id.end());
    WriteLe(out, t.accountId);
    out.insert(out.end(), t.serverKey.begin(), t.serverKey.end());
    out.insert(out.end(), t.clientKey.begin(), t.clientKey.end());
    WriteLe(out, t.expires);
    const std::size_t nameLength = std::min<std::size_t>(t.name.size(), 255);
    out.push_back(static_cast<std::uint8_t>(nameLength));
    out.insert(out.end(), t.name.begin(), t.name.begin() + static_cast<std::ptrdiff_t>(nameLength));
    std::array<std::uint8_t, SIGNATURE_BYTES> signature{};
    crypto_sign_detached(signature.data(), nullptr, out.data(), out.size(), signingKey.data());
    out.insert(out.end(), signature.begin(), signature.end());
    return out;
}

TicketChecker::Result TicketChecker::Check(std::span<const std::uint8_t> bytes, const PublicKey& connectionKey,
                                           std::int64_t now, Ticket* out)
{
    CryptoInit();
    const auto ticket = ParseTicket(bytes);
    if (!ticket)
    {
        return Result::MALFORMED;
    }
    const auto key = m_keys.find(ticket->keyId);
    if (key == m_keys.end())
    {
        return Result::UNKNOWN_KEY;
    }
    const auto body = bytes.first(bytes.size() - SIGNATURE_BYTES);
    if (crypto_sign_verify_detached(bytes.data() + body.size(), body.data(), body.size(), key->second.data()) != 0)
    {
        return Result::BAD_SIGNATURE;
    }
    if (sodium_memcmp(ticket->serverKey.data(), m_serverKey.data(), m_serverKey.size()) != 0)
    {
        return Result::OTHER_SERVER;
    }
    if (ticket->expires + m_skew < now)
    {
        return Result::EXPIRED;
    }
    if (sodium_memcmp(ticket->clientKey.data(), connectionKey.data(), connectionKey.size()) != 0)
    {
        return Result::OTHER_CONNECTION;
    }
    std::erase_if(m_used,
                  [&](const auto& entry)
                  {
                      return entry.second + m_skew < now;
                  });
    if (!m_used.emplace(ticket->id, ticket->expires).second)
    {
        return Result::REUSED;
    }
    if (out)
    {
        *out = *ticket;
    }
    return Result::OK;
}

const char* TicketChecker::Describe(Result result)
{
    switch (result)
    {
    case Result::OK:
        return "ok";
    case Result::MALFORMED:
        return "a malformed join ticket";
    case Result::UNKNOWN_KEY:
        return "a join ticket signed with a key this server doesn't know";
    case Result::BAD_SIGNATURE:
        return "a join ticket with a bad signature";
    case Result::OTHER_SERVER:
        return "a join ticket for another server";
    case Result::EXPIRED:
        return "an expired join ticket";
    case Result::OTHER_CONNECTION:
        return "a join ticket for another connection";
    case Result::REUSED:
        return "a join ticket that was already used";
    }
    return "a bad join ticket";
}

} // namespace tg::net
