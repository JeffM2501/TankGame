// The browser's half of online/CentralClient.h. The page comes from the
// central service's own address, so its requests need no permission from
// anywhere else. There is no thread to wait in: a request says what to do with
// its answer, and Poll() does it once the answer is there. All of it runs
// between frames, on the game's own stack.
//
// The refresh token stays in a cookie that only /auth/web gets and no script
// can read. Every page of the game shares it, and it works once, so a lock of
// the browser's keeps two pages from using it at the same time.

#include "online/CentralReplies.h"
#include "online/Pkce.h"
#include "web/PageSocket.h"

#include <emscripten.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <utility>

// clang-format off

EM_JS_DEPS(central, "$stringToNewUTF8,$UTF8ToString");

EM_JS(int, PageFetch, (const char* verb, const char* url, const char* type, const char* token, const char* body,
                       bool session), {
    const all = (Module["pageFetches"] = Module["pageFetches"] || new Map());
    const id = (Module["pageFetchIds"] = (Module["pageFetchIds"] ?? 0) + 1);
    const headers = {};
    if (type !== 0) headers["Content-Type"] = UTF8ToString(type);
    if (UTF8ToString(token) !== "") headers["Authorization"] = "Bearer " + UTF8ToString(token);
    const address = UTF8ToString(url);
    const options = { method: UTF8ToString(verb), headers: headers, cache: "no-store", redirect: "error",
                      credentials: session ? "same-origin" : "omit",
                      keepalive: session }; // finishes, and keeps the new cookie, even if the page goes
    if (type !== 0) options.body = UTF8ToString(body);
    const entry = { done: false, status: 0, body: "", error: "" };
    all.set(id, entry);
    const ask = async () => {
        const reply = await fetch(address, { ...options, signal: AbortSignal.timeout(15000) });
        entry.body = await reply.text();
        entry.status = reply.status;
    };
    (session && navigator.locks ? navigator.locks.request("tankgame-session", ask) : ask())
        .catch((why) => { entry.error = why.message; })
        .finally(() => { entry.done = true; });
    return id;
});

// -1: no answer yet
EM_JS(int, PageFetchStatus, (int id), {
    const entry = Module["pageFetches"].get(id);
    return entry.done ? entry.status : -1;
});

EM_JS(char*, PageFetchText, (int id, bool error), {
    const entry = Module["pageFetches"].get(id);
    return stringToNewUTF8(error ? entry.error : entry.body);
});

EM_JS(void, PageFetchForget, (int id), {
    Module["pageFetches"].delete(id);
});

// Where the sign-in window ends up: tools/web/signed-in.html, beside the page.
EM_JS(char*, PageSignInAddress, (), {
    return stringToNewUTF8(new URL("signed-in.html", location.origin + location.pathname).href);
});

// That page sends what it was opened with; whoever isn't waiting for it takes no notice.
EM_JS(bool, PageSignInOpen, (const char* url), {
    if (!Module["signInChannel"]) {
        Module["signInChannel"] = new BroadcastChannel("tankgame-sign-in");
        Module["signInChannel"].onmessage = (event) => Module["signInCame"].push(String(event.data));
    }
    Module["signInCame"] = [];
    const popup = window.open(UTF8ToString(url), "tankgame-sign-in", "popup,width=560,height=760");
    Module["signInWindow"] = popup;
    return popup !== null;
});

EM_JS(char*, PageSignInTake, (), {
    const came = Module["signInCame"];
    return came.length > 0 ? stringToNewUTF8(came.shift()) : 0;
});

EM_JS(void, PageSignInClose, (), {
    try {
        Module["signInWindow"]?.close();
    } catch (why) { // the provider's page may have cut it off from us
    }
    Module["signInWindow"] = null;
    window.focus();
});

// clang-format on

namespace ix
{
class WebSocket // the desktop's; web::PageSocket is used here
{
};
} // namespace ix

