#include "online/ServerCentral.h"

#include "core/Log.h"
#include "online/Http.h"

#include <nlohmann/json.hpp>
#include <sodium.h>

#include <chrono>

namespace tg::online {

namespace {

std::string hex(const std::uint8_t* bytes, std::size_t size)
{
    std::string out(size * 2 + 1, '\0');
    sodium_bin2hex(out.data(), out.size(), bytes, size);
    out.pop_back();
    return out;
}

// What the service said, for the log: its error code, or the HTTP failure.
std::string errorOf(const ix::HttpResponsePtr& response)
{
    if (response->statusCode == 0)
        return "can't reach the account service (" + response->errorMsg + ")";
    try {
        return nlohmann::json::parse(response->body).at("error").get<std::string>();
    } catch (const nlohmann::json::exception&) {
        return "HTTP " + std::to_string(response->statusCode);
    }
}

} // namespace

std::string ServerCentral::signRequest(const net::ServerIdentity& identity, const std::string& method,
                                       const std::string& path, long long timeMs, const std::string& body)
{
    std::array<std::uint8_t, crypto_hash_sha256_BYTES> digest{};
    crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(body.data()), body.size());
    const std::string text = "TankGame server request v1\n" + method + "\n" + path + "\n" + std::to_string(timeMs) +
                             "\n" + hex(digest.data(), digest.size());
    std::array<std::uint8_t, crypto_sign_BYTES> signature{};
    crypto_sign_detached(signature.data(), nullptr, reinterpret_cast<const unsigned char*>(text.data()), text.size(),
                         identity.secretKey.data());
    return hex(signature.data(), signature.size());
}

ServerCentral::ServerCentral(Config config) : m_config(std::move(config))
{
    net::cryptoInit();
    m_keyHex = hex(m_config.identity.publicKey.data(), m_config.identity.publicKey.size());
}

ServerCentral::~ServerCentral()
{
    {
        const std::lock_guard lock(m_mutex);
        m_quit = true;
    }
    m_wake.notify_all();
    if (m_thread.joinable())
        m_thread.join();
}

void ServerCentral::start()
{
    m_thread = std::thread([this] { run(); });
}

void ServerCentral::setFigures(ServerFigures figures)
{
    const std::lock_guard lock(m_mutex);
    m_figures = std::move(figures);
}

void ServerCentral::wantKeys()
{
    {
        const std::lock_guard lock(m_mutex);
        m_keysWanted = true;
    }
    m_wake.notify_all();
}

std::optional<std::map<std::uint32_t, net::PublicKey>> ServerCentral::takeKeys()
{
    const std::lock_guard lock(m_mutex);
    return std::exchange(m_newKeys, std::nullopt);
}

long long ServerCentral::nextTime()
{
    const long long now =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    m_lastTime = std::max(now, m_lastTime + 1); // each request later than the last
    return m_lastTime;
}

void ServerCentral::run()
{
    m_http = std::make_unique<ServiceHttp>(m_config.caFile);
    using Clock = std::chrono::steady_clock;
    bool applied = false;
    auto nextBeat = Clock::now();
    auto nextKeys = Clock::now();
    auto nextApply = Clock::now();
    for (;;) {
        bool keysWanted = false;
        {
            std::unique_lock lock(m_mutex);
            const auto until = applied ? std::min(nextBeat, nextKeys) : std::min(nextApply, nextKeys);
            m_wake.wait_until(lock, until, [&] { return m_quit || m_keysWanted; });
            if (m_quit)
                return;
            keysWanted = std::exchange(m_keysWanted, false);
        }
        const auto now = Clock::now();
        if (keysWanted || now >= nextKeys) {
            fetchKeys();
            nextKeys = now + std::chrono::milliseconds(static_cast<long long>(m_config.keysSeconds * 1000.0));
        }
        if (!applied && now >= nextApply) {
            applied = apply();
            nextApply = now + std::chrono::seconds(60); // the service may be down: try again
            nextBeat = now;
        }
        if (applied && Clock::now() >= nextBeat) {
            heartbeat();
            nextBeat = Clock::now() + std::chrono::milliseconds(static_cast<long long>(m_config.heartbeatSeconds * 1000.0));
            if (m_lastStatus == "unknown_server")
                applied = false; // forgotten (a fresh database): apply again
        }
    }
}

