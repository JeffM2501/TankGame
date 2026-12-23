#include "online/CentralClient.h"

#include "core/Log.h"
#include "online/Http.h"
#include "online/Pkce.h"

#include <ixwebsocket/IXHttpClient.h>
#include <ixwebsocket/IXHttpServer.h>
#include <ixwebsocket/IXNetSystem.h>
#include <nlohmann/json.hpp>
#include <sodium.h>

#include <chrono>

namespace tg::online {

namespace {

const char* const kCallbackPage =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>TankGame</title></head>"
    "<body style=\"font-family: sans-serif; background: #0b1218; color: #e8eef2; padding: 40px\">"
    "<h1>%s</h1><p>%s</p></body></html>";

std::string page(const std::string& title, const std::string& text)
{
    std::string out = kCallbackPage;
    out.replace(out.find("%s"), 2, title);
    out.replace(out.find("%s"), 2, text);
    return out;
}

} // namespace

CentralClient::CentralClient(Config config)
    : m_config(std::move(config)), m_store("TankGame:" + m_config.serviceUrl)
{
    m_http = std::make_unique<ServiceHttp>(m_config.caFile);
    m_thread = std::thread([this] { run(); });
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
        m_thread.join();
}

void CentralClient::post(std::function<void()> job)
{
    {
        const std::lock_guard lock(m_mutex);
        m_jobs.push_back(std::move(job));
    }
    m_wake.notify_all();
}

void CentralClient::run()
{
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock lock(m_mutex);
            m_wake.wait(lock, [&] { return m_quit || !m_jobs.empty(); });
            if (m_quit)
                return;
            job = std::move(m_jobs.front());
            m_jobs.pop_front();
        }
        m_busy = true;
        job();
        m_busy = false;
    }
}

void CentralClient::emit(CentralEvent event)
{
    const std::lock_guard lock(m_mutex);
    m_events.push_back(std::move(event));
}

std::vector<CentralEvent> CentralClient::poll()
{
    const std::lock_guard lock(m_mutex);
    return std::exchange(m_events, {});
}

void CentralClient::start()
{
    post([this] {
        doProviders();
        doResume();
    });
}

void CentralClient::signIn(const std::string& provider)
{
    m_cancel = false;
    post([this, provider] { doSignIn(provider); });
}

void CentralClient::listServers()
{
    post([this] { doListServers(); });
}

void CentralClient::join(std::int64_t serverId, const net::PublicKey& connectionKey)
{
    post([this, serverId, connectionKey] { doJoin(serverId, {}, connectionKey); });
}

void CentralClient::join(const std::string& address, const net::PublicKey& connectionKey)
{
    post([this, address, connectionKey] { doJoin(0, address, connectionKey); });
}

void CentralClient::claimServer(const std::string& code)
{
    post([this, code] { doClaim(code); });
}

void CentralClient::cancelSignIn()
{
    m_cancel = true;
}

void CentralClient::signOut()
{
    m_cancel = true; // a sign-in still waiting stops
    post([this] { doSignOut(); });
}

// --- Worker thread ---------------------------------------------------------------

void CentralClient::doProviders()
{
    const auto response = m_http->client().get(m_config.serviceUrl + "/auth/providers", m_http->args());
    if (response->statusCode != 200) {
        emit({CentralEvent::Kind::Failed,
              "The account service at " + m_config.serviceUrl + " can't be reached" +
                  (response->errorMsg.empty() ? std::string() : " (" + response->errorMsg + ")"),
              {}, {}});
        return;
    }
    CentralEvent event{CentralEvent::Kind::Providers, {}, {}, {}};
    try {
        const auto json = nlohmann::json::parse(response->body); // kept: the loop reads into it
        for (const auto& p : json.at("providers"))
            event.providers.push_back(p.get<std::string>());
    } catch (const nlohmann::json::exception&) {
        emit({CentralEvent::Kind::Failed, "The account service sent something unexpected", {}, {}});
        return;
    }
    emit(std::move(event));
}

