#include "online/Http.h"

#include "online/Pkce.h"
#include "online/Tls.h"

#include <ixwebsocket/IXNetSystem.h>

#include <filesystem>

namespace tg::online
{

namespace
{
constexpr int REQUEST_TIMEOUT_SECONDS = 20;
}

std::string SystemCaFile()
{
#ifdef _WIN32
    return "SYSTEM";
#else
    for (const char* path : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                             "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem"})
    {
        std::error_code ec;
        if (std::filesystem::exists(path, ec))
        {
            return path;
        }
    }
    return "SYSTEM";
#endif
}

ServiceHttp::ServiceHttp(const std::string& caFile)
{
    InitTls();
    ix::initNetSystem();
    ix::SocketTLSOptions tls;
    tls.caFile = caFile.empty() ? SystemCaFile() : caFile;
    m_client.setTLSOptions(tls);
}

ix::HttpRequestArgsPtr ServiceHttp::Args(const std::string& bearer)
{
    auto a = m_client.createRequest();
    a->connectTimeout = REQUEST_TIMEOUT_SECONDS;
    a->transferTimeout = REQUEST_TIMEOUT_SECONDS;
    a->followRedirects = false; // the service never redirects its API
    a->compress = false;
    if (!bearer.empty())
    {
        a->extraHeaders["Authorization"] = "Bearer " + bearer;
    }
    return a;
}

ix::HttpResponsePtr ServiceHttp::Get(const std::string& url, const std::string& bearer)
{
    return m_client.get(url, Args(bearer));
}

ix::HttpResponsePtr ServiceHttp::PostForm(const std::string& url, const std::map<std::string, std::string>& fields)
{
    auto a = Args();
    a->extraHeaders["Content-Type"] = "application/x-www-form-urlencoded";
    return m_client.post(url, FormBody(fields), a);
}

ix::HttpResponsePtr ServiceHttp::PostJson(const std::string& url, const std::string& body, const std::string& bearer)
{
    auto a = Args(bearer);
    a->extraHeaders["Content-Type"] = "application/json";
    return m_client.post(url, body, a);
}

ix::HttpResponsePtr ServiceHttp::Send(const std::string& verb, const std::string& url, const std::string& body,
                                      const std::string& bearer)
{
    auto a = Args(bearer);
    if (!body.empty())
    {
        a->extraHeaders["Content-Type"] = "application/json";
    }
    return m_client.request(url, verb, body, a);
}

ix::HttpResponsePtr ServiceHttp::PostSigned(const std::string& serviceUrl, const std::string& path,
                                            const std::string& body, const std::string& keyHex,
                                            const std::string& signatureHex, long long timeMs)
{
    auto a = Args();
    a->extraHeaders["Content-Type"] = "application/json";
    a->extraHeaders["X-TankGame-Key"] = keyHex;
    a->extraHeaders["X-TankGame-Time"] = std::to_string(timeMs);
    a->extraHeaders["X-TankGame-Signature"] = signatureHex;
    return m_client.post(serviceUrl + path, body, a);
}

} // namespace tg::online
