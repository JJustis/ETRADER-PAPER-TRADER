#pragma once
#include "../brokers/PaperBroker.h"
#include "../autotrader_bot.h"
#include <string>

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
    void save(const PaperBroker& broker, const AutoTraderBot& bot) const;

    // Returns false (no-op) if the file doesn't exist yet — a fresh
    // install/first launch, not an error. Throws std::runtime_error on
    // a malformed file (so a corrupted save doesn't silently produce
    // a half-restored, inconsistent bot state).
    bool load(PaperBroker& broker, AutoTraderBot& bot) const;

    static std::string defaultPath();

private:
    std::string path_;
};
