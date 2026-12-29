#include "online/CentralClient.h"

#include "core/Log.h"
#include "online/Http.h"
#include "online/Pkce.h"

#include <ixwebsocket/IXHttpClient.h>
#include <ixwebsocket/IXHttpServer.h>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>
#include <nlohmann/json.hpp>
#include <sodium.h>

#include <charconv>
#include <chrono>
#include <format>
#include <set>
#include <tuple>

namespace tg::online
{

namespace
{

const char* const CALLBACK_PAGE =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>TankGame</title></head>"
    "<body style=\"font-family: sans-serif; background: #0b1218; color: #e8eef2; padding: 40px\">"
    "<h1>%s</h1><p>%s</p></body></html>";

std::string Page(const std::string& title, const std::string& text)
{
    std::string out = CALLBACK_PAGE;
    out.replace(out.find("%s"), 2, title);
    out.replace(out.find("%s"), 2, text);
    return out;
}

// The numeric addresses a host name (or address) stands for.
std::set<std::string> ResolveHost(const std::string& host)
{
    std::set<std::string> out;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0)
    {
        return out;
    }
    for (const addrinfo* a = found; a; a = a->ai_next)
    {
        char text[NI_MAXHOST] = {};
        if (getnameinfo(a->ai_addr, static_cast<socklen_t>(a->ai_addrlen), text, sizeof(text), nullptr, 0,
                        NI_NUMERICHOST) == 0)
        {
            out.insert(text);
        }
    }
    freeaddrinfo(found);
    return out;
}

} // namespace

const ListedServer* QuickplayServer(const std::vector<ListedServer>& servers)
{
    const auto rank = [](const ListedServer& s)
    {
        return std::tuple(s.maxPlayers == 0 || s.players < s.maxPlayers, s.official, s.players);
    };
    const ListedServer* best = nullptr;
    for (const ListedServer& s : servers)
    {
        if (s.withService && (!best || rank(s) > rank(*best)))
        {
            best = &s;
        }
    }
    return best;
}

CentralClient::CentralClient(Config config) : m_config(std::move(config)), m_store("TankGame:" + m_config.serviceUrl)
{
    m_http = std::make_unique<ServiceHttp>(m_config.caFile);
    m_thread = std::thread(
        [this]
        {
            Run();
        });
}

CentralClient::~CentralClient()
{
    {
        const std::lock_guard lock(m_mutex);
        m_quit = true;
        m_jobs.clear();
    }
    m_cancel = true;
    m_wake.notify_all();
    if (m_thread.joinable())
    {
        m_thread.join();
    }
    StopSocial();
}

void CentralClient::Post(std::function<void()> job)
{
    {
        const std::lock_guard lock(m_mutex);
        m_jobs.push_back(std::move(job));
    }
    m_wake.notify_all();
}

void CentralClient::Run()
{
    for (;;)
    {
        std::function<void()> job;
        {
            std::unique_lock lock(m_mutex);
            const auto due = [&]
            {
                return m_socialRetryAt != std::chrono::steady_clock::time_point{} &&
                       std::chrono::steady_clock::now() >= m_socialRetryAt;
            };
            const auto ready = [&]
            {
                return m_quit || !m_jobs.empty() || due();
            };
            if (m_socialRetryAt == std::chrono::steady_clock::time_point{})
            {
                m_wake.wait(lock, ready);
            }
            else
            {
                m_wake.wait_until(lock, m_socialRetryAt, ready);
            }
            if (m_quit)
            {
                return;
            }
            if (m_jobs.empty())
            {
                if (!due())
                {
                    continue;
                }
                m_socialRetryAt = {};
                job = [this]
                {
                    if (m_signedIn)
                    {
                        StartSocial();
                    }
                };
            }
            else
            {
                job = std::move(m_jobs.front());
                m_jobs.pop_front();
            }
        }
        m_busy = true;
        job();
        m_busy = false;
    }
}

void CentralClient::Emit(CentralEvent event)
{
    const std::lock_guard lock(m_mutex);
    m_events.push_back(std::move(event));
}

std::vector<CentralEvent> CentralClient::Poll()
{
    const std::lock_guard lock(m_mutex);
    return std::exchange(m_events, {});
}

void CentralClient::Start()
{
    Post(
        [this]
        {
            DoProviders();
            DoResume();
        });
}

