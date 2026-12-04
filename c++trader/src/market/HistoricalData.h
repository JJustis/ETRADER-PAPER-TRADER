#pragma once
#include "../models.h"
#include "MarketData.h"
#include <map>
#include <string>
#include <vector>

// Phase 6: loads and caches historical bars for backtesting, separate
// from the live QuoteProvider path (MarketData::quote() /
// UiApp::requestQuote() are for the live app; this is for replaying
// history through a Strategy + BacktestBroker). Caching matters here
// because a backtest run will ask for the same symbol's bars
// repeatedly (once per strategy variant, once per train/validation/
// out-of-sample split) and Yahoo's endpoint shouldn't be hit again
// for data that doesn't change.
class HistoricalData {
public:
    explicit HistoricalData(MarketData& market) : market_(market) {}

    // range/interval use the same conventions as MarketData::
    // history_bars ("1y"/"2y"/"5y"/"max", "1d"/"1wk"). Returns bars
    // already filtered to [start_ts, end_ts] (unix seconds) — fetches
    // the widest range that could contain the window, then trims
    // locally rather than guessing a Yahoo range string from two
    // timestamps.
    std::vector<Bar> load(const std::string& symbol, int64_t start_ts,
                          int64_t end_ts, const std::string& interval = "1d") {
        std::string key = symbol + "|" + interval;
        auto it = cache_.find(key);
        if (it == cache_.end()) {
            std::string range = interval == "1wk" ? "5y" : "2y";
            std::vector<Bar> bars = market_.history_bars(symbol, range, interval);
            it = cache_.emplace(key, std::move(bars)).first;
        }

        std::vector<Bar> windowed;
        for (auto& b : it->second) {
            if (b.t >= start_ts && b.t <= end_ts) windowed.push_back(b);
        }
        return windowed;
    }

    void clearCache() { cache_.clear(); }
    bool isCached(const std::string& symbol, const std::string& interval) const {
        return cache_.count(symbol + "|" + interval) > 0;
    }

    // Test/offline seam: seed the cache directly instead of fetching,
    // so backtests (and this class's own tests) can run against known
    // fixture data without a network call.
    void seed(const std::string& symbol, const std::string& interval,
             std::vector<Bar> bars) {
        cache_[symbol + "|" + interval] = std::move(bars);
    }

private:
    MarketData& market_;
    std::map<std::string, std::vector<Bar>> cache_;
};
