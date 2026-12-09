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
//   {"api_key": "...", "api_secret": "...",
//    "live_api_key": "...", "live_api_secret": "..."}
// live_api_key/live_api_secret are optional -- Alpaca issues genuinely
// separate key pairs per account (a paper key 401s against the live
// endpoint and vice versa; they are NOT interchangeable, unlike what
// an earlier version of this comment assumed). If the live_* fields
// are absent, hasLiveCredentials() is false and callers should skip
// registering the live broker entirely rather than reusing the paper
// keys against the live endpoint, which would just fail every request.
// Missing file or missing keys -> fields come back empty and
// hasCredentials() is false; callers should skip registering the
// Alpaca broker entirely rather than constructing one with blank
// credentials that would just fail on first real request.
struct AlpacaCredentials {
    std::string api_key;
    std::string api_secret;
    std::string live_api_key;
    std::string live_api_secret;

    bool hasCredentials() const { return !api_key.empty() && !api_secret.empty(); }
    bool hasLiveCredentials() const { return !live_api_key.empty() && !live_api_secret.empty(); }

    static std::string defaultPath();
    static AlpacaCredentials load(const std::string& path = defaultPath());

    // Writes this struct to disk at `path` (default: the same location
    // load() reads from). For the in-app credentials-entry UI, so a
    // packaged build doesn't require anyone to hand-edit JSON --
    // throws std::runtime_error on a write failure (e.g. unwritable
    // home directory).
    void save(const std::string& path = defaultPath()) const;
};