void CentralClient::SignIn(const std::string& provider)
{
    m_cancel = false;
    Post(
        [this, provider]
        {
            DoSignIn(provider);
        });
}

void CentralClient::ListServers()
{
    Post(
        [this]
        {
            DoListServers();
        });
}

void CentralClient::Join(std::int64_t serverId, const net::PublicKey& connectionKey)
{
    Post(
        [this, serverId, connectionKey]
        {
            DoJoin(serverId, {}, connectionKey);
        });
}

void CentralClient::Join(const std::string& address, const net::PublicKey& connectionKey)
{
    Post(
        [this, address, connectionKey]
        {
            DoJoin(0, address, connectionKey);
        });
}

void CentralClient::ClaimServer(const std::string& code)
{
    Post(
        [this, code]
        {
            DoClaim(code);
        });
}

void CentralClient::RefreshFriends()
{
    Post(
        [this]
        {
            DoFriends();
        });
}

void CentralClient::RequestFriend(const std::string& name)
{
    Post(
        [this, name]
        {
            DoFriendAction("POST", "/friends/requests", nlohmann::json{{"name", name}}.dump(),
                           "Friend request sent to " + name);
        });
}

void CentralClient::AcceptFriend(std::int64_t id)
{
    Post(
        [this, id]
        {
            DoFriendAction("POST", "/friends/accept", nlohmann::json{{"account_id", id}}.dump(), "");
        });
}

void CentralClient::RemoveFriendRequest(std::int64_t id)
{
    Post(
        [this, id]
        {
            DoFriendAction("DELETE", "/friends/requests/" + std::to_string(id), "", "");
        });
}

void CentralClient::Unfriend(std::int64_t id)
{
    Post(
        [this, id]
        {
            DoFriendAction("DELETE", "/friends/" + std::to_string(id), "", "");
        });
}

void CentralClient::Block(const std::string& name)
{
    Post(
        [this, name]
        {
            DoFriendAction("POST", "/blocks", nlohmann::json{{"name", name}}.dump(), "Blocked " + name);
        });
}

void CentralClient::Block(std::int64_t id)
{
    Post(
        [this, id]
        {
            DoFriendAction("POST", "/blocks", nlohmann::json{{"account_id", id}}.dump(), "");
        });
}

void CentralClient::Unblock(std::int64_t id)
{
    Post(
        [this, id]
        {
            DoFriendAction("DELETE", "/blocks/" + std::to_string(id), "", "");
        });
}

void CentralClient::SetAppearOffline(bool value)
{
    Post(
        [this, value]
        {
            DoFriendAction("PUT", "/me/presence", nlohmann::json{{"appear_offline", value}}.dump(),
                           value ? "Friends now see you as offline" : "Friends can see you again");
        });
}

void CentralClient::SetWhere(std::int64_t serverId, bool inGame, const std::string& room)
{
    const std::string message =
        nlohmann::json{{"type", "where"}, {"server_id", serverId}, {"in_game", inGame}, {"room", room}}.dump(
            -1, ' ', false, nlohmann::json::error_handler_t::replace);
    {
        const std::lock_guard lock(m_mutex);
        if (message == m_where)
        {
            return;
        }
        m_where = message;
    }
    const std::lock_guard lock(m_socialMutex);
    if (m_social && m_socialOpen)
    {
        m_social->sendText(message);
    }
}

bool CentralClient::SendFriendChat(std::int64_t to, const std::string& text)
{
    const std::string message = nlohmann::json{{"type", "chat"}, {"to", to}, {"text", text}}.dump(
        -1, ' ', false, nlohmann::json::error_handler_t::replace);
    const std::lock_guard lock(m_socialMutex);
    if (!m_social || !m_socialOpen)
    {
        return false;
    }
    return m_social->sendText(message).success;
}

void CentralClient::CancelSignIn()
{
    m_cancel = true;
}

void CentralClient::SignOut()
{
    m_cancel = true; // a sign-in still waiting stops
    Post(
        [this]
        {
            DoSignOut();
        });
}

// --- Worker thread ---------------------------------------------------------------

