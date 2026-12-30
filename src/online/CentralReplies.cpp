#include "online/CentralReplies.h"

#include "core/Log.h"

#include <nlohmann/json.hpp>
#include <sodium.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <format>
#include <utility>

namespace tg::online
{

namespace
{

using Kind = CentralEvent::Kind;

// What a banned player is told: why, and until when.
std::string BannedText(const std::string& reason, long long until)
{
    std::string when = "until it is lifted";
    if (until > 0)
    {
        const std::chrono::sys_seconds t{std::chrono::seconds(until)};
        when = std::format("until {:%Y-%m-%d %H:%M} UTC", t);
    }
    return "This account is banned " + when + (reason.empty() ? std::string(".") : ": " + reason);
}

std::optional<net::PublicKey> KeyFromHex(const std::string& text)
{
    net::PublicKey key{};
    std::size_t length = 0;
    if (text.size() != 64 ||
        sodium_hex2bin(key.data(), key.size(), text.data(), text.size(), nullptr, &length, nullptr) != 0 ||
        length != key.size())
    {
        return std::nullopt;
    }
    return key;
}

std::string HexOf(const net::PublicKey& key)
{
    std::string out(key.size() * 2 + 1, '\0');
    sodium_bin2hex(out.data(), out.size(), key.data(), key.size());
    out.pop_back();
    return out;
}

std::string ServiceError(const Reply& reply)
{
    try
    {
        return nlohmann::json::parse(reply.body).at("error").get<std::string>();
    }
    catch (const nlohmann::json::exception&)
    {
        return {};
    }
}

std::vector<Person> PeopleOf(const nlohmann::json& list)
{
    std::vector<Person> out;
    for (const auto& p : list)
    {
        out.push_back({p.at("account_id").get<std::int64_t>(), p.at("name").get<std::string>()});
    }
    return out;
}

FriendInfo FriendOf(const nlohmann::json& f)
{
    FriendInfo info;
    info.id = f.at("account_id").get<std::int64_t>();
    info.name = f.value("name", std::string());
    info.online = f.value("online", false);
    if (f.contains("server_id") && f["server_id"].is_number_integer())
    {
        info.serverId = f["server_id"].get<std::int64_t>();
    }
    if (f.contains("server_name") && f["server_name"].is_string())
    {
        info.serverName = f["server_name"].get<std::string>();
    }
    info.inGame = f.value("in_game", false);
    if (f.contains("room") && f["room"].is_string())
    {
        info.room = f["room"].get<std::string>();
    }
    return info;
}

std::string ToText(const nlohmann::json& json)
{
    return json.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

} // namespace

CentralEvent EventOf(CentralEvent::Kind kind, std::string text)
{
    return {kind, std::move(text), {}, {}};
}

CentralEvent ProvidersReply(const Reply& reply, const std::string& serviceUrl)
{
    if (reply.status != 200)
    {
        return EventOf(Kind::FAILED, "The account service at " + serviceUrl + " can't be reached" +
                                         (reply.error.empty() ? std::string() : " (" + reply.error + ")"));
    }
    CentralEvent event = EventOf(Kind::PROVIDERS);
    try
    {
        const auto json = nlohmann::json::parse(reply.body); // kept: the loop reads into it
        for (const auto& p : json.at("providers"))
        {
            event.providers.push_back(p.get<std::string>());
        }
    }
    catch (const nlohmann::json::exception&)
    {
        return EventOf(Kind::FAILED, UNEXPECTED);
    }
    return event;
}

std::string BannedAnswer(const Reply& reply)
{
    if (reply.status != 403)
    {
        return {};
    }
    const auto json = nlohmann::json::parse(reply.body, nullptr, false);
    if (!json.is_object() || json.value("error", std::string()) != "banned")
    {
        return {};
    }
    return BannedText(json.contains("reason") && json["reason"].is_string() ? json["reason"].get<std::string>() : "",
                      json.contains("until") && json["until"].is_number_integer() ? json["until"].get<long long>() : 0);
}

std::string SignInError(const std::map<std::string, std::string>& query)
{
    const auto value = [&](const char* name)
    {
        const auto it = query.find(name);
        return it == query.end() ? std::string() : it->second;
    };
    const std::string error = value("error"), untilText = value("until");
    long long until = 0;
    std::from_chars(untilText.data(), untilText.data() + untilText.size(), until);
    return error == "access_denied" ? "Sign-in was cancelled at the provider"
           : error == "banned"      ? BannedText(value("reason"), until)
           : error == "too_many_accounts"
               ? "Too many new accounts were made from your address today: try again tomorrow"
               : "Sign-in failed (" + error + ")";
}

std::optional<Account> AccountReply(const Reply& reply, std::string* error)
{
    if (reply.status != 200)
    {
        *error = "The account service didn't recognise the sign-in";
        return std::nullopt;
    }
    try
    {
        const auto json = nlohmann::json::parse(reply.body);
        return Account{json.at("id").get<std::int64_t>(), json.at("display_name").get<std::string>()};
    }
    catch (const nlohmann::json::exception&)
    {
        *error = UNEXPECTED;
        return std::nullopt;
    }
}

CentralEvent ServersReply(const Reply& reply, const std::function<bool(const ListedServer&)>& withService)
{
    if (reply.status != 200)
    {
        return EventOf(Kind::FAILED, "Can't get the server list from the account service");
    }
    CentralEvent event = EventOf(Kind::SERVERS);
    try
    {
        const auto json = nlohmann::json::parse(reply.body);
        for (const auto& s : json.at("servers"))
        {
            ListedServer server;
            server.id = s.at("id").get<std::int64_t>();
            server.name = s.at("name").get<std::string>();
            server.address = s.at("address").get<std::string>();
            server.port = s.at("port").get<std::uint16_t>();
            const auto key = KeyFromHex(s.at("public_key").get<std::string>());
            if (!key)
            {
                continue;
            }
            server.key = *key;
            if (s.contains("web_url") && s["web_url"].is_string())
            {
                server.webUrl = s["web_url"].get<std::string>();
            }
            server.official = s.value("official", false);
            server.withService = withService(server);
            server.players = s.value("players", 0);
            server.maxPlayers = s.value("max_players", 0);
            for (const auto& r : s.value("rooms", nlohmann::json::array()))
            {
                server.rooms.push_back({r.value("name", ""), r.value("map", ""), r.value("mode", ""),
                                        r.value("players", 0), r.value("max_players", 0)});
            }
            event.servers.push_back(std::move(server));
        }
    }
    catch (const nlohmann::json::exception&)
    {
        return EventOf(Kind::FAILED, UNEXPECTED);
    }
    return event;
}

std::string JoinBody(std::int64_t serverId, const std::string& address, const net::PublicKey& connectionKey)
{
    nlohmann::json body = {{"client_key", HexOf(connectionKey)}};
    if (serverId != 0)
    {
        body["server_id"] = serverId;
    }
    else
    {
        body["address"] = address;
    }
    return ToText(body);
}

CentralEvent JoinReply(const Reply& reply, std::int64_t serverId, const std::string& address)
{
    const auto failed = [](std::string why)
    {
        return EventOf(Kind::JOIN_FAILED, std::move(why));
    };
    if (reply.status == 404)
    {
        return failed(serverId != 0 ? "That server isn't joinable now"
                           : "The account service doesn't know a server at " + address +
                                 " (it isn't registered, approved, or proved). For a local server, choose no auth.");
    }
    if (reply.status == 401)
    {
        return failed("Sign in again to join servers");
    }
    if (reply.status != 200)
    {
        const auto code = ServiceError(reply);
        return failed(reply.status == 0 ? "The account service can't be reached"
                                       : "The account service refused (" +
                                             (code.empty() ? std::to_string(reply.status) : code) + ")");
    }
    CentralEvent event = EventOf(Kind::TICKET);
    try
    {
        const auto json = nlohmann::json::parse(reply.body);
        JoinTicket& t = event.ticket;
        t.serverId = json.at("server_id").get<std::int64_t>();
        t.name = json.at("name").get<std::string>();
        t.address = json.at("address").get<std::string>();
        t.port = json.at("port").get<std::uint16_t>();
        if (json.contains("web_url") && json["web_url"].is_string())
        {
            t.webUrl = json["web_url"].get<std::string>();
        }
        const auto key = KeyFromHex(json.at("public_key").get<std::string>());
        const auto ticket = json.at("ticket").get<std::string>();
        t.ticket.resize(ticket.size());
        std::size_t length = 0;
        if (!key || sodium_base642bin(t.ticket.data(), t.ticket.size(), ticket.data(), ticket.size(), nullptr, &length,
                                      nullptr, sodium_base64_VARIANT_ORIGINAL) != 0)
        {
            return failed("The account service sent a ticket this game can't read");
        }
        t.ticket.resize(length);
        t.key = *key;
    }
    catch (const nlohmann::json::exception&)
    {
        return failed(UNEXPECTED);
    }
    return event;
}

bool SeasonsReply(const Reply& reply, const std::string& wanted, StatsView* view)
{
    if (reply.status != 200)
    {
        return false;
    }
    try
    {
        const auto json = nlohmann::json::parse(reply.body);
        view->current = json.at("current").get<std::string>();
        view->currentEnds = json.value("current_ends", 0LL);
        for (const auto& s : json.at("seasons"))
        {
            view->seasons.push_back(s.get<std::string>());
        }
        // Only seasons the service named go into the address.
        view->season =
            std::find(view->seasons.begin(), view->seasons.end(), wanted) != view->seasons.end() ? wanted : view->current;
        return true;
    }
    catch (const nlohmann::json::exception&)
    {
        return false;
    }
}

bool LeaderboardReply(const Reply& reply, StatsView* view)
{
    if (reply.status != 200)
    {
        return false;
    }
    try
    {
        const auto b = nlohmann::json::parse(reply.body);
        view->ranked = b.value("total", 0LL);
        for (const auto& e : b.at("entries"))
        {
            view->leaders.push_back({e.at("place").get<long long>(), e.at("account_id").get<std::int64_t>(),
                                    e.at("name").get<std::string>(), e.value("tier", "unranked"), e.value("rating", 0),
                                    e.value("matches", 0), e.value("wins", 0)});
        }
        return true;
    }
    catch (const nlohmann::json::exception&)
    {
        return false;
    }
}

bool MyStatsReply(const Reply& reply, StatsView* view)
{
    if (reply.status != 200)
    {
        return true;
    }
    try
    {
        const auto m = nlohmann::json::parse(reply.body);
        SeasonStats s;
        s.season = view->season;
        s.tier = m.value("tier", "unranked");
        s.rating = m.value("rating", 1000);
        s.peak = m.value("peak", 1000);
        if (m.contains("place") && m["place"].is_number_integer())
        {
            s.place = m["place"].get<long long>();
        }
        s.matches = m.value("matches", 0);
        s.wins = m.value("wins", 0);
        s.losses = m.value("losses", 0);
        s.draws = m.value("draws", 0);
        s.kills = m.value("kills", 0);
        s.deaths = m.value("deaths", 0);
        s.captures = m.value("captures", 0);
        s.score = m.value("score", 0LL);
        s.minutes = m.value("minutes", 0);
        s.placementLeft = m.value("placement_left", 0);
        view->mine = s;
        return true;
    }
    catch (const nlohmann::json::exception&)
    {
        return false;
    }
}

CentralEvent FriendsReply(const Reply& reply)
{
    if (reply.status != 200)
    {
        return EventOf(Kind::FRIEND_NOTICE, "Can't get your friends list from the account service");
    }
    CentralEvent event = EventOf(Kind::FRIENDS);
    try
    {
        const auto json = nlohmann::json::parse(reply.body);
        for (const auto& f : json.at("friends"))
        {
            event.friends.friends.push_back(FriendOf(f));
        }
        event.friends.incoming = PeopleOf(json.at("incoming"));
        event.friends.outgoing = PeopleOf(json.at("outgoing"));
        event.friends.blocked = PeopleOf(json.at("blocked"));
        event.friends.appearOffline = json.value("appear_offline", false);
    }
    catch (const nlohmann::json::exception&)
    {
        return EventOf(Kind::FRIEND_NOTICE, UNEXPECTED);
    }
    return event;
}

CentralEvent FriendActionReply(const Reply& reply, const std::string& done)
{
    if (reply.status == 200)
    {
        std::string text = done;
        try
        { // a request may have made friends at once
            const auto json = nlohmann::json::parse(reply.body);
            if (json.value("status", std::string()) == "friends")
            {
                text = "You and " + json.value("name", std::string()) + " are friends";
            }
        }
        catch (const nlohmann::json::exception&)
        {
        }
        CentralEvent event = EventOf(Kind::FRIEND_NOTICE, text);
        event.ok = true;
        return event;
    }
    const auto code = ServiceError(reply);
    std::string why;
    if (code == "unknown_name" || code == "unknown_account")
    {
        why = "No player has that name";
    }
    else if (code == "self")
    {
        why = "That's you";
    }
    else if (code == "too_many_requests" || reply.status == 429)
    {
        why = "You've sent a lot of friend requests: try again in a while";
    }
    else if (code == "no_request" || code == "not_friends" || code == "not_blocked")
    {
        why = "That has already changed";
    }
    else if (reply.status == 0)
    {
        why = "The account service can't be reached";
    }
    else
    {
        why = "The account service refused (" + (code.empty() ? std::to_string(reply.status) : code) + ")";
    }
    return EventOf(Kind::FRIEND_NOTICE, why);
}

std::string WhereMessage(std::int64_t serverId, bool inGame, const std::string& room)
{
    return ToText({{"type", "where"}, {"server_id", serverId}, {"in_game", inGame}, {"room", room}});
}

std::string ChatMessage(std::int64_t to, const std::string& text)
{
    return ToText({{"type", "chat"}, {"to", to}, {"text", text}});
}

std::optional<CentralEvent> SocialEvent(const std::string& message, bool* listsChanged)
{
    try
    {
        const auto json = nlohmann::json::parse(message);
        const auto type = json.value("type", std::string());
        if (type == "presence")
        {
            CentralEvent e{CentralEvent::Kind::PRESENCE, {}, {}, {}};
            e.presence = FriendOf(json);
            return e;
        }
        else if (type == "friends")
        {
            *listsChanged = true;
        }
        else if (type == "chat" || type == "chat_sent")
        {
            CentralEvent e{CentralEvent::Kind::FRIEND_CHAT, {}, {}, {}};
            e.chat.outgoing = type == "chat_sent";
            e.chat.with = json.at(e.chat.outgoing ? "to" : "from").get<std::int64_t>();
            e.chat.name = json.value("name", std::string());
            e.chat.text = json.at("text").get<std::string>();
            return e;
        }
        else if (type == "chat_refused")
        {
            CentralEvent e{CentralEvent::Kind::FRIEND_CHAT_REFUSED, json.value("reason", std::string()), {}, {}};
            e.chat.with = json.value("to", std::int64_t{0});
            return e;
        }
    }
    catch (const nlohmann::json::exception&)
    {
        TG_WARN("the friends socket sent something unexpected");
    }
    return std::nullopt;
}

} // namespace tg::online
