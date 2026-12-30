// The desktop's half of CentralClient: a worker thread that waits for each
// answer, the system's browser and credential store, and the friends socket.
// web/CentralClientWeb.cpp is the other half's other version.

#include "online/CentralClient.h"

#include "core/Log.h"
#include "online/CentralReplies.h"
#include "online/Http.h"
#include "online/Pkce.h"

#include <ixwebsocket/IXHttpClient.h>
#include <ixwebsocket/IXHttpServer.h>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <set>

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

Reply ReplyOf(const ix::HttpResponsePtr& response)
{
    return {response->statusCode, response->body, response->errorMsg};
}

} // namespace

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

std::vector<CentralEvent> CentralClient::Poll()
{
    const std::lock_guard lock(m_mutex);
    return std::exchange(m_events, {});
}

void CentralClient::SetWhere(std::int64_t serverId, bool inGame, const std::string& room)
{
    const std::string message = WhereMessage(serverId, inGame, room);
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
    const std::string message = ChatMessage(to, text);
    const std::lock_guard lock(m_socialMutex);
    if (!m_social || !m_socialOpen)
    {
        return false;
    }
    return m_social->sendText(message).success;
}

void CentralClient::DoProviders()
{
    const auto response = m_http->GetClient().get(m_config.serviceUrl + "/auth/providers", m_http->Args());
    Emit(ProvidersReply(ReplyOf(response), m_config.serviceUrl));
}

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
    if (const std::string banned = BannedAnswer(ReplyOf(response)); !banned.empty())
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
    if (query.contains("error"))
    {
        Emit(EventOf(CentralEvent::Kind::FAILED, SignInError(query)));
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
    const auto account = AccountReply(ReplyOf(response), error);
    if (!account)
    {
        return false;
    }
    m_signedIn = true;
    Emit({CentralEvent::Kind::SIGNED_IN, {}, {}, *account});
    m_socialFailures = 0;
    StartSocial();
    return true;
}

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
    if (const std::string banned = BannedAnswer(ReplyOf(renewed)); !banned.empty())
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

void CentralClient::DoStats(const std::string& wanted)
{
    const auto failed = [&](const char* why)
    {
        Emit(EventOf(CentralEvent::Kind::STATS_FAILED, why));
    };
    CentralEvent event = EventOf(CentralEvent::Kind::STATS);
    StatsView& view = event.stats;
    if (!SeasonsReply(ReplyOf(m_http->Get(m_config.serviceUrl + "/stats/seasons")), wanted, &view))
    {
        return failed("Can't get the seasons from the account service");
    }
    if (!LeaderboardReply(
            ReplyOf(m_http->Get(m_config.serviceUrl + "/stats/leaderboard?limit=100&season=" + view.season)), &view))
    {
        return failed("Can't get the leaderboard from the account service");
    }
    if (m_signedIn && !MyStatsReply(ReplyOf(RequestAuthorized("GET", "/stats/me?season=" + view.season, "")), &view))
    {
        return failed(UNEXPECTED);
    }
    Emit(std::move(event));
}

void CentralClient::DoFriends()
{
    if (m_signedIn)
    {
        Emit(FriendsReply(ReplyOf(RequestAuthorized("GET", "/friends", ""))));
    }
}

void CentralClient::DoFriendAction(const std::string& verb, const std::string& path, const std::string& body,
                                   const std::string& done)
{
    if (!m_signedIn)
    {
        Emit(EventOf(CentralEvent::Kind::FRIEND_NOTICE, "Sign in to have friends"));
        return;
    }
    if (CentralEvent event = FriendActionReply(ReplyOf(RequestAuthorized(verb, path, body)), done); !event.text.empty())
    {
        Emit(std::move(event));
    }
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

void CentralClient::DoListServers()
{
    const Reply reply = ReplyOf(m_http->Get(m_config.serviceUrl + "/servers"));
    const auto serviceAddresses = ResolveHost(ServiceHost(m_config.serviceUrl));
    Emit(ServersReply(reply,
                      [&](const ListedServer& server)
                      {
                          return serviceAddresses.contains(server.address);
                      }));
}

void CentralClient::DoJoin(std::int64_t serverId, const std::string& address, const net::PublicKey& connectionKey)
{
    if (!m_signedIn)
    {
        Emit(EventOf(CentralEvent::Kind::JOIN_FAILED, "Sign in to join servers, or join a local server with no auth"));
        return;
    }
    Emit(JoinReply(ReplyOf(PostAuthorized("/join", JoinBody(serverId, address, connectionKey))), serverId, address));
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