void CentralClient::DoProviders()
{
    const auto response = m_http->GetClient().get(m_config.serviceUrl + "/auth/providers", m_http->Args());
    if (response->statusCode != 200)
    {
        Emit({CentralEvent::Kind::FAILED,
              "The account service at " + m_config.serviceUrl + " can't be reached" +
                  (response->errorMsg.empty() ? std::string() : " (" + response->errorMsg + ")"),
              {},
              {}});
        return;
    }
    CentralEvent event{CentralEvent::Kind::PROVIDERS, {}, {}, {}};
    try
    {
        const auto json = nlohmann::json::parse(response->body); // kept: the loop reads into it
        for (const auto& p : json.at("providers"))
        {
            event.providers.push_back(p.get<std::string>());
        }
    }
    catch (const nlohmann::json::exception&)
    {
        Emit({CentralEvent::Kind::FAILED, "The account service sent something unexpected", {}, {}});
        return;
    }
    Emit(std::move(event));
}

namespace
{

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

// A 403 from the token endpoint saying the account is banned, as text; empty if it isn't one.
std::string BannedAnswer(const ix::HttpResponsePtr& response)
{
    if (response->statusCode != 403)
    {
        return {};
    }
    const auto json = nlohmann::json::parse(response->body, nullptr, false);
    if (!json.is_object() || json.value("error", std::string()) != "banned")
    {
        return {};
    }
    return BannedText(json.contains("reason") && json["reason"].is_string() ? json["reason"].get<std::string>() : "",
                      json.contains("until") && json["until"].is_number_integer() ? json["until"].get<long long>() : 0);
}

} // namespace

void CentralClient::DoResume()
{
    if (!m_config.rememberSession)
    {
        return; // this client neither uses nor touches the saved sign-in
    }
    const auto saved = m_store.Load();
    if (!saved || saved->empty())
    {
        return;
    }
    const auto response = m_http->PostForm(m_config.serviceUrl + "/auth/token",
                                           {{"grant_type", "refresh_token"}, {"refresh_token", *saved}});
    std::string error;
    if (response->statusCode == 400)
    {
        // Expired, revoked or used elsewhere: sign in again.
        TG_INFO("the saved sign-in is no longer valid");
        m_store.Remove();
        Emit({CentralEvent::Kind::SIGNED_OUT, "Your saved sign-in has expired. Sign in again.", {}, {}});
        return;
    }
    if (const std::string banned = BannedAnswer(response); !banned.empty())
    {
        // Kept: it works again when the ban ends.
        TG_INFO("the saved sign-in's account is banned");
        Emit({CentralEvent::Kind::SIGNED_OUT, banned, {}, {}});
        return;
    }
    if (response->statusCode != 200 || !TakeTokens(response->body, &error) || !FetchAccount(&error))
    {
        if (error.empty())
        {
            error = "The account service can't be reached; staying signed out";
        }
        Emit({CentralEvent::Kind::FAILED, error, {}, {}});
    }
}

