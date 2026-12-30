#include "online/ServerCentral.h"

#include "core/Log.h"
#include "online/Http.h"

#include <nlohmann/json.hpp>
#include <sodium.h>

#include <algorithm>
#include <charconv>
#include <chrono>

namespace tg::online
{

namespace
{

// Names in what we send come from players: a broken character is replaced
// rather than thrown about (dump()'s default).
std::string ToText(const nlohmann::json& body)
{
    return body.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::string Hex(const std::uint8_t* bytes, std::size_t size)
{
    std::string out(size * 2 + 1, '\0');
    sodium_bin2hex(out.data(), out.size(), bytes, size);
    out.pop_back();
    return out;
}

// What the service said, for the log: its error code, or the HTTP failure.
std::string ErrorOf(const ix::HttpResponsePtr& response)
{
    if (response->statusCode == 0)
    {
        return "can't reach the account service (" + response->errorMsg + ")";
    }
    try
    {
        return nlohmann::json::parse(response->body).at("error").get<std::string>();
    }
    catch (const nlohmann::json::exception&)
    {
        return "HTTP " + std::to_string(response->statusCode);
    }
}

} // namespace

std::string ServerCentral::SignRequest(const net::ServerIdentity& identity, const std::string& method,
                                       const std::string& path, long long timeMs, const std::string& body)
{
    std::array<std::uint8_t, crypto_hash_sha256_BYTES> digest{};
    crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(body.data()), body.size());
    const std::string text = "TankGame server request v1\n" + method + "\n" + path + "\n" + std::to_string(timeMs) +
                             "\n" + Hex(digest.data(), digest.size());
    std::array<std::uint8_t, crypto_sign_BYTES> signature{};
    crypto_sign_detached(signature.data(), nullptr, reinterpret_cast<const unsigned char*>(text.data()), text.size(),
                         identity.secretKey.data());
    return Hex(signature.data(), signature.size());
}

ServerCentral::ServerCentral(Config config) : m_config(std::move(config))
{
    net::CryptoInit();
    m_keyHex = Hex(m_config.identity.publicKey.data(), m_config.identity.publicKey.size());
}

ServerCentral::~ServerCentral()
{
    {
        const std::lock_guard lock(m_mutex);
        m_quit = true;
    }
    m_wake.notify_all();
    if (m_thread.joinable())
    {
        m_thread.join();
    }
}

void ServerCentral::Start()
{
    m_thread = std::thread(
        [this]
        {
            Run();
        });
}

void ServerCentral::SetFigures(ServerFigures figures)
{
    std::sort(figures.accounts.begin(), figures.accounts.end());
    {
        const std::lock_guard lock(m_mutex);
        if (figures.accounts != m_beatAccounts)
        {
            m_beatSoon = true;
        }
        m_figures = std::move(figures);
    }
    m_wake.notify_all();
}

void ServerCentral::ReportResult(std::string body)
{
    Queue("/servers/results", std::move(body));
}

void ServerCentral::ReportPlayer(std::string body)
{
    Queue("/servers/reports", std::move(body));
}

void ServerCentral::Queue(const char* path, std::string body)
{
    {
        const std::lock_guard lock(m_mutex);
        const auto now = std::chrono::steady_clock::now();
        m_results.push_back({path, std::move(body), now, now});
        while (m_results.size() > 200)
        {
            m_results.pop_front(); // the service has been away a long time
        }
    }
    m_wake.notify_all();
}

void ServerCentral::WantKeys()
{
    {
        const std::lock_guard lock(m_mutex);
        m_keysWanted = true;
    }
    m_wake.notify_all();
}

std::optional<std::map<std::uint32_t, net::PublicKey>> ServerCentral::TakeKeys()
{
    const std::lock_guard lock(m_mutex);
    return std::exchange(m_newKeys, std::nullopt);
}

long long ServerCentral::NextTime()
{
    const long long now =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    m_lastTime = std::max(now, m_lastTime + 1); // each request later than the last
    return m_lastTime;
}

void ServerCentral::Run()
{
    m_http = std::make_unique<ServiceHttp>(m_config.caFile);
    using Clock = std::chrono::steady_clock;
    bool applied = false;
    auto nextBeat = Clock::now();
    auto nextKeys = Clock::now();
    auto nextApply = Clock::now();
    auto lastBeat = Clock::now() - std::chrono::hours(1);
    constexpr auto SOONEST = std::chrono::seconds(5); // between heartbeats asked for early
    for (;;)
    {
        bool keysWanted = false;
        bool resultsDue = false;
        {
            std::unique_lock lock(m_mutex);
            auto until = applied ? std::min(nextBeat, nextKeys) : std::min(nextApply, nextKeys);
            if (applied && m_beatSoon)
            {
                until = std::min(until, lastBeat + SOONEST);
            }
            if (applied && !m_results.empty())
            {
                until = std::min(until, m_results.front().next);
            }
            m_wake.wait_until(lock, until,
                              [&]
                              {
                                  const auto now = Clock::now();
                                  return m_quit || m_keysWanted ||
                                         (applied && m_beatSoon && now >= lastBeat + SOONEST) ||
                                         (applied && !m_results.empty() && now >= m_results.front().next);
                              });
            if (m_quit)
            {
                return;
            }
            keysWanted = std::exchange(m_keysWanted, false);
            if (applied && m_beatSoon && Clock::now() >= lastBeat + SOONEST)
            {
                nextBeat = Clock::now();
            }
            resultsDue = applied && !m_results.empty() && Clock::now() >= m_results.front().next;
        }
        // An exception leaving this thread would end the whole server, and
        // every match on it: log it and carry on.
        try
        {
            const auto now = Clock::now();
            if (keysWanted || now >= nextKeys)
            {
                // The service may still be starting (both start with the machine): ask again soon.
                const double wait = FetchKeys() ? m_config.keysSeconds : m_config.keysRetrySeconds;
                nextKeys = Clock::now() + std::chrono::milliseconds(static_cast<long long>(wait * 1000.0));
            }
            if (!applied && now >= nextApply)
            {
                applied = Apply();
                nextApply = now + std::chrono::seconds(60); // the service may be down: try again
                nextBeat = now;
            }
            if (resultsDue)
            {
                SendResults();
            }
            if (applied && Clock::now() >= nextBeat)
            {
                lastBeat = Clock::now();
                Heartbeat();
                nextBeat = Clock::now() +
                           std::chrono::milliseconds(static_cast<long long>(m_config.heartbeatSeconds * 1000.0));
                if (m_lastStatus == "unknown_server")
                {
                    applied = false; // forgotten (a fresh database): apply again
                }
            }
        }
        catch (const std::exception& e)
        {
            TG_ERROR("account service: {}", e.what());
            nextBeat = std::max(nextBeat, Clock::now() + std::chrono::seconds(5));
            std::unique_lock lock(m_mutex);
            if (m_wake.wait_for(lock, std::chrono::seconds(5),
                                [&]
                                {
                                    return m_quit;
                                })) // not in a tight loop
            {
                return;
            }
        }
    }
}

bool ServerCentral::Apply()
{
    nlohmann::json body = {{"name", m_config.name}, {"port", m_config.port}};
    if (!m_config.host.empty())
    {
        body["host"] = m_config.host;
    }
    const std::string text = ToText(body);
    const auto t = NextTime();
    const auto response = m_http->PostSigned(m_config.serviceUrl, "/servers/apply", text, m_keyHex,
                                             SignRequest(m_config.identity, "POST", "/servers/apply", t, text), t);
    if (response->statusCode != 200)
    {
        TG_WARN("account service: applying failed: {}", ErrorOf(response));
        return response->statusCode == 403; // refused or revoked: no point asking again
    }
    try
    {
        const auto json = nlohmann::json::parse(response->body);
        const auto status = json.at("status").get<std::string>();
        if (json.contains("claim_code") && json["claim_code"].is_string())
        {
            {
                const std::lock_guard lock(m_mutex);
                m_claimCode = json["claim_code"].get<std::string>();
            }
            TG_INFO("account service: to list this server, its owner signs in and runs "
                    "\"client --central {} --claim-server {}\" within {} minutes (then an admin approves it)",
                    m_config.serviceUrl, json["claim_code"].get<std::string>(), json.value("claim_expires_in", 0) / 60);
        }
        else
        {
            TG_INFO("account service: this server is {}", status);
        }
    }
    catch (const nlohmann::json::exception&)
    {
        TG_WARN("account service: unexpected answer to applying");
    }
    return true;
}

void ServerCentral::Heartbeat()
{
    nlohmann::json body;
    if (!m_config.webUrl.empty())
    {
        body["web_url"] = m_config.webUrl;
    }
    {
        const std::lock_guard lock(m_mutex);
        body["players"] = m_figures.players;
        body["accounts"] = m_figures.accounts;
        m_beatAccounts = m_figures.accounts;
        m_beatSoon = false;
        body["max_players"] = m_figures.maxPlayers;
        body["rooms"] = nlohmann::json::array();
        for (const auto& r : m_figures.rooms)
        {
            body["rooms"].push_back({{"name", r.name},
                                     {"map", r.map},
                                     {"mode", r.mode},
                                     {"players", r.players},
                                     {"max_players", r.maxPlayers}});
        }
    }
    const std::string text = ToText(body);
    const auto t = NextTime();
    const auto response = m_http->PostSigned(m_config.serviceUrl, "/servers/heartbeat", text, m_keyHex,
                                             SignRequest(m_config.identity, "POST", "/servers/heartbeat", t, text), t);
    const std::string status = response->statusCode == 200 ? "listed" : ErrorOf(response);
    m_listed = response->statusCode == 200;
    if (m_listed)
    {
        try
        {
            const auto json = nlohmann::json::parse(response->body);
            const std::lock_guard lock(m_mutex);
            if (json.contains("season") && json["season"].is_string())
            {
                m_season = json["season"].get<std::string>();
            }
            if (json.contains("tiers") && json["tiers"].is_object())
            {
                std::map<std::int64_t, std::uint8_t> tiers;
                for (const auto& [id, tier] : json["tiers"].items())
                {
                    std::int64_t account = 0;
                    const auto parsed = std::from_chars(id.data(), id.data() + id.size(), account);
                    if (parsed.ec == std::errc{} && tier.is_number_integer())
                    {
                        tiers[account] = static_cast<std::uint8_t>(std::clamp(tier.get<int>(), 0, 5));
                    }
                }
                m_tiers = std::move(tiers);
            }
            // Always set (an empty object when nobody here is muted or
            // banned), so lifted sanctions end.
            m_sanctions = json.contains("sanctions") && json["sanctions"].is_object() ? json["sanctions"].dump()
                                                                                      : std::string("{}");
        }
        catch (const nlohmann::json::exception&)
        {
        }
    }
    if (status == m_lastStatus)
    {
        return;
    }
    m_lastStatus = status;
    if (status == "listed")
    {
        try
        {
            const auto json = nlohmann::json::parse(response->body);
            TG_INFO("account service: listed as server {} at {}:{}", json.at("server_id").get<long long>(),
                    json.at("address").get<std::string>(), json.at("port").get<int>());
        }
        catch (const nlohmann::json::exception&)
        {
            TG_INFO("account service: listed");
        }
    }
    else if (status == "unclaimed" || status == "pending")
    {
        TG_INFO("account service: not listed yet: {}",
                status == "unclaimed" ? "waiting for its owner to claim it" : "waiting for an admin to approve it");
    }
    else if (status == "address_unproved")
    {
        TG_WARN("account service: couldn't check this server's address (is UDP port {} open to the internet?)",
                m_config.port);
    }
    else if (status == "refused" || status == "revoked")
    {
        TG_WARN("account service: this server's key was {}; it isn't listed and players can't join it", status);
    }
    else
    {
        TG_WARN("account service: heartbeat failed: {}", status);
    }
}

void ServerCentral::SendResults()
{
    using Clock = std::chrono::steady_clock;
    for (;;)
    {
        PendingResult pending;
        {
            const std::lock_guard lock(m_mutex);
            if (m_results.empty() || Clock::now() < m_results.front().next)
            {
                return;
            }
            pending = m_results.front();
            m_results.pop_front();
        }
        const auto t = NextTime();
        const auto response =
            m_http->PostSigned(m_config.serviceUrl, pending.path, pending.body, m_keyHex,
                               SignRequest(m_config.identity, "POST", pending.path, t, pending.body), t);
        const bool report = std::string_view(pending.path) == "/servers/reports";
        if (report && response->statusCode == 202)
        {
            TG_INFO("account service: player report received");
            continue;
        }
        if (!report && response->statusCode == 200)
        {
            std::string result = "sent";
            try
            {
                result = nlohmann::json::parse(response->body).value("result", result);
            }
            catch (const nlohmann::json::exception&)
            {
            }
            TG_INFO("account service: match result {}", result == "counted"       ? "counted for ranks"
                                                        : result == "not_counted" ? "sent (not enough signed-in "
                                                                                    "players for ranks)"
                                                                                  : result);
            continue;
        }
        // The service down or busy: try again in a while, for up to ten
        // minutes (it takes results up to fifteen after the match).
        const bool again = response->statusCode == 0 || response->statusCode == 429 || response->statusCode >= 500;
        if (again && Clock::now() - pending.first < std::chrono::minutes(10))
        {
            pending.next = Clock::now() + std::chrono::seconds(30);
            const std::lock_guard lock(m_mutex);
            m_results.push_back(std::move(pending));
            return;
        }
        TG_WARN("account service: {} not taken: {}", report ? "player report" : "match result", ErrorOf(response));
    }
}

bool ServerCentral::FetchKeys()
{
    const auto response = m_http->Get(m_config.serviceUrl + "/tickets/keys");
    if (response->statusCode != 200)
    {
        TG_WARN("account service: can't fetch the ticket keys: {}", ErrorOf(response));
        return false;
    }
    std::map<std::uint32_t, net::PublicKey> keys;
    try
    {
        const auto json = nlohmann::json::parse(response->body); // kept: the loop reads into it
        for (const auto& k : json.at("keys"))
        {
            const auto text = k.at("public_key").get<std::string>();
            net::PublicKey key{};
            std::size_t length = 0;
            if (text.size() == 64 &&
                sodium_hex2bin(key.data(), key.size(), text.data(), text.size(), nullptr, &length, nullptr) == 0 &&
                length == key.size())
            {
                keys[k.at("id").get<std::uint32_t>()] = key;
            }
        }
    }
    catch (const nlohmann::json::exception&)
    {
        TG_WARN("account service: unexpected ticket key list");
        return false;
    }
    if (keys == m_keys)
    {
        return true;
    }
    TG_INFO("account service: {} ticket key{}", keys.size(), keys.size() == 1 ? "" : "s");
    m_keys = keys;
    const std::lock_guard lock(m_mutex);
    m_newKeys = std::move(keys);
    return true;
}

} // namespace tg::online
