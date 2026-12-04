#pragma once
#include <string>
#include <map>

// Phase 7: minimal OAuth 1.0a request signing (HMAC-SHA1), the auth
// scheme E*TRADE's API requires. This is NOT a general OAuth client —
// no token-refresh UI, no callback server — just the signature-base-
// string construction and HMAC-SHA1 signing that every E*TRADE request
// needs, plus the three-step request-token/authorize/access-token
// dance E*TRADE's docs describe. All of this only matters once real
// (sandbox or production) consumer keys are supplied; nothing in this
// file makes network calls.
namespace oauth1 {

// Percent-encodes per RFC 3986 (OAuth 1.0a's stricter rule: only
// A-Z a-z 0-9 - . _ ~ are left unescaped — this differs from
// standard URL encoding, which is why libcurl's own escaper can't be
// reused here).
std::string percentEncode(const std::string& s);

// Builds the OAuth1 signature base string: HTTP method, base URL, and
// all request + oauth parameters (both sorted, percent-encoded, and
// joined per the spec) concatenated with '&'.
std::string signatureBaseString(const std::string& method, const std::string& url,
                                const std::map<std::string, std::string>& params);

// HMAC-SHA1(key, message), returned as base64 — the actual "oauth_signature".
std::string hmacSha1Base64(const std::string& key, const std::string& message);

// Convenience: builds a complete "Authorization: OAuth ..." header
// value for one request, given the consumer/token credentials and any
// extra (non-oauth_*) request parameters that must be included in the
// signature (e.g. query params for a GET, or form fields for a POST).
std::string buildAuthHeader(const std::string& method, const std::string& url,
                            const std::string& consumer_key, const std::string& consumer_secret,
                            const std::string& token, const std::string& token_secret,
                            const std::map<std::string, std::string>& extra_params,
                            const std::string& oauth_verifier = "");

} // namespace oauth1
