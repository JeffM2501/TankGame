#pragma once

// What the central service's answers mean: JSON to the events the game reads.
// Shared by the two clients that ask for them, online/CentralClient.cpp on
// desktop and web/CentralClientWeb.cpp in a browser.

#include "online/CentralClient.h"

#include <functional>
#include <map>
#include <optional>
#include <string>

namespace tg::online
{

struct Reply
{
    int status = 0; // HTTP's; 0: no answer
    std::string body;
    std::string error; // why there was no answer
};

inline constexpr const char* UNEXPECTED = "The account service sent something unexpected";

[[nodiscard]] CentralEvent EventOf(CentralEvent::Kind kind, std::string text = {});

[[nodiscard]] CentralEvent ProvidersReply(const Reply& reply, const std::string& serviceUrl);
// From the token endpoint: that the account is banned, as text; empty if it doesn't say so.
[[nodiscard]] std::string BannedAnswer(const Reply& reply);
// What the sign-in page came back with instead of a code ("error" and its details).
[[nodiscard]] std::string SignInError(const std::map<std::string, std::string>& query);
// GET /me
[[nodiscard]] std::optional<Account> AccountReply(const Reply& reply, std::string* error);

// GET /servers. withService: whether a server is on the central service's own host.
[[nodiscard]] CentralEvent ServersReply(const Reply& reply,
                                        const std::function<bool(const ListedServer&)>& withService);
// POST /join, for a server by id, or (id 0) by address.
[[nodiscard]] std::string JoinBody(std::int64_t serverId, const std::string& address,
                                   const net::PublicKey& connectionKey);
[[nodiscard]] CentralEvent JoinReply(const Reply& reply, std::int64_t serverId, const std::string& address);

// The three requests behind FetchStats(). False, or no event: the answer was no use.
[[nodiscard]] bool SeasonsReply(const Reply& reply, const std::string& wanted, StatsView* view);
[[nodiscard]] bool LeaderboardReply(const Reply& reply, StatsView* view);
[[nodiscard]] bool MyStatsReply(const Reply& reply, StatsView* view); // true, with no stats, if the service refused

[[nodiscard]] CentralEvent FriendsReply(const Reply& reply);
// A change to the friend lists. `done`: what to say if it worked (the event's text may be empty: say nothing).
[[nodiscard]] CentralEvent FriendActionReply(const Reply& reply, const std::string& done);

// The friends socket's messages, both ways.
[[nodiscard]] std::string WhereMessage(std::int64_t serverId, bool inGame, const std::string& room);
[[nodiscard]] std::string ChatMessage(std::int64_t to, const std::string& text);
// listsChanged is set when the friend lists must be fetched again.
[[nodiscard]] std::optional<CentralEvent> SocialEvent(const std::string& message, bool* listsChanged);

} // namespace tg::online
