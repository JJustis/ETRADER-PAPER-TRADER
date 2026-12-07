#pragma once
#include "../brokers/BrokerInterface.h"
#include "../market/MarketData.h"
#include "../market/MarketCache.h"
#include "GeneticTuner.h"
#include "Strategy.h"
#include "../core/ManualOverride.h"
#include <deque>
#include <map>
#include <set>
#include <string>
#include <functional>
#include <mutex>

// Third strategy option (my own design, not a port of anything):
// volatility-adaptive mean reversion. The existing "Current" strategy
// uses a fixed buffer_pct discount off the average regardless of how
// much a symbol actually moves, which produces targets that are too
// tight for a choppy name (AMC-style) and needlessly wide for a calm
// one -- this strategy instead measures each symbol's OWN recent
// realized volatility and scales the buy/sell discount/premium from
// that, so the same knob behaves sensibly across very different
// stocks.
//
// Also addresses the "guaranteed loss" problem by construction rather
// than as a bolted-on guard: both the buy target (below average) and
// sell target (above average) are derived from the SAME volatility
// measurement, so the gap between them is the realized spread this
// symbol has actually been producing recently. If that spread doesn't
// clear min_profit_pct after accounting for the trade, the symbol is
// skipped entirely this cycle -- it's "too calm right now," not a bet
// forced into a thin or negative edge.
//
// Deliberately duplicates the research/discovery/sentiment/
// weekly-trend machinery (same reasoning as ClassicSwingBot: that
// plumbing is private to AutoTraderBot, not exposed through a shared
// base this phase).
class VolAdaptiveBot : public Strategy {
public:
    VolAdaptiveBot(BrokerInterface& broker, MarketData& market,
                  MarketCache& market_cache);

    bool enabled = false;
    double trade_dollars = 1000.0;
    int max_positions = 5;
    double cooldown_sec = 20.0;
    double research_sec = 90.0;
    bool auto_discover = true;
    double discover_sec = 120.0;
    int discover_min_sentiment = 2;
    double vol_window_sec = 300.0; // window realized volatility is measured over

    // Volatility-scaling knobs: buy target = avg - (vol_pct * k_buy),
    // sell target = avg + (vol_pct * k_sell), where vol_pct is the
    // symbol's own average absolute %-move per sample over
    // vol_window_sec. Higher k = wider targets for the same measured
    // volatility.
    double k_buy = 1.5;
    double k_sell = 1.5;

    // A symbol is skipped entirely (no buy signal at all) unless the
    // implied spread between buy and sell targets clears this percent
    // -- "too calm right now to trade profitably," not a forced thin
    // trade.
    double min_profit_pct = 1.0;

    double profit_lock_dollars = 5.0;
    // Trailing stop also scales with volatility rather than a fixed
    // dollar amount: exits once price retraces
    // (vol_pct * trailing_stop_k) percent off its peak, once ahead by
    // at least min_profit_pct/2 (half the entry edge -- arms earlier
    // than a full profit-lock so a reversal doesn't erase the whole
    // targeted spread before this stop even engages).
    double trailing_stop_k = 1.0;
    double max_hold_sec = 600.0; // hard time-based exit regardless of P/L direction
    double panic_loss_pct = -5.0;
    double panic_loss_dollars = -50.0;

    std::deque<std::string> log;
    std::function<void()> on_update;
    std::function<void(const std::string&, bool select)> open_symbol_cb;

    GeneticTuner tuner; // reused for k_buy/k_sell/cooldown evolution, same genome shape

    void evaluate(const std::string& symbol, double live_price) override;
    void maybeDiscover();

    void setManualOverride(ManualOverride& overrides) { overrides_ = &overrides; }

    bool isEnabled() const override { return enabled; }
    void setEnabled(bool e) override { enabled = e; }
    std::string name() const override { return "VolAdaptive"; }

private:
    BrokerInterface& broker_;
    ManualOverride* overrides_ = nullptr;
    void handleManualOverride(const std::string& symbol, double live_price, Position pos);
    MarketData& market_;
    MarketCache& market_cache_;
    std::mutex mu_;

    std::map<std::string, double> last_trade_ts_;
    std::map<std::string, double> last_research_ts_;
    std::map<std::string, int> sentiment_score_;
    std::map<std::string, std::string> sentiment_headline_;
    std::map<std::string, std::set<std::string>> seen_headlines_;
    std::map<std::string, std::deque<std::pair<double,double>>> price_history_;
    std::map<std::string, double> open_trade_ts_;
    std::map<std::string, double> open_trade_peak_;
    double last_discover_ts_ = 0.0;
    bool discovering_ = false;
    std::map<std::string, double> last_status_ts_;
    double status_interval_sec_ = 60.0;

    void note(const std::string& msg);
    bool onCooldown(const std::string& symbol);
    void markTraded(const std::string& symbol);
    int openPositionCount();

    bool needsResearch(const std::string& symbol);
    void research(const std::string& symbol);
    void scoreHeadlines(const std::string& symbol, const std::vector<NewsItem>& items);

    void recordPrice(const std::string& symbol, double price);
    std::vector<double> windowedPrices(const std::string& symbol);

    // Average of the absolute %-change between consecutive samples in
    // the vol_window_sec window -- a simple realized-volatility proxy
    // that needs no external stats library.
    bool realizedVolatilityPct(const std::string& symbol, double& vol_pct);
    bool windowAverage(const std::string& symbol, double& avg);

    void maybeLogStatus(const std::string& symbol, const std::string& msg);
    void trackFills(const std::string& symbol);

    bool standingAutobotOrder(const std::string& symbol, const std::string& side, Order*& out);
    void buyLow(const std::string& symbol, double live_price, double avg, double vol_pct, int sentiment);
    void sellHigh(const std::string& symbol, Position pos, double avg, double vol_pct);
    void sellAll(const std::string& symbol, double price, Position pos, const std::string& reason);
};