void CentralClient::DoSignIn(const std::string& provider)
{
    const std::string verifier = RandomToken();
    const std::string state = RandomToken();
    if (verifier.empty() || state.empty())
    {
        Emit({CentralEvent::Kind::FAILED, "No secure random numbers here", {}, {}});
        return;
    }

    // The browser comes back to us on this machine, on a port the OS picks.
    struct Callback
    {
        std::mutex mutex;
        std::condition_variable done;
        bool got = false;
        std::map<std::string, std::string> query;
    };
    auto callback = std::make_shared<Callback>();
    ix::HttpServer server(0, "127.0.0.1", 5, 4);
    server.setOnConnectionCallback(
        [callback](ix::HttpRequestPtr request, std::shared_ptr<ix::ConnectionState>)
        {
            const bool isCallback = request->method == "GET" && request->uri.starts_with("/callback?");
            if (!isCallback)
            {
                return std::make_shared<ix::HttpResponse>(404, "Not Found", ix::HttpErrorCode::Ok,
                                                          ix::WebSocketHttpHeaders{}, std::string());
            }
            auto query = ParseQuery(request->uri);
            const bool ok = query.contains("code") && !query.contains("error");
            {
                const std::lock_guard lock(callback->mutex);
                if (!callback->got)
                {
                    callback->got = true;
                    callback->query = std::move(query);
                }
            }
            callback->done.notify_all();
            ix::WebSocketHttpHeaders headers;
            headers["Content-Type"] = "text/html; charset=utf-8";
            headers["Cache-Control"] = "no-store";
            return std::make_shared<ix::HttpResponse>(
                200, "OK", ix::HttpErrorCode::Ok, headers,
                ok ? Page("Signed in", "You can close this tab and go back to TankGame.")
                   : Page("Not signed in", "Sign-in didn't finish. Go back to TankGame to try again."));
        });
    if (const auto [listening, why] = server.listen(); !listening)
    {
        Emit({CentralEvent::Kind::FAILED, "Can't wait for the browser: " + why, {}, {}});
        return;
    }
    server.start();
    const std::string redirect = "http://127.0.0.1:" + std::to_string(server.getPort()) + "/callback";
    const std::string url = m_config.serviceUrl + "/auth/start?provider=" + UrlEncode(provider) +
                            "&state=" + UrlEncode(state) + "&code_challenge=" + PkceChallenge(verifier) +
                            "&code_challenge_method=S256&redirect_uri=" + UrlEncode(redirect);
    if (!m_config.openUrl || !m_config.openUrl(url))
    {
        server.stop();
        Emit({CentralEvent::Kind::FAILED, "Can't open the web browser", {}, {}});
        return;
    }
    Emit({CentralEvent::Kind::WAITING, "Finish signing in in your web browser", {}, {}});

    std::map<std::string, std::string> query;
    {
        std::unique_lock lock(callback->mutex);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::duration<double>(m_config.signInTimeoutSeconds);
        while (!callback->got && !m_cancel && std::chrono::steady_clock::now() < deadline)
        {
            callback->done.wait_for(lock, std::chrono::milliseconds(100));
        }
        query = callback->query;
        if (!callback->got)
        {
            lock.unlock();
            server.stop();
            Emit({CentralEvent::Kind::FAILED, m_cancel ? "Sign-in cancelled" : "Sign-in timed out", {}, {}});
            return;
        }
    }
    server.stop();

    // The state must be ours: otherwise someone else's sign-in is being
    // finished in this game (a login CSRF), and it is dropped.
    if (query["state"] != state)
    {
        Emit({CentralEvent::Kind::FAILED, "Sign-in came back for something this game didn't start", {}, {}});
        return;
    }
    if (const auto error = query.find("error"); error != query.end())
    {
        long long until = 0;
        if (const auto u = query.find("until"); u != query.end())
        {
            std::from_chars(u->second.data(), u->second.data() + u->second.size(), until);
        }
        Emit({CentralEvent::Kind::FAILED,
              error->second == "access_denied" ? "Sign-in was cancelled at the provider"
              : error->second == "banned"      ? BannedText(query.contains("reason") ? query["reason"] : "", until)
              : error->second == "too_many_accounts"
                  ? "Too many new accounts were made from your address today: try again tomorrow"
                  : "Sign-in failed (" + error->second + ")",
              {},
              {}});
        return;
    }
    const auto response = m_http->PostForm(m_config.serviceUrl + "/auth/token", {{"grant_type", "authorization_code"},
                                                                                 {"code", query["code"]},
                                                                                 {"code_verifier", verifier},
                                                                                 {"redirect_uri", redirect}});
    std::string why;
    if (response->statusCode != 200 || !TakeTokens(response->body, &why) || !FetchAccount(&why))
    {
        Forget();
        Emit({CentralEvent::Kind::FAILED, why.empty() ? "The account service refused the sign-in" : why, {}, {}});
    }
}

void CentralClient::DoSignOut()
{
    StopSocial();
    if (!m_refreshToken.empty())
    {
        m_http->PostForm(m_config.serviceUrl + "/auth/sign-out", {{"refresh_token", m_refreshToken}});
    }
    Forget();
    Emit({CentralEvent::Kind::SIGNED_OUT, {}, {}, {}});
}

bool CentralClient::TakeTokens(const std::string& body, std::string* error)
{
    try
    {
        const auto json = nlohmann::json::parse(body);
        m_accessToken = json.at("access_token").get<std::string>();
        m_refreshToken = json.at("refresh_token").get<std::string>();
    }
    catch (const nlohmann::json::exception&)
    {
        *error = "The account service sent something unexpected";
        return false;
    }
    if (m_config.rememberSession && !m_store.Save(m_refreshToken))
    {
        TG_WARN("can't keep the sign-in in the system's credential store: it lasts until the game closes");
    }
    return true;
}

