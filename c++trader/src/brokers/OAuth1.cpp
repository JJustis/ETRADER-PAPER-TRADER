#include "OAuth1.h"
#include <openssl/hmac.h>
#include <openssl/evp.h>
#include <sstream>
#include <random>
#include <chrono>
#include <cctype>

namespace oauth1 {

std::string percentEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[(c >> 4) & 0xF];
            out += hex[c & 0xF];
        }
    }
    return out;
}

std::string signatureBaseString(const std::string& method, const std::string& url,
                                const std::map<std::string, std::string>& params) {
    // params must already be the full set (oauth_* plus any request
    // params) — std::map keeps them sorted by key, satisfying the
    // spec's "sort lexicographically" requirement for free.
    std::string encodedParams;
    bool first = true;
    for (auto& [k, v] : params) {
        if (!first) encodedParams += "&";
        first = false;
        encodedParams += percentEncode(k) + "=" + percentEncode(v);
    }

    std::string upperMethod = method;
    for (auto& c : upperMethod) c = static_cast<char>(std::toupper(c));

    return upperMethod + "&" + percentEncode(url) + "&" + percentEncode(encodedParams);
}

std::string hmacSha1Base64(const std::string& key, const std::string& message) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digestLen = 0;
    HMAC(EVP_sha1(),
         key.data(), static_cast<int>(key.size()),
         reinterpret_cast<const unsigned char*>(message.data()), message.size(),
         digest, &digestLen);

    // Base64-encode the raw HMAC digest (OAuth1 signatures are
    // base64, not hex) — hand-rolled since this is the only place in
    // the codebase that needs it and pulling in a base64 library for
    // one call site isn't worth it.
    static const char* table =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int i = 0;
    while (i + 3 <= static_cast<int>(digestLen)) {
        unsigned int n = (digest[i] << 16) | (digest[i + 1] << 8) | digest[i + 2];
        out += table[(n >> 18) & 0x3F];
        out += table[(n >> 12) & 0x3F];
        out += table[(n >> 6) & 0x3F];
        out += table[n & 0x3F];
        i += 3;
    }
    int rem = static_cast<int>(digestLen) - i;
    if (rem == 1) {
        unsigned int n = digest[i] << 16;
        out += table[(n >> 18) & 0x3F];
        out += table[(n >> 12) & 0x3F];
        out += "==";
    } else if (rem == 2) {
        unsigned int n = (digest[i] << 16) | (digest[i + 1] << 8);
        out += table[(n >> 18) & 0x3F];
        out += table[(n >> 12) & 0x3F];
        out += table[(n >> 6) & 0x3F];
        out += "=";
    }
    return out;
}

namespace {
std::string randomNonce() {
    static std::mt19937_64 rng(std::chrono::steady_clock::now().time_since_epoch().count());
    static const char* chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    std::string s;
    for (int i = 0; i < 32; ++i) s += chars[rng() % 62];
    return s;
}

std::string nowTimestamp() {
    return std::to_string(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}
} // namespace

std::string buildAuthHeader(const std::string& method, const std::string& url,
                            const std::string& consumer_key, const std::string& consumer_secret,
                            const std::string& token, const std::string& token_secret,
                            const std::map<std::string, std::string>& extra_params,
                            const std::string& oauth_verifier) {
    std::map<std::string, std::string> params = extra_params;
    params["oauth_consumer_key"] = consumer_key;
    params["oauth_nonce"] = randomNonce();
    params["oauth_signature_method"] = "HMAC-SHA1";
    params["oauth_timestamp"] = nowTimestamp();
    params["oauth_version"] = "1.0";
    if (!token.empty()) params["oauth_token"] = token;
    if (!oauth_verifier.empty()) params["oauth_verifier"] = oauth_verifier;

    std::string base = signatureBaseString(method, url, params);
    std::string signingKey = percentEncode(consumer_secret) + "&" + percentEncode(token_secret);
    params["oauth_signature"] = hmacSha1Base64(signingKey, base);

    // Header only carries the oauth_* params (not the request params,
    // which still go in the URL/body as normal) — pull those out here
    // since `params` above was mutated to include request params only
    // for signing purposes.
    std::ostringstream header;
    header << "OAuth ";
    bool first = true;
    for (auto& [k, v] : params) {
        if (k.rfind("oauth_", 0) != 0) continue;
        if (!first) header << ", ";
        first = false;
        header << k << "=\"" << percentEncode(v) << "\"";
    }
    return header.str();
}

} // namespace oauth1