namespace tg::online
{

namespace
{

constexpr const char* FORM = "application/x-www-form-urlencoded";
constexpr const char* JSON = "application/json";

std::string Taken(char* text)
{
    std::string out = text;
    std::free(text);
    return out;
}

double Now()
{
    return emscripten_get_now() / 1000.0;
}

} // namespace

// The page's requests, and what is being waited for.
class ServiceHttp
{
public:
    using Then = std::function<void(const Reply&)>;

    struct Request
    {
        std::string verb = "GET", url;
        const char* type = nullptr; // of the body; null: there is none
        std::string body = {}, token = {};
        bool session = false; // it uses the cookie, or changes it
    };

    struct SignIn
    {
        std::string state, verifier;
        double ends = 0.0;
    };

    void Send(const Request& r, Then then)
    {
        const int id =
            PageFetch(r.verb.c_str(), r.url.c_str(), r.type, r.token.c_str(), r.body.c_str(), r.session);
        m_waiting.emplace(id, std::move(then));
    }
    void Poll()
    {
        std::vector<std::pair<Reply, Then>> done; // answering can send more
        for (auto it = m_waiting.begin(); it != m_waiting.end();)
        {
            const int status = PageFetchStatus(it->first);
            if (status < 0)
            {
                ++it;
                continue;
            }
            done.emplace_back(Reply{status, Taken(PageFetchText(it->first, false)),
                                    Taken(PageFetchText(it->first, true))},
                              std::move(it->second));
            PageFetchForget(it->first);
            it = m_waiting.erase(it);
        }
        for (const auto& [reply, then] : done)
        {
            then(reply);
        }
    }
    [[nodiscard]] bool Waiting() const
    {
        return !m_waiting.empty();
    }

