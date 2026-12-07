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

// Verbatim port of the original AutoTraderBot from
// paperyahootraderfinal.py (the Python app this project started from),
// before Phase 6-8 changes diverged the C++ port's strategy: no
// blended 120s/5min lowball target, no trend-reversal trailing stop,
// no AccountRiskManager gating, a plain percentage stop-loss instead
// of a dollar-threshold panic circuit breaker tied to an account-wide
// kill switch. Added as a separate, selectable Strategy (toggled in
// the UI) rather than folded into AutoTraderBot, at the user's
// explicit request for a true side-by-side comparison against the
// strategy that has since evolved in the C++ port.
//
// Deliberately duplicates AutoTraderBot's research/discovery/
// sentiment/weekly-trend machinery rather than sharing it — that
// machinery is private to AutoTraderBot (Phase 2's Strategy interface
// never exposed a reusable seam for it, since this is the first time
// a second concrete strategy has actually needed it) and the Python
// original has it as one self-contained class too, which this port
// mirrors class-for-class rather than introducing a shared base this
// phase.
class ClassicSwingBot : public Strategy {
public:
    ClassicSwingBot(BrokerInterface& broker, MarketData& market,
                    MarketCache& market_cache);

    bool enabled = false;
    double trade_dollars = 1000.0;
    double take_profit_pct = 3.0;
    double stop_loss_pct = -2.0;
    int max_positions = 5;
    double cooldown_sec = 30.0;
    double research_sec = 90.0;
    bool auto_discover = true;
    double discover_sec = 120.0;
    int discover_min_sentiment = 2;
    double swing_window_sec = 300.0;
    double aggressiveness = 0.3;
    double profit_lock_dollars = 5.0;
    double momentum_guard_pct = 0.15;
    double panic_loss_dollars = -50.0;
    double min_loss_exit_age_sec = 300.0;

    std::deque<std::string> log; // newest first, capped
    std::function<void()> on_update;
    std::function<void(const std::string&, bool select)> open_symbol_cb;

    GeneticTuner tuner;

    void evaluate(const std::string& symbol, double live_price) override;
    void maybeDiscover();

    // Shared account-wide manual override (see ManualOverride.h) --
    // not wired up unless main.cpp calls this.
    void setManualOverride(ManualOverride& overrides) { overrides_ = &overrides; }

    bool isEnabled() const override { return enabled; }
    void setEnabled(bool e) override { enabled = e; }
    std::string name() const override { return "ClassicSwing"; }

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
    std::map<std::string, std::string> weekly_trend_;
    std::map<std::string, double> weekly_trend_ts_;
    std::set<std::string> weekly_fetching_;
    double last_discover_ts_ = 0.0;
    bool discovering_ = false;
    std::map<std::string, double> last_status_ts_;
    double status_interval_sec_ = 60.0;

    void note(const std::string& msg);
    bool onCooldown(const std::string& symbol);
    void markTraded(const std::string& symbol);
    int openPositionCount();

    double effectiveCooldown() const;
    double swingBufferPct() const;
    int minBuySentiment() const;

    bool needsResearch(const std::string& symbol);
    void research(const std::string& symbol);
    void scoreHeadlines(const std::string& symbol, const std::vector<NewsItem>& items);

    void recordPrice(const std::string& symbol, double price);
    std::vector<double> windowedPrices(const std::string& symbol);
    bool swingRange(const std::string& symbol, double& low, double& high);
    bool swingAverage(const std::string& symbol, double& avg);
    double recentMomentumPct(const std::string& symbol, double lookback_sec = 20.0);
    bool recentRange120s(const std::string& symbol, double& low, double& high);

    bool needsWeeklyRefresh(const std::string& symbol);
    void maybeRefreshWeeklyTrend(const std::string& symbol);
    std::string weeklyTrendFor(const std::string& symbol);

    void maybeLogStatus(const std::string& symbol, const std::string& msg);
    void trackFills(const std::string& symbol);

    bool standingAutobotOrder(const std::string& symbol, const std::string& side, Order*& out);
    void buyLow(const std::string& symbol, double live_price, double swing_avg, int sentiment);
    void sellHigh(const std::string& symbol, Position pos, double swing_high);
    void sellAtPeak(const std::string& symbol, Position pos, double peak);
    void sellAll(const std::string& symbol, double price, Position pos, const std::string& reason);
};
