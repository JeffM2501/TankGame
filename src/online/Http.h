#pragma once

// HTTPS to the central service (IXWebSocket over Mbed TLS). One per thread:
// the TLS build has no threading, so each user keeps all its calls on one.

#include <ixwebsocket/IXHttpClient.h>

#include <map>
#include <string>

namespace tg::online
{

class ServiceHttp
{
public:
    // caFile: trusted certificates; empty: the system's.
    explicit ServiceHttp(const std::string& caFile);

    // Request settings: timeouts, no redirects or compression, an access token if given.
    [[nodiscard]] ix::HttpRequestArgsPtr Args(const std::string& bearer = {});
    ix::HttpResponsePtr Get(const std::string& url, const std::string& bearer = {});
    ix::HttpResponsePtr PostForm(const std::string& url, const std::map<std::string, std::string>& fields);
    ix::HttpResponsePtr PostJson(const std::string& url, const std::string& body, const std::string& bearer = {});
    // Any verb, with a JSON body if not empty.
    ix::HttpResponsePtr Send(const std::string& verb, const std::string& url, const std::string& body,
                             const std::string& bearer);
    // A POST signed with a game server's key (the headers ServerRequest
    // checks in services/central/TankGame.Central/Servers.cs).
    ix::HttpResponsePtr PostSigned(const std::string& serviceUrl, const std::string& path, const std::string& body,
                                   const std::string& keyHex, const std::string& signatureHex, long long timeMs);

    ix::HttpClient& GetClient()
    {
        return m_client;
    }

private:
    ix::HttpClient m_client{false};
};

// Where the system keeps its trusted certificates ("SYSTEM" on Windows, a
// bundle file on Linux, where Mbed TLS can't ask the system).
[[nodiscard]] std::string SystemCaFile();

} // namespace tg::online
