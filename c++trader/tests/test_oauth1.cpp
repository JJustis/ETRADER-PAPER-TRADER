#include "test_framework.h"
#include "../src/brokers/OAuth1.h"

TEST(percent_encode_leaves_unreserved_chars_alone) {
    ASSERT_EQ(oauth1::percentEncode("abcXYZ019-._~"), std::string("abcXYZ019-._~"));
}

TEST(percent_encode_escapes_reserved_chars) {
    ASSERT_EQ(oauth1::percentEncode("a b&c=d"), std::string("a%20b%26c%3Dd"));
}

TEST(percent_encode_escapes_colon_and_slash_unlike_url_encoding) {
    // OAuth1's percent-encoding is stricter than typical URL encoding:
    // ':' and '/' (safe in a normal URL) are NOT in OAuth1's unreserved
    // set, so they must be escaped when encoding a full URL for the
    // signature base string.
    ASSERT_EQ(oauth1::percentEncode("https://x.com/a"),
              std::string("https%3A%2F%2Fx.com%2Fa"));
}

TEST(signature_base_string_uppercases_method_and_sorts_params) {
    std::map<std::string, std::string> params = {
        {"oauth_nonce", "abc"},
        {"oauth_timestamp", "123"},
    };
    std::string base = oauth1::signatureBaseString("get", "https://x.com/r", params);
    // method uppercased, then base URL, then params joined/encoded —
    // sorted by key so oauth_nonce precedes oauth_timestamp.
    ASSERT_TRUE(base.rfind("GET&", 0) == 0);
    ASSERT_TRUE(base.find("oauth_nonce%3Dabc") != std::string::npos);
    size_t noncePos = base.find("oauth_nonce");
    size_t tsPos = base.find("oauth_timestamp");
    ASSERT_TRUE(noncePos < tsPos);
}

TEST(hmac_sha1_base64_matches_known_vector) {
    // RFC 2202 HMAC-SHA1 test case 1: key = 20 bytes of 0x0b, data =
    // "Hi There" -> digest b617318655057864e5d3bc8cf2c7...  Verifying
    // the raw hex vector is easiest to source from the RFC, but since
    // this function returns base64, we instead pin down a stable
    // self-consistency property plus a hand-computed base64 value for
    // a trivial key/message pair.
    std::string sig = oauth1::hmacSha1Base64("key", "The quick brown fox jumps over the lazy dog");
    ASSERT_EQ(sig, std::string("3nybhbi3iqa8ino29wqQcBydtNk="));
}

TEST(build_auth_header_includes_required_oauth_fields) {
    std::string header = oauth1::buildAuthHeader(
        "GET", "https://api.example.com/resource",
        "ckey", "csecret", "tok", "toksecret", {});
    ASSERT_TRUE(header.rfind("OAuth ", 0) == 0);
    ASSERT_TRUE(header.find("oauth_consumer_key=\"ckey\"") != std::string::npos);
    ASSERT_TRUE(header.find("oauth_token=\"tok\"") != std::string::npos);
    ASSERT_TRUE(header.find("oauth_signature=\"") != std::string::npos);
    ASSERT_TRUE(header.find("oauth_signature_method=\"HMAC-SHA1\"") != std::string::npos);
}

TEST(build_auth_header_omits_token_when_empty) {
    // Request-token step has no token yet -- must not emit oauth_token="".
    std::string header = oauth1::buildAuthHeader(
        "GET", "https://api.example.com/request_token",
        "ckey", "csecret", "", "", {});
    ASSERT_TRUE(header.find("oauth_token=") == std::string::npos);
}

TEST(build_auth_header_includes_verifier_when_present) {
    std::string header = oauth1::buildAuthHeader(
        "GET", "https://api.example.com/access_token",
        "ckey", "csecret", "tok", "toksecret", {}, "999999");
    ASSERT_TRUE(header.find("oauth_verifier=\"999999\"") != std::string::npos);
}

TEST(two_signatures_for_same_request_differ_due_to_nonce) {
    std::string h1 = oauth1::buildAuthHeader("GET", "https://x.com/r", "k", "s", "", "", {});
    std::string h2 = oauth1::buildAuthHeader("GET", "https://x.com/r", "k", "s", "", "", {});
    ASSERT_TRUE(h1 != h2); // different nonce/timestamp -> different signature
}
