#pragma once

// Talks to the central service (services/central): signing in through the
// player's browser, staying signed in with the refresh token kept in the
// OS credential store, and signing out. docs/CENTRAL_SERVICES.md, "Signing
// in", describes the flow.
//
// Signed in, it also keeps the friends WebSocket open (presence and friends
// chat) and manages friends, requests and blocks.
//
// The browser version has the same calls and events (web/CentralClientWeb.cpp):
// its page is on the service's own address, the refresh token is in a cookie
// no script can read, and answers are waited for between frames.
//
// On desktop, HTTPS runs on one worker thread and the WebSocket on its own, so nothing
// here blocks the game; results arrive through Poll().

#include "net/Secure.h"
#include "online/CredentialStore.h"
#include "online/ServerCentral.h"

#include <atomic>
#include <chrono>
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

namespace ix
{
struct HttpResponse;
class WebSocket;
} // namespace ix

namespace tg::online
{

class ServiceHttp;
struct Reply;

struct Account
{
    std::int64_t id = 0;
    std::string displayName;
};

// A server in the central service's list.
struct ListedServer
{
    std::int64_t id = 0;
    std::string name, address;
    std::uint16_t port = 0;
    net::PublicKey key{};
    std::string webUrl; // where browsers reach it (wss://...); empty: they can't
    bool official = false;
    bool withService = false; // on the central service's own host
    int players = 0, maxPlayers = 0;
    std::vector<RoomFigures> rooms;
};

// The server Quickplay joins: one on the central service's own host. Of
// several, one with room, then an official one, then the busiest. Null if none.
[[nodiscard]] const ListedServer* QuickplayServer(const std::vector<ListedServer>& servers);

// Season stats and leaderboards (Phase 9 milestone 6). Tiers are "unranked",
// "bronze", "silver", "gold", "platinum" or "diamond".
struct SeasonStats
{
    std::string season, tier = "unranked";
    int rating = 1000, peak = 1000;
    std::optional<long long> place; // on the leaderboard, once ranked
    int matches = 0, wins = 0, losses = 0, draws = 0, kills = 0, deaths = 0, captures = 0;
    long long score = 0;
    int minutes = 0;
    int placementLeft = 0; // matches still to play before being ranked
};
struct LeaderRow
{
    long long place = 0;
    std::int64_t id = 0;
    std::string name, tier;
    int rating = 0, matches = 0, wins = 0;
};
struct StatsView
{
    std::string current;              // this season
    long long currentEnds = 0;        // unix seconds
    std::vector<std::string> seasons; // with results, newest first
    std::string season;               // the one shown
    std::optional<SeasonStats> mine;  // when signed in
    long long ranked = 0;             // players on the leaderboard
    std::vector<LeaderRow> leaders;   // its top
};

// What joining a server needs: where it is, the key it must prove, and the
// ticket that tells it who the player is (bound to one connection key).
struct JoinTicket
{
    std::int64_t serverId = 0;
    std::string name, address;
    std::uint16_t port = 0;
    net::PublicKey key{};
    std::string webUrl; // as in ListedServer
    std::vector<std::uint8_t> ticket;
};

// A friend and where they are (as they let friends see).
struct FriendInfo
{
    std::int64_t id = 0;
    std::string name;
    bool online = false;
    std::int64_t serverId = 0; // a listed server, or 0
    std::string serverName;
    bool inGame = false; // false: in the menus
    std::string room;
};

struct Person
{
    std::int64_t id = 0;
    std::string name;
};

struct FriendLists
{
    std::vector<FriendInfo> friends;
    std::vector<Person> incoming, outgoing, blocked;
    bool appearOffline = false;
};

struct FriendChatLine
{
    std::int64_t with = 0; // the friend
    std::string name;      // theirs
    std::string text;
    bool outgoing = false; // we sent it
};

struct CentralEvent
{
    enum class Kind
    {
        PROVIDERS,           // providers: what the service offers
        WAITING,             // text: the browser is open, waiting for the player
        SIGNED_IN,           // account
        SIGNED_OUT,          // text: why, if not asked for
        FAILED,              // text: what went wrong
        SERVERS,             // servers: the server list
        TICKET,              // ticket: for Join()
        JOIN_FAILED,         // text: why Join() got no ticket
        CLAIMED,             // text: what ClaimServer() did
        FRIENDS,             // friends: the lists, fetched again
        PRESENCE,            // presence: one friend's
        FRIEND_CHAT,         // chat: a line from a friend, or ours as sent
        FRIEND_CHAT_REFUSED, // chat.with, text: why ("offline", "not_friends", "too_fast", "empty", "muted")
        FRIEND_NOTICE,       // text: what a friends action did (ok: it worked)
        SOCIAL,              // ok: the friends socket opened or closed
        STATS,               // stats: a season's leaderboard, and yours
        STATS_FAILED,        // text: why
    };
    Kind kind = Kind::FAILED;
    std::string text;
    std::vector<std::string> providers;
    Account account;
    std::vector<ListedServer> servers = {};
    JoinTicket ticket = {};
    FriendLists friends = {};
    FriendInfo presence = {};
    FriendChatLine chat = {};
    StatsView stats = {};
    bool ok = false;
};

class CentralClient
{
public:
    using OpenUrl = std::function<bool(const std::string& url)>;

