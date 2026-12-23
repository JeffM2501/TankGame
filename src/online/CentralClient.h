#pragma once

// Talks to the central service (services/central): signing in through the
// player's browser, staying signed in with the refresh token kept in the
// OS credential store, and signing out. docs/CENTRAL_SERVICES.md, "Signing
// in", describes the flow.
//
// All HTTPS runs on one worker thread (mbedTLS is built without threading),
// so nothing here blocks the game; results arrive through poll().

#include "net/Secure.h"
#include "online/CredentialStore.h"
#include "online/ServerCentral.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace ix {
struct HttpResponse;
}

namespace tg::online {

class ServiceHttp;

struct Account {
    std::int64_t id = 0;
    std::string displayName;
};

// A server in the central service's list.
struct ListedServer {
    std::int64_t id = 0;
    std::string name, address;
    std::uint16_t port = 0;
    net::PublicKey key{};
    bool official = false;
    int players = 0, maxPlayers = 0;
    std::vector<RoomFigures> rooms;
};

// What joining a server needs: where it is, the key it must prove, and the
// ticket that tells it who the player is (bound to one connection key).
struct JoinTicket {
    std::int64_t serverId = 0;
    std::string name, address;
    std::uint16_t port = 0;
    net::PublicKey key{};
    std::vector<std::uint8_t> ticket;
};

struct CentralEvent {
    enum class Kind {
        Providers,  // providers: what the service offers
        Waiting,    // text: the browser is open, waiting for the player
        SignedIn,   // account
        SignedOut,  // text: why, if not asked for
        Failed,     // text: what went wrong
        Servers,    // servers: the server list
        Ticket,     // ticket: for join()
        JoinFailed, // text: why join() got no ticket
        Claimed,    // text: what claimServer() did
    };
    Kind kind = Kind::Failed;
    std::string text;
    std::vector<std::string> providers;
    Account account;
    std::vector<ListedServer> servers = {};
    JoinTicket ticket = {};
};

class CentralClient {
public:
    using OpenUrl = std::function<bool(const std::string& url)>;

    struct Config {
        std::string serviceUrl;            // checked with checkServiceUrl()
        std::string caFile;                // empty: the system's trusted certificates
        OpenUrl openUrl;                   // opens the player's browser
        double signInTimeoutSeconds = 300; // waiting for the browser
        bool rememberSession = true;       // keep the refresh token in the credential store
    };

    explicit CentralClient(Config config);
    ~CentralClient();
    CentralClient(const CentralClient&) = delete;
    CentralClient& operator=(const CentralClient&) = delete;

    // Asks for the providers and resumes a saved session, if any.
    void start();
    void signIn(const std::string& provider);
    void cancelSignIn();
    void signOut();
    // The server list (no sign-in needed).
    void listServers();
    // A join ticket for a listed server (by id) or one named by address
    // ("host[:port]"), bound to the connection key the client will use.
    void join(std::int64_t serverId, const net::PublicKey& connectionKey);
    void join(const std::string& address, const net::PublicKey& connectionKey);
    // Claims a game server for this account with the code it printed.
    void claimServer(const std::string& code);
    [[nodiscard]] std::vector<CentralEvent> poll();

    [[nodiscard]] bool signedIn() const { return m_signedIn; }
    [[nodiscard]] bool busy() const { return m_busy; }
    [[nodiscard]] const std::string& serviceUrl() const { return m_config.serviceUrl; }

private:
    void post(std::function<void()> job);
    void run();
    void emit(CentralEvent event);

    // Worker thread only.
    void doProviders();
    void doResume();
    void doSignIn(const std::string& provider);
    void doSignOut();
    bool takeTokens(const std::string& body, std::string* error);
    bool fetchAccount(std::string* error);
    void forget();
    void doListServers();
    void doJoin(std::int64_t serverId, const std::string& address, const net::PublicKey& connectionKey);
    void doClaim(const std::string& code);
    // A JSON POST with the access token, refreshing it once if it has expired.
    std::shared_ptr<ix::HttpResponse> postAuthorized(const std::string& path, const std::string& body);

    Config m_config;
    CredentialStore m_store;
    std::unique_ptr<ServiceHttp> m_http;
    std::string m_accessToken, m_refreshToken; // worker thread only

    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<std::function<void()>> m_jobs;
    std::vector<CentralEvent> m_events;
    bool m_quit = false;
    std::atomic<bool> m_cancel{false};
    std::atomic<bool> m_signedIn{false};
    std::atomic<bool> m_busy{false};
};

} // namespace tg::online
