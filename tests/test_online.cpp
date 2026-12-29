// Phase 9 milestone 3: the client's side of signing in (src/online). The
// service itself has its own tests (services/central); here a stand-in
// service on this machine checks what the client sends, and a stand-in
// browser plays the player.

#include "online/CentralClient.h"
#include "online/CredentialStore.h"
#include "online/Pkce.h"
#include "online/ServerCentral.h"
#include "net/Secure.h"

#include <doctest/doctest.h>

#include <ixwebsocket/IXHttpClient.h>
#include <ixwebsocket/IXHttpServer.h>
#include <ixwebsocket/IXNetSystem.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

using namespace tg::online;

TEST_CASE("PKCE, state and encoding helpers")
{
    // Checked against Python's hashlib and base64.urlsafe_b64encode.
    CHECK(PkceChallenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r7wW1gFWFOEjXk") ==
          "bwWFMyPfdG9qreDhH2lmftFx_dFeLDalzcT1gb_j68g");
    const std::string a = RandomToken(), b = RandomToken();
    CHECK(a.size() == 43);
    CHECK(a != b);
    CHECK(a.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == std::string::npos);

    CHECK(UrlEncode("a b&c=d/é") == "a%20b%26c%3Dd%2F%C3%A9");
    CHECK(FormBody({{"b", "2 3"}, {"a", "1"}}) == "a=1&b=2%203");
    const auto q = ParseQuery("/callback?code=abc%2Bdef&state=x+y&state=second&empty=&=skip#frag");
    CHECK(q.at("code") == "abc+def");
    CHECK(q.at("state") == "x y"); // the first one counts
    CHECK(q.at("empty").empty());
    CHECK(q.size() == 3);
    CHECK(ParseQuery("/callback").empty());
}

TEST_CASE("Only https reaches a central service elsewhere")
{
    std::string error;
    CHECK(CheckServiceUrl("https://central.example.org/", &error) == "https://central.example.org");
    CHECK(CheckServiceUrl("https://central.example.org:8443", &error) == "https://central.example.org:8443");
    CHECK(CheckServiceUrl("http://127.0.0.1:5080", &error) == "http://127.0.0.1:5080");
    CHECK(CheckServiceUrl("http://localhost:5080", &error));
    CHECK(CheckServiceUrl("http://[::1]:5080", &error));
    CHECK_FALSE(CheckServiceUrl("http://central.example.org", &error));
    CHECK_FALSE(CheckServiceUrl("http://127.0.0.1.example.org", &error));
    CHECK_FALSE(CheckServiceUrl("ftp://central.example.org", &error));
    CHECK_FALSE(CheckServiceUrl("https://user@central.example.org", &error));
    CHECK_FALSE(CheckServiceUrl("https://central.example.org/path", &error));
    CHECK_FALSE(CheckServiceUrl("https://", &error));
    CHECK_FALSE(CheckServiceUrl("", &error));
}

TEST_CASE("Quickplay picks a game server on the central service's host")
{
    CHECK(ServiceHost("https://central.example.org") == "central.example.org");
    CHECK(ServiceHost("https://central.example.org:8443") == "central.example.org");
    CHECK(ServiceHost("http://[::1]:5080") == "::1");

    const auto server = [](std::int64_t id, bool withService, bool official, int players)
    {
        ListedServer s;
        s.id = id;
        s.withService = withService;
        s.official = official;
        s.players = players;
        s.maxPlayers = 32;
        return s;
    };
    CHECK(QuickplayServer({}) == nullptr);
    CHECK(QuickplayServer({server(1, false, true, 20)}) == nullptr); // official, but elsewhere
    const std::vector<ListedServer> servers = {server(1, false, true, 20), server(2, true, false, 9),
                                               server(3, true, true, 1), server(4, true, true, 5)};
    REQUIRE(QuickplayServer(servers));
    CHECK(QuickplayServer(servers)->id == 4);
    const std::vector<ListedServer> full = {server(1, true, true, 32), server(2, true, false, 3)};
    CHECK(QuickplayServer(full)->id == 2);
}

#ifdef _WIN32
TEST_CASE("The refresh token goes in Windows Credential Manager")
{
    CredentialStore store("TankGame:test:" + RandomToken());
    REQUIRE(store.Available());
    CHECK_FALSE(store.Load());
    REQUIRE(store.Save("first-secret"));
    CHECK(store.Load() == "first-secret");
    REQUIRE(store.Save("second-secret")); // replaced, not added
    CHECK(store.Load() == "second-secret");
    CHECK(store.Remove());
    CHECK_FALSE(store.Load());
    CHECK(store.Remove()); // already gone is fine
}
#else
TEST_CASE("The refresh token goes in the Secret Service, when there is one")
{
    CredentialStore store("TankGame:test:" + RandomToken());
    if (!store.Available() || !store.Save("first-secret"))
    {
        MESSAGE("no Secret Service here: sign-ins last until the game closes");
        CHECK_FALSE(store.Load());
        return;
    }
    CHECK(store.Load() == "first-secret");
    CHECK(store.Remove());
    CHECK_FALSE(store.Load());
}
#endif