    struct Config
    {
        std::string serviceUrl;            // checked with CheckServiceUrl()
        std::string caFile;                // empty: the system's trusted certificates
        OpenUrl openUrl;                   // opens the player's browser
        double signInTimeoutSeconds = 300; // waiting for the browser
        bool rememberSession = true;       // resume from, and keep the refresh token in, the credential store
    };

    explicit CentralClient(Config config);
    ~CentralClient();
    CentralClient(const CentralClient&) = delete;
    CentralClient& operator=(const CentralClient&) = delete;

    // Asks for the providers and resumes a saved session, if any.
    void Start();
    void SignIn(const std::string& provider);
    void CancelSignIn();
    void SignOut();
    // The server list (no sign-in needed).
    void ListServers();
    // A join ticket for a listed server (by id) or one named by address
    // ("host[:port]"), bound to the connection key the client will use.
    void Join(std::int64_t serverId, const net::PublicKey& connectionKey);
    void Join(const std::string& address, const net::PublicKey& connectionKey);
    // Claims a game server for this account with the code it printed.
    void ClaimServer(const std::string& code);

    // A season's stats (empty: the current one): the leaderboard's top 100,
    // and the player's own when signed in.
    void FetchStats(const std::string& season = "");

    // Friends (signed in). Each answers with a FriendNotice and new Friends.
    void RefreshFriends();
    void RequestFriend(const std::string& name);
    void AcceptFriend(std::int64_t id);
    void RemoveFriendRequest(std::int64_t id); // decline theirs or withdraw ours
    void Unfriend(std::int64_t id);
    void Block(const std::string& name);
    void Block(std::int64_t id);
    void Unblock(std::int64_t id);
    void SetAppearOffline(bool value);
    // Where the player is, for friends to see: a listed server (or 0), in a
    // game or in the menus, and the room.
    void SetWhere(std::int64_t serverId, bool inGame, const std::string& room);
    // False if the friends socket isn't open.
    bool SendFriendChat(std::int64_t to, const std::string& text);
    [[nodiscard]] bool SocialOpen() const
    {
        return m_socialOpen;
    }

    [[nodiscard]] std::vector<CentralEvent> Poll();

    [[nodiscard]] bool SignedIn() const
    {
        return m_signedIn;
    }
    [[nodiscard]] bool Busy() const
    {
        return m_busy;
    }
    [[nodiscard]] const std::string& ServiceUrl() const
    {
        return m_config.serviceUrl;
    }

private:
    void Post(std::function<void()> job);
    void Run();
    void Emit(CentralEvent event);

    // Worker thread only.
    void DoProviders();
    void DoResume();
    void DoSignIn(const std::string& provider);
    void DoSignOut();
    bool TakeTokens(const std::string& body, std::string* error);
    bool FetchAccount(std::string* error);
    void Forget();
    void DoListServers();
    void DoStats(const std::string& season);
    void DoJoin(std::int64_t serverId, const std::string& address, const net::PublicKey& connectionKey);
    void DoClaim(const std::string& code);
    // A JSON POST with the access token, refreshing it once if it has expired.
    std::shared_ptr<ix::HttpResponse> PostAuthorized(const std::string& path, const std::string& body);
    std::shared_ptr<ix::HttpResponse> RequestAuthorized(const std::string& verb, const std::string& path,
                                                        const std::string& body);
    // A new access token from the refresh token. False (signed out if it was refused) if not.
    bool RenewAccess();
    void DoFriends();
    void DoFriendAction(const std::string& verb, const std::string& path, const std::string& body,
                        const std::string& done);
    // The friends socket: opened once signed in, reopened after it drops.
    void StartSocial();
    void StopSocial();
    void OnSocialMessage(const std::string& text);

#ifdef __EMSCRIPTEN__
    // As RequestAuthorized and RenewAccess, but answering later.
    void Authorized(const std::string& verb, const std::string& path, const std::string& body,
                    std::function<void(const Reply&)> then);
    void Renew(std::function<void(bool)> then);
    void EnterAccount(const char* refused);
    void PollSignIn();
    void PollSocial();
#endif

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

    std::mutex m_socialMutex;                // m_social's lifetime and sends
    std::unique_ptr<ix::WebSocket> m_social; // created and destroyed on the worker
    std::atomic<bool> m_socialOpen{false};
    std::atomic<bool> m_socialRenew{false};                  // the socket was refused: renew the token first
    std::chrono::steady_clock::time_point m_socialRetryAt{}; // m_mutex; zero: none due
    std::atomic<int> m_socialFailures{0};                    // for the back-off
    std::string m_where;                                     // m_mutex: the last "where" message
};

} // namespace tg::online
