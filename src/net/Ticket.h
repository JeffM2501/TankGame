#pragma once

// Join tickets (Phase 9 milestone 4): the central service's word, to one game
// server, that the connection holding a given exchange key is a given
// account. services/central/TankGame.Central/Tickets.cs makes them:
//
//   "TGT1" | key id u32 | ticket id [16] | account id i64 | server key [32]
//   | client key [32] | expires (unix seconds) i64 | name length u8 | name
//   | Ed25519 signature [64] over everything before it   (little-endian)
//
// A game server checks five things (docs/CENTRAL_SERVICES.md): the
// signature, that it is for this server, that it hasn't expired, that it
// belongs to the connection's exchange key, and that it hasn't been used.

#include "net/Secure.h"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tg::net
{

inline constexpr std::size_t MAX_TICKET_BYTES = 105 + 255 + 64;

struct Ticket
{
    std::uint32_t keyId = 0;
    std::array<std::uint8_t, 16> id{};
    std::int64_t accountId = 0;
    PublicKey serverKey{};
    PublicKey clientKey{};
    std::int64_t expires = 0; // unix seconds
    std::string name;
};

// The ticket's fields, or nullopt if it isn't shaped like one (no checks).
[[nodiscard]] std::optional<Ticket> ParseTicket(std::span<const std::uint8_t> bytes);
// Makes a signed ticket (tests; the central service makes the real ones).
[[nodiscard]] std::vector<std::uint8_t> SignTicket(const Ticket& ticket,
                                                   const std::array<std::uint8_t, 64>& signingKey);

// The game server's side: the published signing keys, and the ids already
// seen (kept until their tickets expire).
class TicketChecker
{
public:
    enum class Result
    {
        OK,
        MALFORMED,
        UNKNOWN_KEY, // no published key with that id (yet: the keys may need refreshing)
        BAD_SIGNATURE,
        OTHER_SERVER,
        EXPIRED,
        OTHER_CONNECTION,
        REUSED,
    };

    explicit TicketChecker(PublicKey serverKey) : m_serverKey(serverKey)
    {
    }

    void SetKeys(std::map<std::uint32_t, PublicKey> keys)
    {
        m_keys = std::move(keys);
    }
    [[nodiscard]] const std::map<std::uint32_t, PublicKey>& GetKeys() const
    {
        return m_keys;
    }
    // Clock skew allowed on the expiry (the server's clock may be behind).
    void SetSkewSeconds(std::int64_t seconds)
    {
        m_skew = seconds;
    }

    // Checks and (if good) uses up a ticket. `now` is unix seconds.
    Result Check(std::span<const std::uint8_t> bytes, const PublicKey& connectionKey, std::int64_t now,
                 Ticket* out = nullptr);
    [[nodiscard]] static const char* Describe(Result result);

private:
    PublicKey m_serverKey;
    std::map<std::uint32_t, PublicKey> m_keys;
    std::map<std::array<std::uint8_t, 16>, std::int64_t> m_used; // id -> expires
    std::int64_t m_skew = 30;
};

} // namespace tg::net
