#include "AlpacaCredentials.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <cstdlib>

using json = nlohmann::json;

std::string AlpacaCredentials::defaultPath() {
    const char* home = std::getenv("HOME");
    return (home ? std::string(home) : std::string(".")) + "/.cpptrader_alpaca.json";
}

AlpacaCredentials AlpacaCredentials::load(const std::string& path) {
    AlpacaCredentials creds;
    std::ifstream in(path);
    if (!in) return creds; // no file -- not an error, just "no credentials configured"

    try {
        json j;
        in >> j;
        creds.api_key = j.value("api_key", "");
        creds.api_secret = j.value("api_secret", "");
    } catch (...) {
        // Malformed file -- treat the same as "not configured" rather
        // than throwing and taking down the whole app over a bad
        // credentials file; the Alpaca broker option just won't be
        // registered, same as if the file didn't exist.
    }
    return creds;
}