bool CentralClient::FetchAccount(std::string* error)
{
    const auto response = m_http->GetClient().get(m_config.serviceUrl + "/me", m_http->Args(m_accessToken));
    if (response->statusCode != 200)
    {
        *error = "The account service didn't recognise the sign-in";
        return false;
    }
    Account account;
    try
    {
        const auto json = nlohmann::json::parse(response->body);
        account.id = json.at("id").get<std::int64_t>();
        account.displayName = json.at("display_name").get<std::string>();
    }
    catch (const nlohmann::json::exception&)
    {
        *error = "The account service sent something unexpected";
        return false;
    }
    m_signedIn = true;
    Emit({CentralEvent::Kind::SIGNED_IN, {}, {}, account});
    m_socialFailures = 0;
    StartSocial();
    return true;
}

namespace
{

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

std::string ServiceError(const ix::HttpResponsePtr& response)
{
    try
    {
        return nlohmann::json::parse(response->body).at("error").get<std::string>();
    }
    catch (const nlohmann::json::exception&)
    {
        return {};
    }
}

} // namespace

bool CentralClient::RenewAccess()
{
    if (m_refreshToken.empty())
    {
        return false;
    }
    // The access token lasts minutes: renew it with the refresh token.
    const auto renewed = m_http->PostForm(m_config.serviceUrl + "/auth/token",
                                          {{"grant_type", "refresh_token"}, {"refresh_token", m_refreshToken}});
    std::string why;
    if (renewed->statusCode == 400)
    {
        StopSocial();
        Forget();
        Emit({CentralEvent::Kind::SIGNED_OUT, "Your sign-in has expired. Sign in again.", {}, {}});
        return false;
    }
    if (const std::string banned = BannedAnswer(renewed); !banned.empty())
    {
        // Signed out, but the saved sign-in is kept: it works again when the ban ends.
        StopSocial();
        m_accessToken.clear();
        m_refreshToken.clear();
        m_signedIn = false;
        Emit({CentralEvent::Kind::SIGNED_OUT, banned, {}, {}});
        return false;
    }
    return renewed->statusCode == 200 && TakeTokens(renewed->body, &why);
}

ix::HttpResponsePtr CentralClient::PostAuthorized(const std::string& path, const std::string& body)
{
    return RequestAuthorized("POST", path, body);
}

ix::HttpResponsePtr CentralClient::RequestAuthorized(const std::string& verb, const std::string& path,
                                                     const std::string& body)
{
    auto response = m_http->Send(verb, m_config.serviceUrl + path, body, m_accessToken);
    if (response->statusCode != 401 || !RenewAccess())
    {
        return response;
    }
    return m_http->Send(verb, m_config.serviceUrl + path, body, m_accessToken);
}

namespace
{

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

} // namespace

void CentralClient::FetchStats(const std::string& season)
{
    Post(
        [this, season]
        {
            DoStats(season);
        });
}

void CentralClient::DoStats(const std::string& wanted)
{
    const auto failed = [&](const char* why)
    {
        Emit({CentralEvent::Kind::STATS_FAILED, why, {}, {}});
    };
    CentralEvent event{CentralEvent::Kind::STATS, {}, {}, {}};
    StatsView& view = event.stats;
    try
    {
        const auto seasons = m_http->Get(m_config.serviceUrl + "/stats/seasons");
        if (seasons->statusCode != 200)
        {
            return failed("Can't get the seasons from the account service");
        }
        const auto json = nlohmann::json::parse(seasons->body);
        view.current = json.at("current").get<std::string>();
        view.currentEnds = json.value("current_ends", 0LL);
        for (const auto& s : json.at("seasons"))
        {
            view.seasons.push_back(s.get<std::string>());
        }
        // Only seasons the service named go into the address.
        view.season =
            std::find(view.seasons.begin(), view.seasons.end(), wanted) != view.seasons.end() ? wanted : view.current;

        const auto board = m_http->Get(m_config.serviceUrl + "/stats/leaderboard?limit=100&season=" + view.season);
        if (board->statusCode != 200)
        {
            return failed("Can't get the leaderboard from the account service");
        }
        const auto b = nlohmann::json::parse(board->body);
        view.ranked = b.value("total", 0LL);
        for (const auto& e : b.at("entries"))
        {
            view.leaders.push_back({e.at("place").get<long long>(), e.at("account_id").get<std::int64_t>(),
                                    e.at("name").get<std::string>(), e.value("tier", "unranked"), e.value("rating", 0),
                                    e.value("matches", 0), e.value("wins", 0)});
        }

        if (m_signedIn)
        {
            const auto me = RequestAuthorized("GET", "/stats/me?season=" + view.season, "");
            if (me->statusCode == 200)
            {
                const auto m = nlohmann::json::parse(me->body);
                SeasonStats s;
                s.season = view.season;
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
                view.mine = s;
            }
        }
    }
    catch (const nlohmann::json::exception&)
    {
        return failed("The account service sent something unexpected");
    }
    Emit(std::move(event));
}