    std::optional<SignIn> signIn;                    // the window is open
    std::vector<std::function<void(bool)>> renewals; // waiting for a new access token
    std::unique_ptr<web::PageSocket> social;
    double socialRetryAt = 0.0; // 0: none due
    int account = 0;            // counts sign-ins and -outs, so answers for an earlier one are dropped

private:
    std::map<int, Then> m_waiting;
};

CredentialStore::CredentialStore(std::string target) : m_target(std::move(target))
{
}

CentralClient::CentralClient(Config config)
    : m_config(std::move(config)), m_store(""), m_http(std::make_unique<ServiceHttp>())
{
}

CentralClient::~CentralClient() = default;

void CentralClient::Post(std::function<void()> job)
{
    job();
}

std::vector<CentralEvent> CentralClient::Poll()
{
    m_http->Poll();
    PollSignIn();
    PollSocial();
    m_busy = m_http->Waiting();
    return std::exchange(m_events, {});
}

// --- Requests that need the player signed in --------------------------------------

void CentralClient::Renew(std::function<void(bool)> then)
{
    m_http->renewals.push_back(std::move(then));
    if (m_http->renewals.size() > 1)
    {
        return; // on its way
    }
    m_http->Send({"POST", m_config.serviceUrl + "/auth/web/token", FORM, "grant_type=refresh_token", {}, true},
                 [this, account = m_http->account](const Reply& reply)
                 {
                     bool ok = false;
                     std::string why;
                     if (account != m_http->account)
                     {
                         // Signed out, or in again, in the meantime.
                     }
                     else if (reply.status == 200)
                     {
                         ok = TakeTokens(reply.body, &why);
                     }
                     else if (const std::string banned = BannedAnswer(reply); reply.status == 400 || !banned.empty())
                     {
                         const bool wasSignedIn = m_signedIn;
                         StopSocial();
                         Forget();
                         if (wasSignedIn || !banned.empty())
                         {
                             Emit(EventOf(CentralEvent::Kind::SIGNED_OUT,
                                          banned.empty() ? "Your sign-in has expired. Sign in again." : banned));
                         }
                     }
                     for (const auto& waiting : std::exchange(m_http->renewals, {}))
                     {
                         waiting(ok);
                     }
                 });
}

void CentralClient::Authorized(const std::string& verb, const std::string& path, const std::string& body,
                               std::function<void(const Reply&)> then)
{
    ServiceHttp::Request request{verb, m_config.serviceUrl + path, body.empty() ? nullptr : JSON, body, m_accessToken};
    m_http->Send(request,
                 [this, request, then = std::move(then)](const Reply& reply)
                 {
                     if (reply.status != 401)
                     {
                         then(reply);
                         return;
                     }
                     const auto again = [this, request, then, reply](bool renewed)
                     {
                         if (!renewed)
                         {
                             then(reply);
                             return;
                         }
                         ServiceHttp::Request second = request;
                         second.token = m_accessToken;
                         m_http->Send(second, then);
                     };
                     // The access token lasts minutes. Another request may have renewed it already.
                     if (m_accessToken != request.token && !m_accessToken.empty())
                     {
                         again(true);
                     }
                     else
                     {
                         Renew(again);
                     }
                 });
}

bool CentralClient::TakeTokens(const std::string& body, std::string* error)
{
    const auto json = nlohmann::json::parse(body, nullptr, false);
    if (!json.is_object() || !json.contains("access_token") || !json["access_token"].is_string())
    {
        *error = UNEXPECTED;
        return false;
    }
    m_accessToken = json["access_token"].get<std::string>();
    return true;
}

void CentralClient::Forget()
{
    m_accessToken.clear();
    m_signedIn = false;
    ++m_http->account;
}

// --- Signing in and out -----------------------------------------------------------

void CentralClient::DoProviders()
{
    m_http->Send({.url = m_config.serviceUrl + "/auth/providers"},
                 [this](const Reply& reply)
                 {
                     Emit(ProvidersReply(reply, m_config.serviceUrl));
                 });
}

void CentralClient::DoResume()
{
    if (!m_config.rememberSession)
    {
        return;
    }
    Renew(
        [this](bool ok)
        {
            if (ok)
            {
                EnterAccount("The account service can't be reached; staying signed out");
            }
        });
}

// With the access token just got: whose it is, and signed in.
void CentralClient::EnterAccount(const char* refused)
{
    m_http->Send({.url = m_config.serviceUrl + "/me", .token = m_accessToken},
                 [this, refused, account = m_http->account](const Reply& reply)
                 {
                     if (account != m_http->account)
                     {
                         return;
                     }
                     std::string why = refused;
                     const auto who = AccountReply(reply, &why);
                     if (!who)
                     {
                         Forget();
                         Emit(EventOf(CentralEvent::Kind::FAILED, why));
                         return;
                     }
                     m_signedIn = true;
                     CentralEvent event = EventOf(CentralEvent::Kind::SIGNED_IN);
                     event.account = *who;
                     Emit(std::move(event));
                     m_socialFailures = 0;
                     StartSocial();
                 });
}

void CentralClient::DoSignIn(const std::string& provider)
{
    ServiceHttp::SignIn signIn{RandomToken(), RandomToken(), Now() + m_config.signInTimeoutSeconds};
    if (signIn.state.empty() || signIn.verifier.empty())
    {
        Emit(EventOf(CentralEvent::Kind::FAILED, "No secure random numbers here"));
        return;
    }
    const std::string url = m_config.serviceUrl + "/auth/start?provider=" + UrlEncode(provider) +
                            "&state=" + UrlEncode(signIn.state) + "&code_challenge=" + PkceChallenge(signIn.verifier) +
                            "&code_challenge_method=S256&redirect_uri=" + UrlEncode(Taken(PageSignInAddress()));
    if (!PageSignInOpen(url.c_str()))
    {
        Emit(EventOf(CentralEvent::Kind::FAILED,
                     "Your browser blocked the sign-in window. Allow pop-ups for this page, then try again."));
        return;
    }
    m_http->signIn = std::move(signIn);
    Emit(EventOf(CentralEvent::Kind::WAITING, "Finish signing in in the window that opened"));
}

void CentralClient::PollSignIn()
{
    if (!m_http->signIn)
    {
        return;
    }
    if (m_cancel || Now() > m_http->signIn->ends)
    {
        m_http->signIn.reset();
        PageSignInClose();
        Emit(EventOf(CentralEvent::Kind::FAILED, m_cancel ? "Sign-in cancelled" : "Sign-in timed out"));
        return;
    }
    while (char* came = PageSignInTake())
    {
        auto query = ParseQuery(Taken(came));
        // The state must be ours: otherwise it is another page's sign-in, or
        // someone else's being finished here (a login CSRF).
        if (query["state"] != m_http->signIn->state)
        {
            continue;
        }
        const std::string verifier = m_http->signIn->verifier;
        m_http->signIn.reset();
        PageSignInClose();
        if (query.contains("error"))
        {
            Emit(EventOf(CentralEvent::Kind::FAILED, SignInError(query)));
            return;
        }
        ++m_http->account;
        m_http->Send({"POST", m_config.serviceUrl + "/auth/web/token", FORM,
                      FormBody({{"grant_type", "authorization_code"},
                                {"code", query["code"]},
                                {"code_verifier", verifier}}),
                      {}, true},
                     [this, account = m_http->account](const Reply& reply)
                     {
                         if (account != m_http->account)
                         {
                             return;
                         }
                         std::string why = "The account service refused the sign-in";
                         if (reply.status != 200 || !TakeTokens(reply.body, &why))
                         {
                             Forget();
                             Emit(EventOf(CentralEvent::Kind::FAILED, why));
                             return;
                         }
                         EnterAccount("The account service refused the sign-in");
                     });
        return;
    }
}

void CentralClient::DoSignOut()
{
    StopSocial();
    m_http->Send({"POST", m_config.serviceUrl + "/auth/web/sign-out", FORM, "", {}, true},
                 [](const Reply&)
                 {
                 });
    Forget();
    Emit(EventOf(CentralEvent::Kind::SIGNED_OUT));
}

// --- Servers and stats ------------------------------------------------------------

void CentralClient::DoListServers()
{
    m_http->Send({.url = m_config.serviceUrl + "/servers"},
                 [this](const Reply& reply)
                 {
                     Emit(ServersReply(reply,
                                       [host = ServiceHost(m_config.serviceUrl)](const ListedServer& server)
                                       {
                                           return !server.webUrl.empty() && ServiceHost(server.webUrl) == host;
                                       }));
                 });
}

void CentralClient::DoJoin(std::int64_t serverId, const std::string& address, const net::PublicKey& connectionKey)
{
    if (!m_signedIn)
    {
        Emit(EventOf(CentralEvent::Kind::JOIN_FAILED, "Sign in to join servers"));
        return;
    }
    Authorized("POST", "/join", JoinBody(serverId, address, connectionKey),
               [this, serverId, address](const Reply& reply)
               {
                   Emit(JoinReply(reply, serverId, address));
               });
}

void CentralClient::DoClaim(const std::string&)
{
    Emit(EventOf(CentralEvent::Kind::FAILED, "Claim servers with the desktop game (--claim-server CODE)"));
}

void CentralClient::DoStats(const std::string& wanted)
{
    const auto failed = [this](const char* why)
    {
        Emit(EventOf(CentralEvent::Kind::STATS_FAILED, why));
    };
    const auto event = std::make_shared<CentralEvent>(EventOf(CentralEvent::Kind::STATS));
    const auto mine = [this, failed, event](const Reply& reply)
    {
        if (!MyStatsReply(reply, &event->stats))
        {
            return failed(UNEXPECTED);
        }
        Emit(std::move(*event));
    };
    const auto leaders = [this, failed, event, mine](const Reply& reply)
    {
        if (!LeaderboardReply(reply, &event->stats))
        {
            return failed("Can't get the leaderboard from the account service");
        }
        if (!m_signedIn)
        {
            Emit(std::move(*event));
            return;
        }
        Authorized("GET", "/stats/me?season=" + event->stats.season, "", mine);
    };
    m_http->Send({.url = m_config.serviceUrl + "/stats/seasons"},
                 [this, failed, event, wanted, leaders](const Reply& reply)
                 {
                     if (!SeasonsReply(reply, wanted, &event->stats))
                     {
                         return failed("Can't get the seasons from the account service");
                     }
                     m_http->Send({.url = m_config.serviceUrl + "/stats/leaderboard?limit=100&season=" +
                                          event->stats.season},
                                  leaders);
                 });
}

// --- Friends ----------------------------------------------------------------------

void CentralClient::DoFriends()
{
    if (m_signedIn)
    {
        Authorized("GET", "/friends", "",
                   [this, account = m_http->account](const Reply& reply)
                   {
                       if (account == m_http->account)
                       {
                           Emit(FriendsReply(reply));
                       }
                   });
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
    Authorized(verb, path, body,
               [this, done](const Reply& reply)
               {
                   if (CentralEvent event = FriendActionReply(reply, done); !event.text.empty())
                   {
                       Emit(std::move(event));
                   }
                   DoFriends();
               });
}

void CentralClient::StartSocial()
{
    StopSocial();
    if (!m_signedIn)
    {
        return;
    }
    // A page can't send the access token with a WebSocket: it asks for a ticket first.
    const int failures = std::min(m_socialFailures++, 6);
    m_http->socialRetryAt = Now() + (2 << failures) + 15.0; // if nothing comes of this
    Authorized("POST", "/social/ticket", "",
               [this, failures, account = m_http->account](const Reply& reply)
               {
                   if (account != m_http->account || m_http->social)
                   {
                       return;
                   }
                   m_http->socialRetryAt = Now() + (2 << failures);
                   const auto json = nlohmann::json::parse(reply.body, nullptr, false);
                   if (reply.status != 200 || !json.is_object() || !json.contains("ticket"))
                   {
                       return;
                   }
                   std::string url = m_config.serviceUrl; // http(s)://... to ws(s)://...
                   url.replace(0, 4, "ws");
                   m_http->social = std::make_unique<web::PageSocket>();
                   m_http->social->Open(url + "/social?ticket=" + UrlEncode(json.value("ticket", std::string())));
               });
}

void CentralClient::PollSocial()
{
    if (m_http->social)
    {
        const auto state = m_http->social->GetState();
        if (state == net::MessageSocket::State::OPEN && !m_socialOpen)
        {
            m_socialOpen = true;
            m_socialFailures = 0;
            m_http->socialRetryAt = 0.0;
            if (!m_where.empty())
            {
                m_http->social->SendText(m_where);
            }
            CentralEvent event = EventOf(CentralEvent::Kind::SOCIAL);
            event.ok = true;
            Emit(std::move(event));
            DoFriends();
        }
        std::vector<std::uint8_t> message;
        while (m_http->social->Take(message))
        {
            OnSocialMessage({message.begin(), message.end()});
        }
        if (state == net::MessageSocket::State::CLOSED)
        {
            m_http->social.reset();
            m_http->socialRetryAt = Now() + (2 << std::min(m_socialFailures.load(), 6));
            if (m_socialOpen.exchange(false))
            {
                Emit(EventOf(CentralEvent::Kind::SOCIAL));
            }
        }
    }
    if (!m_http->social && m_http->socialRetryAt > 0.0 && Now() >= m_http->socialRetryAt)
    {
        StartSocial();
    }
}

void CentralClient::StopSocial()
{
    m_http->social.reset();
    m_http->socialRetryAt = 0.0;
    if (m_socialOpen.exchange(false))
    {
        Emit(EventOf(CentralEvent::Kind::SOCIAL));
    }
}

void CentralClient::SetWhere(std::int64_t serverId, bool inGame, const std::string& room)
{
    std::string message = WhereMessage(serverId, inGame, room);
    if (message == m_where)
    {
        return;
    }
    m_where = std::move(message);
    if (m_http->social && m_socialOpen)
    {
        m_http->social->SendText(m_where);
    }
}

bool CentralClient::SendFriendChat(std::int64_t to, const std::string& text)
{
    if (!m_http->social || !m_socialOpen)
    {
        return false;
    }
    m_http->social->SendText(ChatMessage(to, text));
    return true;
}

} // namespace tg::online
