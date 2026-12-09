#include "AlpacaCredentials.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <cstdlib>
#include <stdexcept>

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
        creds.live_api_key = j.value("live_api_key", "");
        creds.live_api_secret = j.value("live_api_secret", "");
    } catch (...) {
        // Malformed file -- treat the same as "not configured" rather
        // than throwing and taking down the whole app over a bad
        // credentials file; the Alpaca broker option just won't be
        // registered, same as if the file didn't exist.
    }
    return creds;
}

void AlpacaCredentials::save(const std::string& path) const {
    json j;
    j["api_key"] = api_key;
    j["api_secret"] = api_secret;
    j["live_api_key"] = live_api_key;
    j["live_api_secret"] = live_api_secret;
    std::ofstream out(path);
    if (!out) throw std::runtime_error("AlpacaCredentials::save: cannot open " + path);
    out << j.dump(2);
}