void CentralClient::DoFriends()
{
    if (!m_signedIn)
    {
        return;
    }
    const auto response = RequestAuthorized("GET", "/friends", "");
    if (response->statusCode != 200)
    {
        Emit({CentralEvent::Kind::FRIEND_NOTICE, "Can't get your friends list from the account service", {}, {}});
        return;
    }
    CentralEvent event{CentralEvent::Kind::FRIENDS, {}, {}, {}};
    try
    {
        const auto json = nlohmann::json::parse(response->body);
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
        Emit({CentralEvent::Kind::FRIEND_NOTICE, "The account service sent something unexpected", {}, {}});
        return;
    }
    Emit(std::move(event));
}

void CentralClient::DoFriendAction(const std::string& verb, const std::string& path, const std::string& body,
                                   const std::string& done)
{
    if (!m_signedIn)
    {
        Emit({CentralEvent::Kind::FRIEND_NOTICE, "Sign in to have friends", {}, {}});
        return;
    }
    const auto response = RequestAuthorized(verb, path, body);
    if (response->statusCode == 200)
    {
        std::string text = done;
        try
        { // a request may have made friends at once
            const auto json = nlohmann::json::parse(response->body);
            if (json.value("status", std::string()) == "friends")
            {
                text = "You and " + json.value("name", std::string()) + " are friends";
            }
        }
        catch (const nlohmann::json::exception&)
        {
        }
        if (!text.empty())
        {
            CentralEvent e{CentralEvent::Kind::FRIEND_NOTICE, text, {}, {}};
            e.ok = true;
            Emit(std::move(e));
        }
        DoFriends();
        return;
    }
    const auto code = ServiceError(response);
    std::string why;
    if (code == "unknown_name" || code == "unknown_account")
    {
        why = "No player has that name";
    }
    else if (code == "self")
    {
        why = "That's you";
    }
    else if (code == "too_many_requests" || response->statusCode == 429)
    {
        why = "You've sent a lot of friend requests: try again in a while";
    }
    else if (code == "no_request" || code == "not_friends" || code == "not_blocked")
    {
        why = "That has already changed";
    }
    else if (response->statusCode == 0)
    {
        why = "The account service can't be reached";
    }
    else
    {
        why = "The account service refused (" + (code.empty() ? std::to_string(response->statusCode) : code) + ")";
    }
    Emit({CentralEvent::Kind::FRIEND_NOTICE, why, {}, {}});
    DoFriends();
}