bool ServerCentral::apply()
{
    nlohmann::json body = {{"name", m_config.name}, {"port", m_config.port}};
    if (!m_config.host.empty())
        body["host"] = m_config.host;
    const std::string text = body.dump();
    const auto t = nextTime();
    const auto response = m_http->postSigned(m_config.serviceUrl, "/servers/apply", text, m_keyHex,
                                             signRequest(m_config.identity, "POST", "/servers/apply", t, text), t);
    if (response->statusCode != 200) {
        TG_WARN("account service: applying failed: {}", errorOf(response));
        return response->statusCode == 403; // refused or revoked: no point asking again
    }
    try {
        const auto json = nlohmann::json::parse(response->body);
        const auto status = json.at("status").get<std::string>();
        if (json.contains("claim_code") && json["claim_code"].is_string()) {
            {
                const std::lock_guard lock(m_mutex);
                m_claimCode = json["claim_code"].get<std::string>();
            }
            TG_INFO("account service: to list this server, its owner signs in and runs "
                    "\"client --central {} --claim-server {}\" within {} minutes (then an admin approves it)",
                    m_config.serviceUrl, json["claim_code"].get<std::string>(),
                    json.value("claim_expires_in", 0) / 60);
        } else
            TG_INFO("account service: this server is {}", status);
    } catch (const nlohmann::json::exception&) {
        TG_WARN("account service: unexpected answer to applying");
    }
    return true;
}

void ServerCentral::heartbeat()
{
    nlohmann::json body;
    {
        const std::lock_guard lock(m_mutex);
        body["players"] = m_figures.players;
        body["max_players"] = m_figures.maxPlayers;
        body["rooms"] = nlohmann::json::array();
        for (const auto& r : m_figures.rooms)
            body["rooms"].push_back({{"name", r.name},
                                     {"map", r.map},
                                     {"mode", r.mode},
                                     {"players", r.players},
                                     {"max_players", r.maxPlayers}});
    }
    const std::string text = body.dump();
    const auto t = nextTime();
    const auto response = m_http->postSigned(m_config.serviceUrl, "/servers/heartbeat", text, m_keyHex,
                                             signRequest(m_config.identity, "POST", "/servers/heartbeat", t, text), t);
    const std::string status = response->statusCode == 200 ? "listed" : errorOf(response);
    m_listed = response->statusCode == 200;
    if (m_listed) {
        try {
            const auto json = nlohmann::json::parse(response->body);
            if (json.contains("season") && json["season"].is_string()) {
                const std::lock_guard lock(m_mutex);
                m_season = json["season"].get<std::string>();
            }
        } catch (const nlohmann::json::exception&) {
        }
    }
    if (status == m_lastStatus)
        return;
    m_lastStatus = status;
    if (status == "listed") {
        try {
            const auto json = nlohmann::json::parse(response->body);
            TG_INFO("account service: listed as server {} at {}:{}", json.at("server_id").get<long long>(),
                    json.at("address").get<std::string>(), json.at("port").get<int>());
        } catch (const nlohmann::json::exception&) {
            TG_INFO("account service: listed");
        }
    } else if (status == "unclaimed" || status == "pending") {
        TG_INFO("account service: not listed yet: {}", status == "unclaimed" ? "waiting for its owner to claim it"
                                                                             : "waiting for an admin to approve it");
    } else if (status == "address_unproved") {
        TG_WARN("account service: couldn't check this server's address (is UDP port {} open to the internet?)",
                m_config.port);
    } else if (status == "refused" || status == "revoked") {
        TG_WARN("account service: this server's key was {}; it isn't listed and players can't join it", status);
    } else {
        TG_WARN("account service: heartbeat failed: {}", status);
    }
}

void ServerCentral::fetchKeys()
{
    const auto response = m_http->get(m_config.serviceUrl + "/tickets/keys");
    if (response->statusCode != 200) {
        TG_WARN("account service: can't fetch the ticket keys: {}", errorOf(response));
        return;
    }
    std::map<std::uint32_t, net::PublicKey> keys;
    try {
        const auto json = nlohmann::json::parse(response->body); // kept: the loop reads into it
        for (const auto& k : json.at("keys")) {
            const auto text = k.at("public_key").get<std::string>();
            net::PublicKey key{};
            std::size_t length = 0;
            if (text.size() == 64 && sodium_hex2bin(key.data(), key.size(), text.data(), text.size(), nullptr, &length,
                                                    nullptr) == 0 && length == key.size())
                keys[k.at("id").get<std::uint32_t>()] = key;
        }
    } catch (const nlohmann::json::exception&) {
        TG_WARN("account service: unexpected ticket key list");
        return;
    }
    if (keys == m_keys)
        return;
    TG_INFO("account service: {} ticket key{}", keys.size(), keys.size() == 1 ? "" : "s");
    m_keys = keys;
    const std::lock_guard lock(m_mutex);
    m_newKeys = std::move(keys);
}

} // namespace tg::online
