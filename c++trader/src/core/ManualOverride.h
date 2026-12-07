#pragma once
#include <map>
#include <mutex>
#include <optional>
#include <string>

// Manual price override, set from the Positions/watchlist right-click
// menu: "set my own buy/sell price for this symbol." While an
// override is active for a symbol, every bot (AutoTraderBot,
// ClassicSwingBot, VolAdaptiveBot) skips its own buy/sell targeting
// for that symbol entirely and instead places/maintains a single
// order at the exact price specified, sized to the given dollar
// amount -- the override replaces the bot's own decision for that
// symbol, it doesn't just nudge it.
//
// Shared (not owned by any one bot) and keyed by symbol only, not by
// which strategy is currently active -- the user's instruction was
// "should override all other choices for the stock in the
// autotrader," which this implements as account-wide: switching the
// Strategy dropdown does not clear or bypass an active override.
class ManualOverride {
public:
    struct Entry {
        std::optional<double> buy_price;
        std::optional<double> sell_price;
        double dollars = 0.0; // trade size for this symbol while the override is active
    };

    void set(const std::string& symbol, Entry entry) {
        std::lock_guard<std::mutex> lk(mu_);
        overrides_[symbol] = entry;
    }

    void clear(const std::string& symbol) {
        std::lock_guard<std::mutex> lk(mu_);
        overrides_.erase(symbol);
    }

    bool has(const std::string& symbol) const {
        std::lock_guard<std::mutex> lk(mu_);
        return overrides_.count(symbol) > 0;
    }

    // Returns a copy (not a reference) so callers don't need to hold
    // the lock while acting on it -- overrides are set rarely (a user
    // action) compared to how often evaluate() runs, so the copy cost
    // is irrelevant.
    std::optional<Entry> get(const std::string& symbol) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = overrides_.find(symbol);
        if (it == overrides_.end()) return std::nullopt;
        return it->second;
    }

    // Snapshot of every active override, keyed by symbol -- for
    // persistence (PersistenceStore) to save/restore all of them
    // across app restarts. Returns a copy for the same reason get()
    // does: callers shouldn't need to hold the lock while iterating.
    std::map<std::string, Entry> all() const {
        std::lock_guard<std::mutex> lk(mu_);
        return overrides_;
    }

private:
    mutable std::mutex mu_;
    std::map<std::string, Entry> overrides_;
};