void CentralClient::StartSocial()
{
    StopSocial();
    if (!m_signedIn)
    {
        return;
    }
    if (m_socialRenew.exchange(false) && !RenewAccess())
    {
        return;
    }
    std::string url = m_config.serviceUrl;
    url.replace(0, url.find("://"), url.starts_with("https") ? "wss" : "ws");
    auto socket = std::make_unique<ix::WebSocket>();
    socket->setUrl(url + "/social");
    socket->setExtraHeaders({{"Authorization", "Bearer " + m_accessToken}});
    ix::SocketTLSOptions tls;
    tls.caFile = m_config.caFile.empty() ? SystemCaFile() : m_config.caFile;
    socket->setTLSOptions(tls);
    socket->disableAutomaticReconnection(); // we renew the token first
    socket->setPingInterval(30);
    ix::WebSocket* raw = socket.get();
    socket->setOnMessageCallback(
        [this, raw](const ix::WebSocketMessagePtr& msg)
        {
            switch (msg->type)
            {
            case ix::WebSocketMessageType::Open:
            {
                m_socialOpen = true;
                std::string where;
                {
                    const std::lock_guard lock(m_mutex);
                    where = m_where;
                }
                if (!where.empty())
                {
                    raw->sendText(where);
                }
                CentralEvent e{CentralEvent::Kind::SOCIAL, {}, {}, {}};
                e.ok = true;
                Emit(std::move(e));
                Post(
                    [this]
                    {
                        m_socialFailures = 0;
                        DoFriends();
                    });
                break;
            }
            case ix::WebSocketMessageType::Message:
                OnSocialMessage(msg->str);
                break;
            case ix::WebSocketMessageType::Close:
            case ix::WebSocketMessageType::Error:
            {
                const bool wasOpen = m_socialOpen.exchange(false);
                if (msg->type == ix::WebSocketMessageType::Error && msg->errorInfo.http_status == 401)
                {
                    m_socialRenew = true;
                }
                if (wasOpen)
                {
                    Emit({CentralEvent::Kind::SOCIAL, {}, {}, {}});
                }
                // Try again soon (the worker backs off), unless we closed it.
                if (msg->type == ix::WebSocketMessageType::Close && msg->closeInfo.remote == false)
                {
                    break;
                }
                {
                    const std::lock_guard lock(m_mutex);
                    const int failures = std::min(m_socialFailures.load(), 6);
                    m_socialRetryAt = std::chrono::steady_clock::now() + std::chrono::seconds(2 << failures);
                }
                m_wake.notify_all();
                break;
            }
            default:
                break;
            }
        });
    ++m_socialFailures;
    {
        const std::lock_guard lock(m_socialMutex);
        m_social = std::move(socket);
        m_social->start();
    }
}

void CentralClient::StopSocial()
{
    std::unique_ptr<ix::WebSocket> socket;
    {
        const std::lock_guard lock(m_socialMutex);
        socket = std::move(m_social);
    }
    {
        const std::lock_guard lock(m_mutex);
        m_socialRetryAt = {};
    }
    if (socket)
    {
        socket->stop(); // joins its thread: its callback may still run until then
        if (m_socialOpen.exchange(false))
        {
            Emit({CentralEvent::Kind::SOCIAL, {}, {}, {}});
        }
    }
}

void CentralClient::OnSocialMessage(const std::string& text)
{
    try
    {
        const auto json = nlohmann::json::parse(text);
        const auto type = json.value("type", std::string());
        if (type == "presence")
        {
            CentralEvent e{CentralEvent::Kind::PRESENCE, {}, {}, {}};
            e.presence = FriendOf(json);
            Emit(std::move(e));
        }
        else if (type == "friends")
        {
            Post(
                [this]
                {
                    DoFriends();
                });
        }
        else if (type == "chat" || type == "chat_sent")
        {
            CentralEvent e{CentralEvent::Kind::FRIEND_CHAT, {}, {}, {}};
            e.chat.outgoing = type == "chat_sent";
            e.chat.with = json.at(e.chat.outgoing ? "to" : "from").get<std::int64_t>();
            e.chat.name = json.value("name", std::string());
            e.chat.text = json.at("text").get<std::string>();
            Emit(std::move(e));
        }
        else if (type == "chat_refused")
        {
            CentralEvent e{CentralEvent::Kind::FRIEND_CHAT_REFUSED, json.value("reason", std::string()), {}, {}};
            e.chat.with = json.value("to", std::int64_t{0});
            Emit(std::move(e));
        }
    }
    catch (const nlohmann::json::exception&)
    {
        TG_WARN("the friends socket sent something unexpected");
    }
}

void CentralClient::DoListServers()
{
    const auto response = m_http->Get(m_config.serviceUrl + "/servers");
    if (response->statusCode != 200)
    {
        Emit({CentralEvent::Kind::FAILED, "Can't get the server list from the account service", {}, {}});
        return;
    }
    CentralEvent event{CentralEvent::Kind::SERVERS, {}, {}, {}};
    try
    {
        const auto json = nlohmann::json::parse(response->body);
        const auto serviceAddresses = ResolveHost(ServiceHost(m_config.serviceUrl));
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
            server.official = s.value("official", false);
            server.withService = serviceAddresses.contains(server.address);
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
        Emit({CentralEvent::Kind::FAILED, "The account service sent something unexpected", {}, {}});
        return;
    }
    Emit(std::move(event));
}