namespace
{

// A stand-in central service: one account, PKCE checked, one-use codes.
struct FakeCentral
{
    ix::HttpServer server{0, "127.0.0.1"};
    std::mutex mutex;
    std::string challenge, redirect, issuedCode, refresh = "refresh-1", access = "access-1";
    int tokenCalls = 0, signOuts = 0;
    bool codeUsed = false;

    static ix::HttpResponsePtr Reply(int status, const std::string& body)
    {
        ix::WebSocketHttpHeaders headers;
        headers["Content-Type"] = "application/json";
        return std::make_shared<ix::HttpResponse>(status, status == 200 ? "OK" : "Error", ix::HttpErrorCode::Ok,
                                                  headers, body);
    }

    FakeCentral()
    {
        ix::initNetSystem(); // Windows sockets, before anything listens
        server.setOnConnectionCallback(
            [this](ix::HttpRequestPtr r, std::shared_ptr<ix::ConnectionState>)
            {
                const std::lock_guard lock(mutex);
                if (r->uri == "/auth/providers")
                {
                    return Reply(200, R"({"providers":["fake","github"]})");
                }
                if (r->uri.starts_with("/auth/start"))
                {
                    auto q = ParseQuery(r->uri);
                    challenge = q["code_challenge"];
                    redirect = q["redirect_uri"];
                    issuedCode = "code-" + RandomToken();
                    return Reply(302, "");
                }
                if (r->uri == "/auth/token" && r->method == "POST")
                {
                    ++tokenCalls;
                    auto form = ParseQuery("?" + r->body);
                    const bool good =
                        (form["grant_type"] == "authorization_code" && form["code"] == issuedCode && !codeUsed &&
                         form["redirect_uri"] == redirect && PkceChallenge(form["code_verifier"]) == challenge) ||
                        (form["grant_type"] == "refresh_token" && form["refresh_token"] == refresh);
                    if (form["grant_type"] == "authorization_code")
                    {
                        codeUsed = true;
                    }
                    if (!good)
                    {
                        return Reply(400, R"({"error":"invalid_grant"})");
                    }
                    refresh = "refresh-" + std::to_string(tokenCalls + 1);
                    access = "access-" + std::to_string(tokenCalls + 1);
                    return Reply(200, nlohmann::json{{"access_token", access},
                                                     {"refresh_token", refresh},
                                                     {"expires_in", 900},
                                                     {"token_type", "Bearer"}}
                                          .dump());
                }
                if (r->uri == "/me")
                {
                    const auto auth = r->headers.find("Authorization");
                    if (auth == r->headers.end() || auth->second != "Bearer " + access)
                    {
                        return Reply(401, R"({"error":"invalid_token"})");
                    }
                    return Reply(200, R"({"id":42,"display_name":"Tester"})");
                }
                if (r->uri == "/auth/sign-out")
                {
                    ++signOuts;
                    refresh.clear();
                    return Reply(204, "");
                }
                return Reply(404, "{}");
            });
        const auto [listening, why] = server.listen();
        REQUIRE_MESSAGE(listening, why);
        server.start();
    }
    ~FakeCentral()
    {
        server.stop();
    }
    [[nodiscard]] std::string Url()
    {
        return "http://127.0.0.1:" + std::to_string(server.getPort());
    }
};

// Collects events until one of `kind` or a failure (or 10 s pass).
std::vector<CentralEvent> WaitFor(CentralClient& client, CentralEvent::Kind kind)
{
    std::vector<CentralEvent> all;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline)
    {
        for (auto& e : client.Poll())
        {
            all.push_back(std::move(e));
            if (all.back().kind == kind || all.back().kind == CentralEvent::Kind::FAILED)
            {
                return all;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return all;
}

// The player's browser: opens /auth/start on the service (which notes the
// challenge), then lands on the game's loopback address with a code. `tamper`
// may change where it lands. Its threads are joined before the service goes.
struct Browser
{
    std::vector<std::thread> threads;
    ~Browser()
    {
        for (auto& t : threads)
        {
            t.join();
        }
    }

    CentralClient::OpenUrl Open(FakeCentral& central, std::function<std::string(std::string)> tamper = {})
    {
        return [this, &central, tamper](const std::string& url)
        {
            threads.emplace_back(
                [&central, url, tamper]
                {
                    ix::HttpClient http;
                    auto args = http.createRequest();
                    args->followRedirects = false;
                    args->connectTimeout = 5;
                    args->transferTimeout = 5;
                    http.get(url, args);
                    const auto q = ParseQuery(url);
                    std::string landing;
                    {
                        const std::lock_guard lock(central.mutex);
                        landing = q.at("redirect_uri") + "?code=" + UrlEncode(central.issuedCode) +
                                  "&state=" + UrlEncode(q.at("state"));
                    }
                    if (tamper)
                    {
                        landing = tamper(landing);
                    }
                    http.get(landing, args);
                });
            return true;
        };
    }
};

} // namespace

TEST_CASE("Signing in: browser, loopback callback, PKCE, tokens, account, signing out")
{
    FakeCentral central;
    Browser browser;
    CentralClient::Config config;
    config.serviceUrl = central.Url();
    config.openUrl = browser.Open(central);
    config.rememberSession = false; // keep the test out of the real credential store
    CentralClient client(config);

    client.Start();
    auto events = WaitFor(client, CentralEvent::Kind::PROVIDERS);
    REQUIRE(!events.empty());
    REQUIRE_MESSAGE(events.back().kind == CentralEvent::Kind::PROVIDERS, events.back().text);
    CHECK(events.back().providers == std::vector<std::string>{"fake", "github"});

    client.SignIn("fake");
    events = WaitFor(client, CentralEvent::Kind::SIGNED_IN);
    REQUIRE(!events.empty());
    REQUIRE(events.back().kind == CentralEvent::Kind::SIGNED_IN);
    CHECK(events.front().kind == CentralEvent::Kind::WAITING);
    CHECK(events.back().account.id == 42);
    CHECK(events.back().account.displayName == "Tester");
    CHECK(client.SignedIn());
    CHECK(central.redirect.starts_with("http://127.0.0.1:"));
    CHECK(central.redirect.ends_with("/callback"));

    client.SignOut();
    events = WaitFor(client, CentralEvent::Kind::SIGNED_OUT);
    REQUIRE(!events.empty());
    CHECK(events.back().kind == CentralEvent::Kind::SIGNED_OUT);
    CHECK(central.signOuts == 1);
    CHECK_FALSE(client.SignedIn());
}

TEST_CASE("Signing in refuses a callback with someone else's state, or an error")
{
    FakeCentral central;
    Browser browser;
    CentralClient::Config config;
    config.serviceUrl = central.Url();
    config.rememberSession = false;

    SUBCASE("another state")
    {
        config.openUrl = browser.Open(central,
                                      [](std::string landing)
                                      {
                                          return landing.substr(0, landing.find("&state=")) + "&state=" + RandomToken();
                                      });
        CentralClient client(config);
        client.SignIn("fake");
        const auto events = WaitFor(client, CentralEvent::Kind::SIGNED_IN);
        REQUIRE(!events.empty());
        CHECK(events.back().kind == CentralEvent::Kind::FAILED);
        CHECK(central.tokenCalls == 0); // the code was never sent
        CHECK_FALSE(client.SignedIn());
    }
    SUBCASE("the provider said no")
    {
        config.openUrl = browser.Open(central,
                                      [](std::string landing)
                                      {
                                          return landing.substr(0, landing.find("?code=")) + "?error=access_denied" +
                                                 landing.substr(landing.find("&state="));
                                      });
        CentralClient client(config);
        client.SignIn("fake");
        const auto events = WaitFor(client, CentralEvent::Kind::SIGNED_IN);
        REQUIRE(!events.empty());
        CHECK(events.back().kind == CentralEvent::Kind::FAILED);
        CHECK(events.back().text == "Sign-in was cancelled at the provider");
    }
    SUBCASE("nobody comes back in time")
    {
        config.openUrl = [](const std::string&)
        {
            return true;
        };
        config.signInTimeoutSeconds = 0.3;
        CentralClient client(config);
        client.SignIn("fake");
        const auto events = WaitFor(client, CentralEvent::Kind::SIGNED_IN);
        REQUIRE(!events.empty());
        CHECK(events.back().text == "Sign-in timed out");
    }
    SUBCASE("cancelled")
    {
        config.openUrl = [](const std::string&)
        {
            return true;
        };
        CentralClient client(config);
        client.SignIn("fake");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        client.CancelSignIn();
        const auto events = WaitFor(client, CentralEvent::Kind::SIGNED_IN);
        REQUIRE(!events.empty());
        CHECK(events.back().text == "Sign-in cancelled");
    }
}

TEST_CASE("A central service that can't be reached is reported, not waited on")
{
    CentralClient::Config config;
    config.serviceUrl = "http://127.0.0.1:1";
    config.rememberSession = false;
    CentralClient client(config);
    client.Start();
    const auto events = WaitFor(client, CentralEvent::Kind::PROVIDERS);
    REQUIRE(!events.empty());
    CHECK(events.back().kind == CentralEvent::Kind::FAILED);
}

TEST_CASE("The game server's link to the account service survives whatever players name things")
{
    ix::initNetSystem();
    ix::HttpServer service{0, "127.0.0.1"};
    std::mutex mutex;
    std::vector<std::string> beats;
    service.setOnConnectionCallback(
        [&](ix::HttpRequestPtr r, std::shared_ptr<ix::ConnectionState>)
        {
            if (r->uri == "/servers/heartbeat")
            {
                const std::lock_guard lock(mutex);
                beats.push_back(r->body);
            }
            return FakeCentral::Reply(200, R"({"status":"listed","keys":[]})");
        });
    const auto [listening, why] = service.listen();
    REQUIRE_MESSAGE(listening, why);
    service.start();
    {
        ServerCentral::Config config;
        config.serviceUrl = "http://127.0.0.1:" + std::to_string(service.getPort());
        config.identity = tg::net::MakeIdentity();
        config.name = "Broken \xc3 name";
        config.heartbeatSeconds = 0.05;
        ServerCentral link(config);
        ServerFigures figures;
        RoomFigures room;
        room.name = "\xff\xfe";
        figures.rooms.push_back(room);
        link.SetFigures(figures);
        link.Start();
        const auto enough = [&]
        {
            const std::lock_guard lock(mutex);
            return beats.size() >= 3;
        };
        for (int i = 0; i < 1000 && !enough(); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        REQUIRE(enough());
    }
    service.stop();
    for (const std::string& body : beats)
    {
        CHECK(nlohmann::json::accept(body));
    }
}

TEST_CASE("A game server that starts before the account service gets its ticket keys soon after")
{
    ix::initNetSystem();
    ix::HttpServer service{0, "127.0.0.1"};
    std::atomic<int> asked{0};
    service.setOnConnectionCallback(
        [&](ix::HttpRequestPtr r, std::shared_ptr<ix::ConnectionState>)
        {
            if (r->uri == "/tickets/keys")
            {
                return ++asked <= 2 ? FakeCentral::Reply(502, "")
                                    : FakeCentral::Reply(200, R"({"keys":[{"id":7,"public_key":")" +
                                                                  std::string(64, 'a') + R"("}]})");
            }
            return FakeCentral::Reply(200, R"({"status":"listed"})");
        });
    const auto [listening, why] = service.listen();
    REQUIRE_MESSAGE(listening, why);
    service.start();
    {
        ServerCentral::Config config;
        config.serviceUrl = "http://127.0.0.1:" + std::to_string(service.getPort());
        config.identity = tg::net::MakeIdentity();
        config.name = "Early";
        config.keysRetrySeconds = 0.05; // keysSeconds stays at five minutes
        ServerCentral link(config);
        link.Start();
        std::optional<std::map<std::uint32_t, tg::net::PublicKey>> keys;
        for (int i = 0; i < 1000 && !keys; ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            keys = link.TakeKeys();
        }
        REQUIRE(keys);
        CHECK(keys->count(7) == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(asked == 3); // and then it leaves the service alone
    }
    service.stop();
}

