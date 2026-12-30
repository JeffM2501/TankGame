#pragma once

// A game server's link to the central service (Phase 9 milestone 4): it
// applies with its key at every start (printing a claim code for its owner
// the first time), sends signed heartbeats that keep it in the server list,
// and fetches the keys join tickets are signed with. Milestone 6 adds match
// results (signed, retried for a while) and players' rank tiers, which come
// back in heartbeat replies. Milestone 7 adds players' reports (sent like
// results) and the mutes and bans of players here, also in heartbeat
// replies. docs/CENTRAL_SERVICES.md,
// "Game servers", has the flow; services/central has the other side.
//
// Everything runs on one worker thread; the game loop hands it the latest
// figures and results and takes the keys and tiers.

#include "net/Secure.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace tg::online
{

class ServiceHttp;

struct RoomFigures
{
    std::string name, map, mode;
    int players = 0, maxPlayers = 0;
};
struct ServerFigures
{
    int players = 0, maxPlayers = 0;
    std::vector<RoomFigures> rooms;
    std::vector<std::int64_t> accounts; // the signed-in players: the reply has their rank tiers
};

class ServerCentral
{
public:
    struct Config
    {
        std::string serviceUrl; // checked with CheckServiceUrl()
        std::string caFile;     // empty: the system's
        net::ServerIdentity identity;
        std::string name; // as listed
        std::string host; // where players reach it; empty: the address the service sees
        std::uint16_t port = 0;
        std::string webUrl; // where browser players reach it (wss://...); empty: they can't
        double heartbeatSeconds = 30.0;
        double keysSeconds = 300.0;
        double keysRetrySeconds = 5.0; // after a failure: players can't join without the keys
    };

    explicit ServerCentral(Config config);
    ~ServerCentral();
    ServerCentral(const ServerCentral&) = delete;
    ServerCentral& operator=(const ServerCentral&) = delete;

    void Start();
    // The latest figures for the next heartbeat (game loop).
    void SetFigures(ServerFigures figures);
    // Fetch the ticket keys soon (a ticket named one we don't have).
    void WantKeys();
    // New ticket keys, when they changed since the last call.
    [[nodiscard]] std::optional<std::map<std::uint32_t, net::PublicKey>> TakeKeys();
    // A finished match (JSON, game::MatchReportJson), sent signed; retried
    // while the service can't be reached, for up to ten minutes.
    void ReportResult(std::string body);
    // A player's report (JSON, game::PlayerReportJson), sent and retried like results.
    void ReportPlayer(std::string body);
    // The "sanctions" object (JSON; game::ParseSanctions reads it) from the
    // latest heartbeat reply, if new.
    [[nodiscard]] std::optional<std::string> TakeSanctions()
    {
        const std::lock_guard lock(m_mutex);
        return std::exchange(m_sanctions, std::nullopt);
    }
    // The players' rank tiers from the latest heartbeat reply, if new.
    [[nodiscard]] std::optional<std::map<std::int64_t, std::uint8_t>> TakeTiers()
    {
        const std::lock_guard lock(m_mutex);
        return std::exchange(m_tiers, std::nullopt);
    }
    // Whether the service lists this server (approved, address proved, heard from).
    [[nodiscard]] bool Listed() const
    {
        return m_listed;
    }
    // The claim code from the last application, if the service gave one.
    [[nodiscard]] std::string ClaimCode()
    {
        const std::lock_guard lock(m_mutex);
        return m_claimCode;
    }
    // The current season ("2026-Q4") from the last heartbeat reply, or empty.
    [[nodiscard]] std::string Season()
    {
        const std::lock_guard lock(m_mutex);
        return m_season;
    }

    // Signs a request as Servers.cs checks it (exposed for tests).
    [[nodiscard]] static std::string SignRequest(const net::ServerIdentity& identity, const std::string& method,
                                                 const std::string& path, long long timeMs, const std::string& body);

private:
    void Run();
    bool Apply();
    void Heartbeat();
    bool FetchKeys();
    void SendResults();
    long long NextTime();

    void Queue(const char* path, std::string body);
    struct PendingResult
    {
        const char* path = ""; // /servers/results or /servers/reports
        std::string body;
        std::chrono::steady_clock::time_point first, next;
    };

    Config m_config;
    std::string m_keyHex;
    std::unique_ptr<ServiceHttp> m_http;
    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_quit = false;
    bool m_keysWanted = true;
    ServerFigures m_figures;
    bool m_beatSoon = false;                  // the signed-in players changed: their tiers are wanted
    std::vector<std::int64_t> m_beatAccounts; // as last sent
    std::deque<PendingResult> m_results;
    std::optional<std::map<std::int64_t, std::uint8_t>> m_tiers;
    std::optional<std::string> m_sanctions;
    std::optional<std::map<std::uint32_t, net::PublicKey>> m_newKeys;
    std::map<std::uint32_t, net::PublicKey> m_keys; // worker thread
    std::string m_lastStatus;                       // worker thread: logged when it changes
    std::string m_claimCode;
    std::string m_season;
    long long m_lastTime = 0;
    std::atomic<bool> m_listed{false};
};

} // namespace tg::online
