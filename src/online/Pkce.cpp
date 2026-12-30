#include "online/Pkce.h"

#include <sodium.h>

#include <array>
#include <cctype>

namespace tg::online
{

std::string Base64Url(std::span<const unsigned char> bytes)
{
    std::string out(sodium_base64_encoded_len(bytes.size(), sodium_base64_VARIANT_URLSAFE_NO_PADDING), '\0');
    sodium_bin2base64(out.data(), out.size(), bytes.data(), bytes.size(), sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    out.resize(std::char_traits<char>::length(out.c_str()));
    return out;
}

std::string RandomToken()
{
    if (sodium_init() < 0)
    {
        return {};
    }
    std::array<unsigned char, 32> bytes{};
    randombytes_buf(bytes.data(), bytes.size());
    return Base64Url(bytes);
}

std::string PkceChallenge(std::string_view verifier)
{
    std::array<unsigned char, crypto_hash_sha256_BYTES> hash{};
    crypto_hash_sha256(hash.data(), reinterpret_cast<const unsigned char*>(verifier.data()), verifier.size());
    return Base64Url(hash);
}

std::string UrlEncode(std::string_view text)
{
    static constexpr char HEX[] = "0123456789ABCDEF";
    std::string out;
    for (const char ch : text)
    {
        const auto c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
        {
            out += ch;
        }
        else
        {
            out += '%';
            out += HEX[c >> 4];
            out += HEX[c & 15];
        }
    }
    return out;
}

std::string FormBody(const std::map<std::string, std::string>& fields)
{
    std::string out;
    for (const auto& [key, value] : fields)
    {
        if (!out.empty())
        {
            out += '&';
        }
        out += UrlEncode(key) + '=' + UrlEncode(value);
    }
    return out;
}

namespace
{

std::string UrlDecode(std::string_view text)
{
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] == '+')
        {
            out += ' ';
        }
        else if (text[i] == '%' && i + 2 < text.size() && std::isxdigit(static_cast<unsigned char>(text[i + 1])) &&
                 std::isxdigit(static_cast<unsigned char>(text[i + 2])))
        {
            out += static_cast<char>(std::stoi(std::string(text.substr(i + 1, 2)), nullptr, 16));
            i += 2;
        }
        else
        {
            out += text[i];
        }
    }
    return out;
}

} // namespace

std::map<std::string, std::string> ParseQuery(std::string_view uri)
{
    std::map<std::string, std::string> out;
    const auto q = uri.find('?');
    if (q == std::string_view::npos)
    {
        return out;
    }
    std::string_view rest = uri.substr(q + 1);
    if (const auto hash = rest.find('#'); hash != std::string_view::npos)
    {
        rest = rest.substr(0, hash);
    }
    while (!rest.empty())
    {
        const auto amp = rest.find('&');
        const std::string_view pair = rest.substr(0, amp);
        const auto eq = pair.find('=');
        const std::string key = UrlDecode(pair.substr(0, eq));
        const std::string value = eq == std::string_view::npos ? std::string() : UrlDecode(pair.substr(eq + 1));
        if (!key.empty())
        {
            out.try_emplace(key, value);
        }
        if (amp == std::string_view::npos)
        {
            break;
        }
        rest = rest.substr(amp + 1);
    }
    return out;
}

std::optional<std::string> CheckServiceUrl(std::string_view url, std::string* error)
{
    const auto fail = [&](const char* why) -> std::optional<std::string>
    {
        if (error)
        {
            *error = why;
        }
        return std::nullopt;
    };
    std::string out(url);
    while (!out.empty() && out.back() == '/')
    {
        out.pop_back();
    }
    std::string_view rest;
    bool secure = false;
    if (out.starts_with("https://"))
    {
        secure = true;
        rest = std::string_view(out).substr(8);
    }
    else if (out.starts_with("http://"))
    {
        rest = std::string_view(out).substr(7);
    }
    else
    {
        return fail("the central service address must start with https://");
    }
    if (rest.empty() || rest.find_first_of("/?#@ ") != std::string_view::npos)
    {
        return fail("the central service address is a host (and port), with no path");
    }
    std::string_view host = rest;
    if (host.starts_with('['))
    {
        host = host.substr(0, host.find(']') + 1);
    }
    else if (const auto colon = host.rfind(':'); colon != std::string_view::npos)
    {
        host = host.substr(0, colon);
    }
    if (!secure && host != "127.0.0.1" && host != "localhost" && host != "[::1]")
    {
        return fail("only a central service on this machine may use http://; others need https://");
    }
    return out;
}

std::string ServiceHost(std::string_view url)
{
    if (const auto scheme = url.find("://"); scheme != std::string_view::npos)
    {
        url = url.substr(scheme + 3);
    }
    if (url.starts_with('['))
    {
        return std::string(url.substr(1, url.find(']') - 1));
    }
    return std::string(url.substr(0, url.find_first_of(":/")));
}

} // namespace tg::online
