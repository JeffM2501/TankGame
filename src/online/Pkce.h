#pragma once

// The pieces of signing in that are plain functions: PKCE (RFC 7636), the
// state value, and form and URL encoding.

#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace tg::online
{

[[nodiscard]] std::string Base64Url(std::span<const unsigned char> bytes);
// 32 random bytes, base64url (43 characters): a PKCE verifier or a state value.
[[nodiscard]] std::string RandomToken();
// The S256 challenge for a verifier.
[[nodiscard]] std::string PkceChallenge(std::string_view verifier);

// Percent-encoding for URL query values and form bodies.
[[nodiscard]] std::string UrlEncode(std::string_view text);
[[nodiscard]] std::string FormBody(const std::map<std::string, std::string>& fields);
// The query of "/callback?code=...&state=..." (later duplicates are ignored).
[[nodiscard]] std::map<std::string, std::string> ParseQuery(std::string_view uri);

// Checks a central service address: https, or http to this machine only (for
// development). Returns it without a trailing '/', or nullopt (*error why).
[[nodiscard]] std::optional<std::string> CheckServiceUrl(std::string_view url, std::string* error);
// The host in an address CheckServiceUrl() returned: no scheme, port or [].
[[nodiscard]] std::string ServiceHost(std::string_view url);

} // namespace tg::online
