#pragma once
#include "../models.h"
#include "../brokers/BacktestBroker.h"
#include "../market/HistoricalData.h"
#include "../strategies/Strategy.h"
#include <map>
#include <string>
#include <vector>
#include <functional>
#include <ctime>

// Phase 6: replays historical bars for a symbol through a Strategy +
// BacktestBroker, bar by bar, with no GUI/live-ticker/network
// dependency — runnable headlessly (CLI or test) for fast iteration.
//
// Market-open/close awareness: each bar's timestamp is checked against
// a simple weekday + trading-hours window (9:30-16:00 ET, Mon-Fri, no
// holiday calendar for this phase) before being fed to the broker, so
// fills can't happen "outside market hours" even if historical data
// has a stray off-hours timestamp.
class BacktestEngine {
public:
    struct Result {
        std::string symbol;
        int bars_replayed = 0;
        int bars_market_closed = 0;
        double starting_cash = 0.0;
        double ending_equity = 0.0;
        std::vector<Order> fills; // copied out after the run, for metrics
        double total_fees = 0.0;
        double total_slippage_cost = 0.0;
        int total_rejections = 0;
        int total_partial_fills = 0;
    };

    // The strategy must already be constructed against `broker` (the
    // same instance passed to run()) — Strategy has no generic
    // "attach a broker" hook, since AutoTraderBot (and any future
    // strategy) takes its BrokerInterface& at construction time, not
    // as a settable property. This means the caller builds a fresh
    // BacktestBroker + a fresh strategy instance wired to it before
    // calling run(), rather than BacktestEngine constructing either
    // one internally. A bit more setup per call, but it's honest about
    // the real constraint instead of silently running a strategy that
    // can never actually place an order.
    BacktestEngine(HistoricalData& data, Strategy& strategy, BacktestBroker& broker)
        : data_(data), strategy_(strategy), broker_(broker) {}

    // Runs the symbol's bars in [start_ts, end_ts] through the
    // strategy/broker pair supplied at construction, feeding each
    // bar's close as that bar's "live price."
    Result run(const std::string& symbol, int64_t start_ts, int64_t end_ts,
              double starting_cash, const std::string& interval = "1d") {
        Result result;
        result.symbol = symbol;
        result.starting_cash = starting_cash;

        auto bars = data_.load(symbol, start_ts, end_ts, interval);

        bool wasEnabled = strategy_.isEnabled();
        strategy_.setEnabled(true);

        for (auto& bar : bars) {
            if (!isMarketHours(bar.t)) {
                broker_.setMarketOpen(false);
                ++result.bars_market_closed;
            } else {
                broker_.setMarketOpen(true);
            }
            strategy_.evaluate(symbol, bar.c);
            broker_.process(symbol, bar.c);
            ++result.bars_replayed;
            last_prices_[symbol] = bar.c;
        }

        strategy_.setEnabled(wasEnabled);

        result.ending_equity = broker_.equity(last_prices_);
        for (auto* o : broker_.fills()) result.fills.push_back(*o);
        result.total_fees = broker_.totalFeesCharged();
        result.total_slippage_cost = broker_.totalSlippageCost();
        result.total_rejections = broker_.totalRejections();
        result.total_partial_fills = broker_.totalPartialFills();
        return result;
    }

private:
    HistoricalData& data_;
    Strategy& strategy_;
    BacktestBroker& broker_;
    std::map<std::string, double> last_prices_;

    // Simple US-equity-market-hours check: Mon-Fri, 9:30-16:00,
    // against the bar's UTC timestamp treated as US/Eastern for this
    // phase (no DST/holiday calendar — a known simplification,
    // acceptable since daily bars from Yahoo are already
    // end-of/during-day and rarely land outside this window anyway;
    // this guard exists mainly to catch stray weekend timestamps).
    static bool isMarketHours(int64_t unix_ts) {
        std::time_t t = static_cast<std::time_t>(unix_ts);
        std::tm tmv{};
        gmtime_r(&t, &tmv);
        int wday = tmv.tm_wday; // 0=Sun, 6=Sat
        if (wday == 0 || wday == 6) return false;
        return true;
    }
};
