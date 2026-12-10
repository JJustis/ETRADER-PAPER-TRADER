#pragma once
#include "../models.h"
#include <map>
#include <mutex>
#include <string>
#include <chrono>

// Phase 3 requirement: "Never interpret a missing or stale quote as a
// valid trading opportunity." This cache is the single place that
// answers "do we actually have usable data for this symbol right
// now" — callers (the bot, the UI) check isTradable()/isStale() before
// acting on a price instead of each reimplementing their own
// freshness logic.
//
// Design note: this app simulates smooth price motion between real
// quote polls (LiveTicker's random walk, anchored to the last real
// Yahoo quote) — the same trick the original Python app used. A
// strict "only trade on this-instant real data" rule would mean the
// bot almost never trades, since real polls land every ~15s. Instead,
// staleness is judged on the ANCHOR's age (when did we last hear
// anything real from the provider for this symbol), not on whether
// the specific tick being evaluated right now was itself a real fetch.
// The bot can act on the current (possibly simulated) price as long as
// its anchor is fresh; if the anchor goes stale (feed down, symbol
// stopped returning data, network failure), isTradable() turns false
// regardless of how many simulated ticks have happened since.
//
// Thread-safe: real quotes arrive on background fetch threads (see
// MarketData's per-call-thread pattern) and are read from the main
// UI/bot-tick thread; simulated ticks happen on the main thread.
class MarketCache {
public:
    explicit MarketCache(double max_anchor_age_sec = 90.0)
        : max_anchor_age_sec_(max_anchor_age_sec) {}

    // Called whenever a real quote is fetched — resets the anchor
    // clock for this symbol.
    void updateAnchor(const std::string& symbol, const Quote& q) {
        std::lock_guard<std::mutex> lk(mu_);
        auto& e = cache_[symbol];
        e.last_real_quote = q;
        // A valid broker quote is authoritative and must be refreshed on
        // every poll. If the provider returned no usable bid/ask, preserve
        // the last derived display quote instead of wiping it out every
        // 15 seconds. The estimated flag makes sure callers never mistake
        // that derived value for an executable quote.
        if (!q.has_bid_ask || q.bid_ask_estimated) {
            e.last_real_quote.bid = e.derived_bid;
            e.last_real_quote.ask = e.derived_ask;
            e.last_real_quote.has_bid_ask = e.has_derived_bid_ask;
            e.last_real_quote.bid_ask_estimated = e.has_derived_bid_ask;
        }
        e.anchor_fetched_at = q.fetched_at;
        e.has_anchor = true;
    }

    // Overwrites just the anchor's bid/ask (and has_bid_ask), leaving
    // price/fetched_at/everything else untouched -- for
    // UiApp::refreshBidAskFromHistory()'s own 60s cadence, which is
    // intentionally decoupled from updateAnchor()'s per-quote-poll
    // cadence (~15s) so Bid/Ask hold steady for a full minute at a
    // time instead of jittering with every poll.
    void updateBidAsk(const std::string& symbol, double bid, double ask,
                      bool estimated = true) {
        std::lock_guard<std::mutex> lk(mu_);
        auto& e = cache_[symbol];
        e.derived_bid = bid;
        e.derived_ask = ask;
        e.has_derived_bid_ask = bid > 0.0 && ask > 0.0;
        // Never replace a valid executable broker quote with a derived
        // history estimate. The estimate remains available for display
        // only when no valid broker bid/ask exists.
        if (!e.last_real_quote.has_bid_ask || e.last_real_quote.bid_ask_estimated) {
            e.last_real_quote.bid = bid;
            e.last_real_quote.ask = ask;
            e.last_real_quote.has_bid_ask = e.has_derived_bid_ask;
            e.last_real_quote.bid_ask_estimated = estimated;
        }
    }

    // Called every tick with the current displayable price (real or
    // simulated) — does NOT reset the anchor clock, only tracks what
    // price is currently showing for UI/snapshot purposes.
    void updateCurrentPrice(const std::string& symbol, double price,
                            DataSource source) {
        std::lock_guard<std::mutex> lk(mu_);
        auto& e = cache_[symbol];
        e.current_price = price;
        e.current_source = source;
        e.current_updated_at = nowTs();
    }

    bool has(const std::string& symbol) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = cache_.find(symbol);
        return it != cache_.end() && it->second.has_anchor;
    }

    // True if we've never anchored this symbol, or the anchor is
    // older than max_anchor_age_sec_.
    bool isStale(const std::string& symbol) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = cache_.find(symbol);
        if (it == cache_.end() || !it->second.has_anchor) return true;
        return (nowTs() - it->second.anchor_fetched_at) > max_anchor_age_sec_;
    }

    // The gate AutoTraderBot uses before trading: must have a real
    // anchor, and that anchor must still be fresh.
    bool isTradable(const std::string& symbol) const {
        return has(symbol) && !isStale(symbol);
    }

    double anchorAgeSec(const std::string& symbol) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = cache_.find(symbol);
        if (it == cache_.end() || !it->second.has_anchor) return -1.0;
        return nowTs() - it->second.anchor_fetched_at;
    }

    // Return the most recent provider quote, rather than the current
    // display price. The latter may be a locally simulated ticker value
    // between polls and must not be used to decide whether a real remote
    // order crossed its cap.
    bool anchorPrice(const std::string& symbol, double& price) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = cache_.find(symbol);
        if (it == cache_.end() || !it->second.has_anchor) return false;
        price = it->second.last_real_quote.price;
        return price > 0;
    }

    bool anchorQuote(const std::string& symbol, Quote& quote) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = cache_.find(symbol);
        if (it == cache_.end() || !it->second.has_anchor) return false;
        quote = it->second.last_real_quote;
        return quote.price > 0 || quote.has_bid_ask;
    }

    // Current displayable price + its source (for the UI badge), not
    // gated on anchor freshness — this is "what's on screen right
    // now," separate from "is it safe to trade on."
    bool currentPrice(const std::string& symbol, double& price,
                      DataSource& source) const {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = cache_.find(symbol);
        if (it == cache_.end()) return false;
        price = it->second.current_price;
        source = it->second.current_source;
        return true;
    }

    void setMaxAnchorAge(double sec) { max_anchor_age_sec_ = sec; }
    double maxAnchorAge() const { return max_anchor_age_sec_; }

private:
    struct Entry {
        Quote last_real_quote;
        double anchor_fetched_at = 0.0;
        bool has_anchor = false;
        double current_price = 0.0;
        DataSource current_source = DataSource::Simulated;
        double current_updated_at = 0.0;
        double derived_bid = 0.0;
        double derived_ask = 0.0;
        bool has_derived_bid_ask = false;
    };

    mutable std::mutex mu_;
    std::map<std::string, Entry> cache_;
    double max_anchor_age_sec_;

    static double nowTs() {
        return std::chrono::duration<double>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }
};