TEST_CASE("The server list marks servers on the central service's host")
{
    ix::initNetSystem();
    ix::HttpServer service(0, "127.0.0.1");
    service.setOnConnectionCallback(
        [](ix::HttpRequestPtr, std::shared_ptr<ix::ConnectionState>)
        {
            const std::string key(64, 'a');
            nlohmann::json list = {{"servers", nlohmann::json::array()}};
            for (const char* address : {"203.0.113.7", "127.0.0.1"})
            {
                list["servers"].push_back(
                    {{"id", 1}, {"name", address}, {"address", address}, {"port", 27650}, {"public_key", key}});
            }
            return FakeCentral::Reply(200, list.dump());
        });
    const auto [listening, why] = service.listen();
    REQUIRE_MESSAGE(listening, why);
    service.start();
    std::vector<ListedServer> servers;
    {
        CentralClient::Config config;
        config.serviceUrl = "http://localhost:" + std::to_string(service.getPort()); // by name, listed by address
        config.rememberSession = false;
        CentralClient client(config);
        client.ListServers();
        for (int i = 0; i < 1000 && servers.empty(); ++i)
        {
            for (CentralEvent& e : client.Poll())
            {
                servers = std::move(e.servers);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    service.stop();
    REQUIRE(servers.size() == 2);
    CHECK_FALSE(servers[0].withService);
    CHECK(servers[1].withService);
    CHECK(QuickplayServer(servers) == &servers[1]);
}
