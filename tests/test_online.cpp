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

#include <chrono>
#include <mutex>
#include <thread>

using namespace tg::online;

TEST_CASE("PKCE, state and encoding helpers")
{
    // Checked against Python's hashlib and base64.urlsafe_b64encode.
    CHECK(pkceChallenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r7wW1gFWFOEjXk") == "bwWFMyPfdG9qreDhH2lmftFx_dFeLDalzcT1gb_j68g");
    const std::string a = randomToken(), b = randomToken();
    CHECK(a.size() == 43);
    CHECK(a != b);
    CHECK(a.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") == std::string::npos);

    CHECK(urlEncode("a b&c=d/é") == "a%20b%26c%3Dd%2F%C3%A9");
    CHECK(formBody({{"b", "2 3"}, {"a", "1"}}) == "a=1&b=2%203");
    const auto q = parseQuery("/callback?code=abc%2Bdef&state=x+y&state=second&empty=&=skip#frag");
    CHECK(q.at("code") == "abc+def");
    CHECK(q.at("state") == "x y"); // the first one counts
    CHECK(q.at("empty").empty());
    CHECK(q.size() == 3);
    CHECK(parseQuery("/callback").empty());
}

TEST_CASE("Only https reaches a central service elsewhere")
{
    std::string error;
    CHECK(checkServiceUrl("https://central.example.org/", &error) == "https://central.example.org");
    CHECK(checkServiceUrl("https://central.example.org:8443", &error) == "https://central.example.org:8443");
    CHECK(checkServiceUrl("http://127.0.0.1:5080", &error) == "http://127.0.0.1:5080");
    CHECK(checkServiceUrl("http://localhost:5080", &error));
    CHECK(checkServiceUrl("http://[::1]:5080", &error));
    CHECK_FALSE(checkServiceUrl("http://central.example.org", &error));
    CHECK_FALSE(checkServiceUrl("http://127.0.0.1.example.org", &error));
    CHECK_FALSE(checkServiceUrl("ftp://central.example.org", &error));
    CHECK_FALSE(checkServiceUrl("https://user@central.example.org", &error));
    CHECK_FALSE(checkServiceUrl("https://central.example.org/path", &error));
    CHECK_FALSE(checkServiceUrl("https://", &error));
    CHECK_FALSE(checkServiceUrl("", &error));
}

#ifdef _WIN32
TEST_CASE("The refresh token goes in Windows Credential Manager")
{
    CredentialStore store("TankGame:test:" + randomToken());
    REQUIRE(store.available());
    CHECK_FALSE(store.load());
    REQUIRE(store.save("first-secret"));
    CHECK(store.load() == "first-secret");
    REQUIRE(store.save("second-secret")); // replaced, not added
    CHECK(store.load() == "second-secret");
    CHECK(store.remove());
    CHECK_FALSE(store.load());
    CHECK(store.remove()); // already gone is fine
}
#else
TEST_CASE("The refresh token goes in the Secret Service, when there is one")
{
    CredentialStore store("TankGame:test:" + randomToken());
    if (!store.available() || !store.save("first-secret")) {
        MESSAGE("no Secret Service here: sign-ins last until the game closes");
        CHECK_FALSE(store.load());
        return;
    }
    CHECK(store.load() == "first-secret");
    CHECK(store.remove());
    CHECK_FALSE(store.load());
}
#endif

namespace {

// A stand-in central service: one account, PKCE checked, one-use codes.
struct FakeCentral {
    ix::HttpServer server{0, "127.0.0.1"};
    std::mutex mutex;
    std::string challenge, redirect, issuedCode, refresh = "refresh-1", access = "access-1";
    int tokenCalls = 0, signOuts = 0;
    bool codeUsed = false;

    static ix::HttpResponsePtr reply(int status, const std::string& body)
    {
        ix::WebSocketHttpHeaders headers;
        headers["Content-Type"] = "application/json";
        return std::make_shared<ix::HttpResponse>(status, status == 200 ? "OK" : "Error", ix::HttpErrorCode::Ok,
                                                  headers, body);
    }

    FakeCentral()
    {
        ix::initNetSystem(); // Windows sockets, before anything listens
        server.setOnConnectionCallback([this](ix::HttpRequestPtr r, std::shared_ptr<ix::ConnectionState>) {
            const std::lock_guard lock(mutex);
            if (r->uri == "/auth/providers")
                return reply(200, R"({"providers":["fake","github"]})");
            if (r->uri.starts_with("/auth/start")) {
                auto q = parseQuery(r->uri);
                challenge = q["code_challenge"];
                redirect = q["redirect_uri"];
                issuedCode = "code-" + randomToken();
                return reply(302, "");
            }
            if (r->uri == "/auth/token" && r->method == "POST") {
                ++tokenCalls;
                auto form = parseQuery("?" + r->body);
                const bool good =
                    (form["grant_type"] == "authorization_code" && form["code"] == issuedCode && !codeUsed &&
                     form["redirect_uri"] == redirect && pkceChallenge(form["code_verifier"]) == challenge) ||
                    (form["grant_type"] == "refresh_token" && form["refresh_token"] == refresh);
                if (form["grant_type"] == "authorization_code")
                    codeUsed = true;
                if (!good)
                    return reply(400, R"({"error":"invalid_grant"})");
                refresh = "refresh-" + std::to_string(tokenCalls + 1);
                access = "access-" + std::to_string(tokenCalls + 1);
                return reply(200, nlohmann::json{{"access_token", access}, {"refresh_token", refresh},
                                                 {"expires_in", 900}, {"token_type", "Bearer"}}.dump());
            }
            if (r->uri == "/me") {
                const auto auth = r->headers.find("Authorization");
                if (auth == r->headers.end() || auth->second != "Bearer " + access)
                    return reply(401, R"({"error":"invalid_token"})");
                return reply(200, R"({"id":42,"display_name":"Tester"})");
            }
            if (r->uri == "/auth/sign-out") {
                ++signOuts;
                refresh.clear();
                return reply(204, "");
            }
            return reply(404, "{}");
        });
        const auto [listening, why] = server.listen();
        REQUIRE_MESSAGE(listening, why);
        server.start();
    }
    ~FakeCentral() { server.stop(); }
    [[nodiscard]] std::string url() { return "http://127.0.0.1:" + std::to_string(server.getPort()); }
};

// Collects events until one of `kind` or a failure (or 10 s pass).
std::vector<CentralEvent> waitFor(CentralClient& client, CentralEvent::Kind kind)
{
    std::vector<CentralEvent> all;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        for (auto& e : client.poll()) {
            all.push_back(std::move(e));
            if (all.back().kind == kind || all.back().kind == CentralEvent::Kind::Failed)
                return all;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return all;
}

// The player's browser: opens /auth/start on the service (which notes the
// challenge), then lands on the game's loopback address with a code. `tamper`
// may change where it lands. Its threads are joined before the service goes.
struct Browser {
    std::vector<std::thread> threads;
    ~Browser()
    {
        for (auto& t : threads)
            t.join();
    }

    CentralClient::OpenUrl open(FakeCentral& central, std::function<std::string(std::string)> tamper = {})
    {
        return [this, &central, tamper](const std::string& url) {
            threads.emplace_back([&central, url, tamper] {
                ix::HttpClient http;
                auto args = http.createRequest();
                args->followRedirects = false;
                args->connectTimeout = 5;
                args->transferTimeout = 5;
                http.get(url, args);
                const auto q = parseQuery(url);
                std::string landing;
                {
                    const std::lock_guard lock(central.mutex);
                    landing = q.at("redirect_uri") + "?code=" + urlEncode(central.issuedCode) +
                              "&state=" + urlEncode(q.at("state"));
                }
                if (tamper)
                    landing = tamper(landing);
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
    config.serviceUrl = central.url();
    config.openUrl = browser.open(central);
    config.rememberSession = false; // keep the test out of the real credential store
    CentralClient client(config);

    client.start();
    auto events = waitFor(client, CentralEvent::Kind::Providers);
    REQUIRE(!events.empty());
    REQUIRE_MESSAGE(events.back().kind == CentralEvent::Kind::Providers, events.back().text);
    CHECK(events.back().providers == std::vector<std::string>{"fake", "github"});

    client.signIn("fake");
    events = waitFor(client, CentralEvent::Kind::SignedIn);
    REQUIRE(!events.empty());
    REQUIRE(events.back().kind == CentralEvent::Kind::SignedIn);
    CHECK(events.front().kind == CentralEvent::Kind::Waiting);
    CHECK(events.back().account.id == 42);
    CHECK(events.back().account.displayName == "Tester");
    CHECK(client.signedIn());
    CHECK(central.redirect.starts_with("http://127.0.0.1:"));
    CHECK(central.redirect.ends_with("/callback"));

    client.signOut();
    events = waitFor(client, CentralEvent::Kind::SignedOut);
    REQUIRE(!events.empty());
    CHECK(events.back().kind == CentralEvent::Kind::SignedOut);
    CHECK(central.signOuts == 1);
    CHECK_FALSE(client.signedIn());
}

TEST_CASE("Signing in refuses a callback with someone else's state, or an error")
{
    FakeCentral central;
    Browser browser;
    CentralClient::Config config;
    config.serviceUrl = central.url();
    config.rememberSession = false;

    SUBCASE("another state")
    {
        config.openUrl = browser.open(central, [](std::string landing) {
            return landing.substr(0, landing.find("&state=")) + "&state=" + randomToken();
        });
        CentralClient client(config);
        client.signIn("fake");
        const auto events = waitFor(client, CentralEvent::Kind::SignedIn);
        REQUIRE(!events.empty());
        CHECK(events.back().kind == CentralEvent::Kind::Failed);
        CHECK(central.tokenCalls == 0); // the code was never sent
        CHECK_FALSE(client.signedIn());
    }
    SUBCASE("the provider said no")
    {
        config.openUrl = browser.open(central, [](std::string landing) {
            return landing.substr(0, landing.find("?code=")) + "?error=access_denied" +
                   landing.substr(landing.find("&state="));
        });
        CentralClient client(config);
        client.signIn("fake");
        const auto events = waitFor(client, CentralEvent::Kind::SignedIn);
        REQUIRE(!events.empty());
        CHECK(events.back().kind == CentralEvent::Kind::Failed);
        CHECK(events.back().text == "Sign-in was cancelled at the provider");
    }
    SUBCASE("nobody comes back in time")
    {
        config.openUrl = [](const std::string&) { return true; };
        config.signInTimeoutSeconds = 0.3;
        CentralClient client(config);
        client.signIn("fake");
        const auto events = waitFor(client, CentralEvent::Kind::SignedIn);
        REQUIRE(!events.empty());
        CHECK(events.back().text == "Sign-in timed out");
    }
    SUBCASE("cancelled")
    {
        config.openUrl = [](const std::string&) { return true; };
        CentralClient client(config);
        client.signIn("fake");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        client.cancelSignIn();
        const auto events = waitFor(client, CentralEvent::Kind::SignedIn);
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
    client.start();
    const auto events = waitFor(client, CentralEvent::Kind::Providers);
    REQUIRE(!events.empty());
    CHECK(events.back().kind == CentralEvent::Kind::Failed);
}

TEST_CASE("The game server's link to the account service survives whatever players name things")
{
    ix::initNetSystem();
    ix::HttpServer service{0, "127.0.0.1"};
    std::mutex mutex;
    std::vector<std::string> beats;
    service.setOnConnectionCallback([&](ix::HttpRequestPtr r, std::shared_ptr<ix::ConnectionState>) {
        if (r->uri == "/servers/heartbeat") {
            const std::lock_guard lock(mutex);
            beats.push_back(r->body);
        }
        return FakeCentral::reply(200, R"({"status":"listed","keys":[]})");
    });
    const auto [listening, why] = service.listen();
    REQUIRE_MESSAGE(listening, why);
    service.start();
    {
        ServerCentral::Config config;
        config.serviceUrl = "http://127.0.0.1:" + std::to_string(service.getPort());
        config.identity = tg::net::makeIdentity();
        config.name = "Broken \xc3 name";
        config.heartbeatSeconds = 0.05;
        ServerCentral link(config);
        ServerFigures figures;
        RoomFigures room;
        room.name = "\xff\xfe";
        figures.rooms.push_back(room);
        link.setFigures(figures);
        link.start();
        const auto enough = [&] {
            const std::lock_guard lock(mutex);
            return beats.size() >= 3;
        };
        for (int i = 0; i < 1000 && !enough(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        REQUIRE(enough());
    }
    service.stop();
    for (const std::string& body : beats)
        CHECK(nlohmann::json::accept(body));
}