void CentralClient::DoJoin(std::int64_t serverId, const std::string& address, const net::PublicKey& connectionKey)
{
    const auto fail = [&](std::string why)
    {
        CentralEvent e{CentralEvent::Kind::JOIN_FAILED, std::move(why), {}, {}};
        Emit(std::move(e));
    };
    if (!m_signedIn)
    {
        fail("Sign in to join servers, or join a local server with no auth");
        return;
    }
    nlohmann::json body = {{"client_key", HexOf(connectionKey)}};
    if (serverId != 0)
    {
        body["server_id"] = serverId;
    }
    else
    {
        body["address"] = address;
    }
    const auto response = PostAuthorized("/join", body.dump());
    if (response->statusCode == 404)
    {
        fail(serverId != 0 ? "That server isn't joinable now"
                           : "The account service doesn't know a server at " + address +
                                 " (it isn't registered, approved, or proved). For a local server, choose no auth.");
        return;
    }
    if (response->statusCode == 401)
    {
        fail("Sign in again to join servers");
        return;
    }
    if (response->statusCode != 200)
    {
        const auto code = ServiceError(response);
        fail(response->statusCode == 0 ? "The account service can't be reached"
                                       : "The account service refused (" +
                                             (code.empty() ? std::to_string(response->statusCode) : code) + ")");
        return;
    }
    CentralEvent event{CentralEvent::Kind::TICKET, {}, {}, {}};
    try
    {
        const auto json = nlohmann::json::parse(response->body);
        JoinTicket& t = event.ticket;
        t.serverId = json.at("server_id").get<std::int64_t>();
        t.name = json.at("name").get<std::string>();
        t.address = json.at("address").get<std::string>();
        t.port = json.at("port").get<std::uint16_t>();
        const auto key = KeyFromHex(json.at("public_key").get<std::string>());
        const auto ticket = json.at("ticket").get<std::string>();
        t.ticket.resize(ticket.size());
        std::size_t length = 0;
        if (!key || sodium_base642bin(t.ticket.data(), t.ticket.size(), ticket.data(), ticket.size(), nullptr, &length,
                                      nullptr, sodium_base64_VARIANT_ORIGINAL) != 0)
        {
            fail("The account service sent a ticket this game can't read");
            return;
        }
        t.ticket.resize(length);
        t.key = *key;
    }
    catch (const nlohmann::json::exception&)
    {
        fail("The account service sent something unexpected");
        return;
    }
    Emit(std::move(event));
}

void CentralClient::DoClaim(const std::string& code)
{
    if (!m_signedIn)
    {
        Emit({CentralEvent::Kind::FAILED, "Sign in first (from the main menu), then claim the server", {}, {}});
        return;
    }
    const auto response = PostAuthorized("/servers/claim", nlohmann::json{{"code", code}}.dump());
    if (response->statusCode == 404)
    {
        Emit({CentralEvent::Kind::FAILED, "That claim code isn't known, was used, or has expired", {}, {}});
        return;
    }
    if (response->statusCode != 200)
    {
        Emit({CentralEvent::Kind::FAILED, "Claiming the server failed", {}, {}});
        return;
    }
    try
    {
        const auto json = nlohmann::json::parse(response->body);
        const auto status = json.at("status").get<std::string>();
        Emit({CentralEvent::Kind::CLAIMED,
              "Claimed " + json.at("name").get<std::string>() + " (server " +
                  std::to_string(json.at("server_id").get<long long>()) + "): " +
                  (status == "approved" ? "approved; it is listed once its address checks out"
                                        : "waiting for an admin to approve it"),
              {},
              {}});
    }
    catch (const nlohmann::json::exception&)
    {
        Emit({CentralEvent::Kind::FAILED, "The account service sent something unexpected", {}, {}});
    }
}

void CentralClient::Forget()
{
    m_accessToken.clear();
    m_refreshToken.clear();
    m_signedIn = false;
    if (m_config.rememberSession)
    {
        m_store.Remove();
    }
}

} // namespace tg::online
