#pragma once
#include "../brokers/PaperBroker.h"
#include "../autotrader_bot.h"
#include "ManualOverride.h"
#include "EquitySamplePoint.h"
#include <deque>
#include <map>
#include <string>
#include <vector>

// Phase 7 follow-up: saves/restores paper-trading state (accounts,
// positions, order history, bot settings, GA genome) to a JSON file
// on disk so progress survives closing and reopening the app —
// without this, every launch started from the same $10,000 default
// every time.
//
// Deliberately scoped to PaperBroker, not BrokerInterface — restoring
// a mirrored Account/Position/order history only makes sense for a
// locally-authoritative broker; EtradeBroker's state of record lives
// on E*TRADE's servers, not in a local save file.
class PersistenceStore {
public:
    // Defaults to ~/.cpptrader_state.json — overridable for tests.
    explicit PersistenceStore(std::string path = defaultPath());

    // Writes broker accounts + bot settings/GA genome to disk.
    // Throws std::runtime_error on a write failure (caller decides
    // whether that's worth surfacing to the user or swallowing).
    // open_symbols is optional -- an empty list just means no tabs
    // were open (or the caller doesn't track them), not an error.
    // overrides is optional (nullptr = don't save manual overrides,
    // for callers/tests that don't use that feature).
    // equity_history is optional (nullptr = don't save it) -- the
    // Dashboard's profit timeline chart's full history, so it survives
    // restarts instead of resetting to "gathering history..." every
    // time the app is relaunched.
    // sentiment_cache is optional (nullptr = don't save it) -- every
    // symbol's accumulated sentiment score/headline/seen-article set,
    // so the bot's "opinion" of a symbol carries forward across
    // restarts instead of starting from zero every run even though the
    // underlying articles haven't gone anywhere. Caller passes
    // bot.sentimentCacheSnapshot() (non-const, so can't be taken from
    // inside this const method).
    void save(const PaperBroker& broker, const AutoTraderBot& bot,
             const std::vector<std::string>& open_symbols = {},
             const ManualOverride* overrides = nullptr,
             const std::deque<EquitySamplePoint>* equity_history = nullptr,
             const std::map<std::string, AutoTraderBot::SentimentCacheEntry>* sentiment_cache = nullptr) const;

    // Returns false (no-op) if the file doesn't exist yet — a fresh
    // install/first launch, not an error. Throws std::runtime_error on
    // a malformed file (so a corrupted save doesn't silently produce
    // a half-restored, inconsistent bot state). out_open_symbols is
    // populated with whatever symbol tabs were open at save time (may
    // be empty even on a successful load, for saves made before this
    // field existed, or if nothing was open). out_overrides, if
    // provided, is populated with every saved manual override.
    bool load(PaperBroker& broker, AutoTraderBot& bot,
             std::vector<std::string>* out_open_symbols = nullptr,
             ManualOverride* out_overrides = nullptr,
             std::deque<EquitySamplePoint>* out_equity_history = nullptr,
             std::map<std::string, AutoTraderBot::SentimentCacheEntry>* out_sentiment_cache = nullptr) const;

    static std::string defaultPath();

private:
    std::string path_;
};