void CentralClient::doResume()
{
    const auto saved = m_store.load();
    if (!saved || saved->empty())
        return;
    const auto response = m_http->postForm(m_config.serviceUrl + "/auth/token",
                                           {{"grant_type", "refresh_token"}, {"refresh_token", *saved}});
    std::string error;
    if (response->statusCode == 400) {
        // Expired, revoked or used elsewhere: sign in again.
        TG_INFO("the saved sign-in is no longer valid");
        m_store.remove();
        emit({CentralEvent::Kind::SignedOut, "Your saved sign-in has expired. Sign in again.", {}, {}});
        return;
    }
    if (response->statusCode != 200 || !takeTokens(response->body, &error) || !fetchAccount(&error)) {
        if (error.empty())
            error = "The account service can't be reached; staying signed out";
        emit({CentralEvent::Kind::Failed, error, {}, {}});
    }
}

void CentralClient::doSignIn(const std::string& provider)
{
    const std::string verifier = randomToken();
    const std::string state = randomToken();
    if (verifier.empty() || state.empty()) {
        emit({CentralEvent::Kind::Failed, "No secure random numbers here", {}, {}});
        return;
    }

    // The browser comes back to us on this machine, on a port the OS picks.
    struct Callback {
        std::mutex mutex;
        std::condition_variable done;
        bool got = false;
        std::map<std::string, std::string> query;
    };
    auto callback = std::make_shared<Callback>();
    ix::HttpServer server(0, "127.0.0.1", 5, 4);
    server.setOnConnectionCallback([callback](ix::HttpRequestPtr request, std::shared_ptr<ix::ConnectionState>) {
        const bool isCallback = request->method == "GET" && request->uri.starts_with("/callback?");
        if (!isCallback)
            return std::make_shared<ix::HttpResponse>(404, "Not Found", ix::HttpErrorCode::Ok,
                                                      ix::WebSocketHttpHeaders{}, std::string());
        auto query = parseQuery(request->uri);
        const bool ok = query.contains("code") && !query.contains("error");
        {
            const std::lock_guard lock(callback->mutex);
            if (!callback->got) {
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
            ok ? page("Signed in", "You can close this tab and go back to TankGame.")
               : page("Not signed in", "Sign-in didn't finish. Go back to TankGame to try again."));
    });
    if (const auto [listening, why] = server.listen(); !listening) {
        emit({CentralEvent::Kind::Failed, "Can't wait for the browser: " + why, {}, {}});
        return;
    }
    server.start();
    const std::string redirect = "http://127.0.0.1:" + std::to_string(server.getPort()) + "/callback";
    const std::string url = m_config.serviceUrl + "/auth/start?provider=" + urlEncode(provider) +
                            "&state=" + urlEncode(state) + "&code_challenge=" + pkceChallenge(verifier) +
                            "&code_challenge_method=S256&redirect_uri=" + urlEncode(redirect);
    if (!m_config.openUrl || !m_config.openUrl(url)) {
        server.stop();
        emit({CentralEvent::Kind::Failed, "Can't open the web browser", {}, {}});
        return;
    }
    emit({CentralEvent::Kind::Waiting, "Finish signing in in your web browser", {}, {}});

    std::map<std::string, std::string> query;
    {
        std::unique_lock lock(callback->mutex);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::duration<double>(m_config.signInTimeoutSeconds);
        while (!callback->got && !m_cancel && std::chrono::steady_clock::now() < deadline)
            callback->done.wait_for(lock, std::chrono::milliseconds(100));
        query = callback->query;
        if (!callback->got) {
            lock.unlock();
            server.stop();
            emit({CentralEvent::Kind::Failed, m_cancel ? "Sign-in cancelled" : "Sign-in timed out", {}, {}});
            return;
        }
    }
    server.stop();

    // The state must be ours: otherwise someone else's sign-in is being
    // finished in this game (a login CSRF), and it is dropped.
    if (query["state"] != state) {
        emit({CentralEvent::Kind::Failed, "Sign-in came back for something this game didn't start", {}, {}});
        return;
    }
    if (const auto error = query.find("error"); error != query.end()) {
        emit({CentralEvent::Kind::Failed,
              error->second == "access_denied" ? "Sign-in was cancelled at the provider"
                                               : "Sign-in failed (" + error->second + ")",
              {}, {}});
        return;
    }
    const auto response = m_http->postForm(m_config.serviceUrl + "/auth/token",
                                           {{"grant_type", "authorization_code"},
                                            {"code", query["code"]},
                                            {"code_verifier", verifier},
                                            {"redirect_uri", redirect}});
    std::string why;
    if (response->statusCode != 200 || !takeTokens(response->body, &why) || !fetchAccount(&why)) {
        forget();
        emit({CentralEvent::Kind::Failed, why.empty() ? "The account service refused the sign-in" : why, {}, {}});
    }
}

void CentralClient::doSignOut()
{
    if (!m_refreshToken.empty())
        m_http->postForm(m_config.serviceUrl + "/auth/sign-out", {{"refresh_token", m_refreshToken}});
    forget();
    emit({CentralEvent::Kind::SignedOut, {}, {}, {}});
}

bool CentralClient::takeTokens(const std::string& body, std::string* error)
{
    try {
        const auto json = nlohmann::json::parse(body);
        m_accessToken = json.at("access_token").get<std::string>();
        m_refreshToken = json.at("refresh_token").get<std::string>();
    } catch (const nlohmann::json::exception&) {
        *error = "The account service sent something unexpected";
        return false;
    }
    if (m_config.rememberSession && !m_store.save(m_refreshToken))
        TG_WARN("can't keep the sign-in in the system's credential store: it lasts until the game closes");
    return true;
}

bool CentralClient::fetchAccount(std::string* error)
{
    const auto response = m_http->client().get(m_config.serviceUrl + "/me", m_http->args(m_accessToken));
    if (response->statusCode != 200) {
        *error = "The account service didn't recognise the sign-in";
        return false;
    }
    Account account;
    try {
        const auto json = nlohmann::json::parse(response->body);
        account.id = json.at("id").get<std::int64_t>();
        account.displayName = json.at("display_name").get<std::string>();
    } catch (const nlohmann::json::exception&) {
        *error = "The account service sent something unexpected";
        return false;
    }
    m_signedIn = true;
    emit({CentralEvent::Kind::SignedIn, {}, {}, account});
    return true;
}

namespace {

std::optional<net::PublicKey> keyFromHex(const std::string& text)
{
    net::PublicKey key{};
    std::size_t length = 0;
    if (text.size() != 64 ||
        sodium_hex2bin(key.data(), key.size(), text.data(), text.size(), nullptr, &length, nullptr) != 0 ||
        length != key.size())
        return std::nullopt;
    return key;
}

std::string hexOf(const net::PublicKey& key)
{
    std::string out(key.size() * 2 + 1, '\0');
    sodium_bin2hex(out.data(), out.size(), key.data(), key.size());
    out.pop_back();
    return out;
}

std::string serviceError(const ix::HttpResponsePtr& response)
{
    try {
        return nlohmann::json::parse(response->body).at("error").get<std::string>();
    } catch (const nlohmann::json::exception&) {
        return {};
    }
}

} // namespace

ix::HttpResponsePtr CentralClient::postAuthorized(const std::string& path, const std::string& body)
{
    auto response = m_http->postJson(m_config.serviceUrl + path, body, m_accessToken);
    if (response->statusCode != 401 || m_refreshToken.empty())
        return response;
    // The access token lasts minutes: renew it with the refresh token and try again.
    const auto renewed = m_http->postForm(m_config.serviceUrl + "/auth/token",
                                          {{"grant_type", "refresh_token"}, {"refresh_token", m_refreshToken}});
    std::string why;
    if (renewed->statusCode == 400) {
        forget();
        emit({CentralEvent::Kind::SignedOut, "Your sign-in has expired. Sign in again.", {}, {}});
        return response;
    }
    if (renewed->statusCode != 200 || !takeTokens(renewed->body, &why))
        return response;
    return m_http->postJson(m_config.serviceUrl + path, body, m_accessToken);
}

void CentralClient::doListServers()
{
    const auto response = m_http->get(m_config.serviceUrl + "/servers");
    if (response->statusCode != 200) {
        emit({CentralEvent::Kind::Failed, "Can't get the server list from the account service", {}, {}});
        return;
    }
    CentralEvent event{CentralEvent::Kind::Servers, {}, {}, {}};
    try {
        const auto json = nlohmann::json::parse(response->body);
        for (const auto& s : json.at("servers")) {
            ListedServer server;
            server.id = s.at("id").get<std::int64_t>();
            server.name = s.at("name").get<std::string>();
            server.address = s.at("address").get<std::string>();
            server.port = s.at("port").get<std::uint16_t>();
            const auto key = keyFromHex(s.at("public_key").get<std::string>());
            if (!key)
                continue;
            server.key = *key;
            server.official = s.value("official", false);
            server.players = s.value("players", 0);
            server.maxPlayers = s.value("max_players", 0);
            for (const auto& r : s.value("rooms", nlohmann::json::array()))
                server.rooms.push_back({r.value("name", ""), r.value("map", ""), r.value("mode", ""),
                                        r.value("players", 0), r.value("max_players", 0)});
            event.servers.push_back(std::move(server));
        }
    } catch (const nlohmann::json::exception&) {
        emit({CentralEvent::Kind::Failed, "The account service sent something unexpected", {}, {}});
        return;
    }
    emit(std::move(event));
}

void CentralClient::doJoin(std::int64_t serverId, const std::string& address, const net::PublicKey& connectionKey)
{
    const auto fail = [&](std::string why) {
        CentralEvent e{CentralEvent::Kind::JoinFailed, std::move(why), {}, {}};
        emit(std::move(e));
    };
    if (!m_signedIn) {
        fail("Sign in to join servers, or join a local server with no auth");
        return;
    }
    nlohmann::json body = {{"client_key", hexOf(connectionKey)}};
    if (serverId != 0)
        body["server_id"] = serverId;
    else
        body["address"] = address;
    const auto response = postAuthorized("/join", body.dump());
    if (response->statusCode == 404) {
        fail(serverId != 0 ? "That server isn't joinable now"
                           : "The account service doesn't know a server at " + address +
                                 " (it isn't registered, approved, or proved). For a local server, choose no auth.");
        return;
    }
    if (response->statusCode == 401) {
        fail("Sign in again to join servers");
        return;
    }
    if (response->statusCode != 200) {
        const auto code = serviceError(response);
        fail(response->statusCode == 0 ? "The account service can't be reached"
                                       : "The account service refused (" + (code.empty() ? std::to_string(response->statusCode) : code) + ")");
        return;
    }
    CentralEvent event{CentralEvent::Kind::Ticket, {}, {}, {}};
    try {
        const auto json = nlohmann::json::parse(response->body);
        JoinTicket& t = event.ticket;
        t.serverId = json.at("server_id").get<std::int64_t>();
        t.name = json.at("name").get<std::string>();
        t.address = json.at("address").get<std::string>();
        t.port = json.at("port").get<std::uint16_t>();
        const auto key = keyFromHex(json.at("public_key").get<std::string>());
        const auto ticket = json.at("ticket").get<std::string>();
        t.ticket.resize(ticket.size());
        std::size_t length = 0;
        if (!key || sodium_base642bin(t.ticket.data(), t.ticket.size(), ticket.data(), ticket.size(), nullptr, &length,
                                      nullptr, sodium_base64_VARIANT_ORIGINAL) != 0) {
            fail("The account service sent a ticket this game can't read");
            return;
        }
        t.ticket.resize(length);
        t.key = *key;
    } catch (const nlohmann::json::exception&) {
        fail("The account service sent something unexpected");
        return;
    }
    emit(std::move(event));
}

void CentralClient::doClaim(const std::string& code)
{
    if (!m_signedIn) {
        emit({CentralEvent::Kind::Failed, "Sign in first (from the main menu), then claim the server", {}, {}});
        return;
    }
    const auto response = postAuthorized("/servers/claim", nlohmann::json{{"code", code}}.dump());
    if (response->statusCode == 404) {
        emit({CentralEvent::Kind::Failed, "That claim code isn't known, was used, or has expired", {}, {}});
        return;
    }
    if (response->statusCode != 200) {
        emit({CentralEvent::Kind::Failed, "Claiming the server failed", {}, {}});
        return;
    }
    try {
        const auto json = nlohmann::json::parse(response->body);
        const auto status = json.at("status").get<std::string>();
        emit({CentralEvent::Kind::Claimed,
              "Claimed " + json.at("name").get<std::string>() + " (server " +
                  std::to_string(json.at("server_id").get<long long>()) + "): " +
                  (status == "approved" ? "approved; it is listed once its address checks out"
                                        : "waiting for an admin to approve it"),
              {}, {}});
    } catch (const nlohmann::json::exception&) {
        emit({CentralEvent::Kind::Failed, "The account service sent something unexpected", {}, {}});
    }
}

void CentralClient::forget()
{
    m_accessToken.clear();
    m_refreshToken.clear();
    m_signedIn = false;
    m_store.remove();
}

} // namespace tg::online
