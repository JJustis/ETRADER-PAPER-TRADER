#pragma once
#include <string>

// Loads Alpaca API credentials from a local, gitignored-by-location
// config file -- NOT from source, since this repo pushes to a public
// GitHub remote and credentials (even paper-trading ones) must never
// land in a commit. Deliberately stored outside the repo entirely
// (~/.cpptrader_alpaca.json, home directory) rather than a
// repo-relative gitignored path, so there is no way to accidentally
// `git add -A` it in.
//
// Expected file contents:
//   {"api_key": "...", "api_secret": "..."}
// Missing file or missing keys -> both fields come back empty and
// hasCredentials() is false; callers should skip registering the
// Alpaca broker entirely rather than constructing one with blank
// credentials that would just fail on first real request.
struct AlpacaCredentials {
    std::string api_key;
    std::string api_secret;

    bool hasCredentials() const { return !api_key.empty() && !api_secret.empty(); }

    static std::string defaultPath();
    static AlpacaCredentials load(const std::string& path = defaultPath());
};
