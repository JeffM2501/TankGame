#include "online/Http.h"

#include "online/Pkce.h"
#include "online/Tls.h"

#include <ixwebsocket/IXNetSystem.h>

#include <filesystem>

namespace tg::online {

namespace {
constexpr int kRequestTimeoutSeconds = 20;
}

std::string systemCaFile()
{
#ifdef _WIN32
    return "SYSTEM";
#else
    for (const char* path : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                             "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem"}) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec))
            return path;
    }
    return "SYSTEM";
#endif
}

ServiceHttp::ServiceHttp(const std::string& caFile)
{
    initTls();
    ix::initNetSystem();
    ix::SocketTLSOptions tls;
    tls.caFile = caFile.empty() ? systemCaFile() : caFile;
    m_client.setTLSOptions(tls);
}

ix::HttpRequestArgsPtr ServiceHttp::args(const std::string& bearer)
{
    auto a = m_client.createRequest();
    a->connectTimeout = kRequestTimeoutSeconds;
    a->transferTimeout = kRequestTimeoutSeconds;
    a->followRedirects = false; // the service never redirects its API
    a->compress = false;
    if (!bearer.empty())
        a->extraHeaders["Authorization"] = "Bearer " + bearer;
    return a;
}

ix::HttpResponsePtr ServiceHttp::get(const std::string& url, const std::string& bearer)
{
    return m_client.get(url, args(bearer));
}

ix::HttpResponsePtr ServiceHttp::postForm(const std::string& url, const std::map<std::string, std::string>& fields)
{
    auto a = args();
    a->extraHeaders["Content-Type"] = "application/x-www-form-urlencoded";
    return m_client.post(url, formBody(fields), a);
}

ix::HttpResponsePtr ServiceHttp::postJson(const std::string& url, const std::string& body, const std::string& bearer)
{
    auto a = args(bearer);
    a->extraHeaders["Content-Type"] = "application/json";
    return m_client.post(url, body, a);
}

ix::HttpResponsePtr ServiceHttp::send(const std::string& verb, const std::string& url, const std::string& body,
                                      const std::string& bearer)
{
    auto a = args(bearer);
    if (!body.empty())
        a->extraHeaders["Content-Type"] = "application/json";
    return m_client.request(url, verb, body, a);
}

ix::HttpResponsePtr ServiceHttp::postSigned(const std::string& serviceUrl, const std::string& path,
                                            const std::string& body, const std::string& keyHex,
                                            const std::string& signatureHex, long long timeMs)
{
    auto a = args();
    a->extraHeaders["Content-Type"] = "application/json";
    a->extraHeaders["X-TankGame-Key"] = keyHex;
    a->extraHeaders["X-TankGame-Time"] = std::to_string(timeMs);
    a->extraHeaders["X-TankGame-Signature"] = signatureHex;
    return m_client.post(serviceUrl + path, body, a);
}

} // namespace tg::online
