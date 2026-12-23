#pragma once

// The pieces of signing in that are plain functions: PKCE (RFC 7636), the
// state value, and form and URL encoding.

#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace tg::online {

[[nodiscard]] std::string base64Url(std::span<const unsigned char> bytes);
// 32 random bytes, base64url (43 characters): a PKCE verifier or a state value.
[[nodiscard]] std::string randomToken();
// The S256 challenge for a verifier.
[[nodiscard]] std::string pkceChallenge(std::string_view verifier);

// Percent-encoding for URL query values and form bodies.
[[nodiscard]] std::string urlEncode(std::string_view text);
[[nodiscard]] std::string formBody(const std::map<std::string, std::string>& fields);
// The query of "/callback?code=...&state=..." (later duplicates are ignored).
[[nodiscard]] std::map<std::string, std::string> parseQuery(std::string_view uri);

// Checks a central service address: https, or http to this machine only (for
// development). Returns it without a trailing '/', or nullopt (*error why).
[[nodiscard]] std::optional<std::string> checkServiceUrl(std::string_view url, std::string* error);

} // namespace tg::online
