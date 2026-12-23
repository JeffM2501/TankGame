#pragma once

// Moderation on game servers with accounts (Phase 9 milestone 7): the mutes
// and bans the account service names in heartbeat replies, and players'
// reports, which go to it with the reported player's recent chat.

#include "net/Messages.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace tg::game {

struct Sanction {
    std::string reason; // shown to the player
    std::int64_t until = 0; // unix seconds; 0: until lifted

    [[nodiscard]] bool live(std::int64_t now) const { return until == 0 || until > now; }
    bool operator==(const Sanction&) const = default;
};

// An account's mute and ban, as far as they are in force.
struct AccountSanctions {
    std::optional<Sanction> ban, mute;
    bool operator==(const AccountSanctions&) const = default;
};
using SanctionMap = std::map<std::int64_t, AccountSanctions>;

// "for 3 more hours", "until it is lifted": how long a sanction lasts.
[[nodiscard]] std::string describeUntil(const Sanction& s, std::int64_t now);

// A chat line a player was sent, kept (in memory only) for a couple of
// minutes in case they report its sender.
struct SeenLine {
    std::int64_t at = 0;          // unix seconds
    std::int64_t fromAccount = 0;
    std::string name;
    std::string channel;          // "room", "team", "dm"
    std::string text;             // as said, before the word filter
};
inline constexpr std::int64_t kSeenSeconds = 120;
inline constexpr std::size_t kMaxSeenLines = 50;

struct PlayerReport {
    std::int64_t reporter = 0, reported = 0;
    net::ReportCategory category = net::ReportCategory::Other;
    std::string details;
    std::vector<SeenLine> chat; // the reported player's lines the reporter saw
};

// The body of POST /servers/reports (services/central, ServerApi.cs).
[[nodiscard]] std::string playerReportJson(const PlayerReport& report);

// Reads the "sanctions" object of a heartbeat reply; malformed entries are skipped.
[[nodiscard]] SanctionMap parseSanctions(const std::string& sanctionsJson);

} // namespace tg::game
