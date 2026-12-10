#pragma once
#include "brokers/BrokerInterface.h"
#include "market/MarketData.h"
#include "market/MarketCache.h"
#include "strategies/GeneticTuner.h"
#include "strategies/Strategy.h"
#include "strategies/StrategySignal.h"
#include "core/DecisionManager.h"
#include "risk/AccountRiskManager.h"
#include "core/ManualOverride.h"
#include <deque>
#include <map>
#include <set>
#include <string>
#include <functional>
#include <mutex>

// Pure swing-range trading, ported from AutoTraderBot in
// paperyahootraderfinal.py:
//  - Rests a limit BUY below the 5-min average price (never at the
//    live price), rejected if unreachable against the last 120s of
//    real trades.
//  - Rests a limit SELL near the recent swing high while holding.
//  - Never exits at a loss until the position is >= min_loss_exit_age_sec
//    old; then force-exits regardless of P/L.
//  - Profit-lock: sells immediately once unrealized P/L hits a dollar
//    threshold.
//  - 20-week trend gate blocks new buys when the long-term trend is down.
//  - Headline sentiment (keyword scan, cached per-symbol) nudges entries.
//  - GeneticTuner evolves buffer/cooldown/momentum-guard from real P/L.
//
// This is "SwingRangeStrategy" conceptually — it implements Strategy
// so a future multi-strategy coordinator (Phase 5) can hold a
// std::vector<Strategy*> without caring that this one also happens to
// own research/discovery/GA machinery that a simpler strategy
// wouldn't need. The class keeps its original name (rather than being
// renamed/relocated to strategies/SwingRangeStrategy) because it also
// does orchestration work — research scheduling, weekly-trend
// fetching, symbol discovery — that the other Phase 4 strategies will
// NOT each reimplement; that shared machinery is a reason to keep this
// as one of "the bots," not purely a drop-in Strategy.
class AutoTraderBot : public Strategy {
public:
    AutoTraderBot(BrokerInterface& broker, MarketData& market,
                 MarketCache& market_cache, DecisionManager& decisions,
                 AccountRiskManager& risk);

    // Live broker switch (Paper / Alpaca-Paper / Alpaca-Live / E*TRADE)
    // without restarting the app. Clears cooldowns/open-trade tracking
    // tied to the OLD broker's orders/positions first -- those IDs and
    // timestamps mean nothing against a different broker's account,
    // and holding onto them could make e.g. onCooldown() or trackFills()
    // reference state that no longer corresponds to anything real.
    // price_history_/sentiment/weekly-trend caches are left alone since
    // those are market-data observations, not broker-account state.
    void setBroker(BrokerInterface& broker);

    // Optional shared override system (see ManualOverride.h) -- not
    // wired up unless main.cpp calls this; nullptr means "behave
    // exactly as before this feature existed." Account-wide, not
    // owned by this bot, so switching the active strategy doesn't
    // clear or bypass an override the user set.
    void setManualOverride(ManualOverride& overrides) { overrides_ = &overrides; }

    bool enabled = false;
    double trade_dollars = 1000.0;
    double take_profit_pct = 3.0;
    int max_positions = 5;
    double cooldown_sec = 30.0;
    double research_sec = 90.0;
    bool auto_discover = true;
    double discover_sec = 120.0;
    int discover_min_sentiment = 2;
    // Separate from the sentiment-only discovery pass above -- scans
    // the same trending list every 6 minutes for symbols that are BOTH
    // showing decent news sentiment AND exhibiting high intraday
    // volatility or a strong upward move, catching momentum plays a
    // sentiment-only pass could flag too permissively or miss the
    // "why now" timing on.
    double discover_volatile_sec = 360.0;
    double discover_min_volatility_pct = 3.0; // today's (high-low)/low, as a percent
    double discover_min_rise_pct = 2.0;       // today's %-change vs previous close, must be positive and at least this
    double swing_window_sec = 300.0;
    double aggressiveness = 0.3;
    double profit_lock_dollars = 5.0;
    // A fresh position still holds out for the full profit_lock_dollars
    // (or the swing-high target). Once a position has been open
    // min_loss_exit_age_sec (the same 300s window the loss-side "stop
    // waiting" rule uses) without reaching that, settle for this
    // smaller guaranteed gain instead of continuing to hold out for
    // one that may never come -- same spirit as the loss-side 300s
    // rule, just for the profit side.
    double aged_profit_take_dollars = 3.0;
    // Positions opened in a confirmed (20wk AND 1yr) downtrend sell the
    // instant price reaches this %-above-cost, racing the existing
    // min_loss_exit_age_sec-based rules below (whichever condition is
    // met first wins) -- a confirmed downtrend doesn't get to hold out
    // for the normal swing-high/full profit-lock target, since the
    // long-term direction isn't in the position's favor.
    double downtrend_sell_rise_pct = 1.0;
    // 20wk-down used to hard-block new buys outright. Now a CONFIRMED
    // downtrend (20wk AND 1yr both down) is allowed to buy via the
    // normal lowball entry -- just exits at downtrend_sell_rise_pct
    // instead of the usual target. An unconfirmed down reading (only
    // one of the two agrees, or 1yr data isn't available yet) falls
    // back to the old safer behavior of blocking the buy.
    double min_loss_exit_age_sec = 300.0;
    double panic_loss_pct = -5.0;     // sell immediately if unrealized % loss crosses this
    double panic_loss_dollars = -50.0; // sell immediately if unrealized $ loss crosses this

    // Fast-drop panic: separate from the total-unrealized-loss check
    // above, which only fires once the WHOLE position is deep enough
    // underwater -- a position that was, say, +$10 ten seconds ago
    // and is now flat wouldn't trip panic_loss_dollars at all (it's
    // not a loss yet), even though it just gave back $10 in 20
    // seconds, which is exactly the kind of fast reversal a panic
    // check should catch. Fires if position VALUE has dropped by at
    // least this many dollars within fast_drop_window_sec, regardless
    // of whether unrealized P/L is currently positive or negative.
    double fast_drop_dollars = 5.0;
    double fast_drop_window_sec = 20.0;

    // Trend-reversal trailing stop: once the position has pulled
    // ahead by at least trend_reversal_arm_dollars, track the peak
    // price seen while holding and exit the instant live price
    // retraces trend_reversal_dollars or trend_reversal_pct (whichever
    // triggers first) below that peak -- catches a stock "starting to
    // fail" and gets out before the whole gain (or $5, whichever is
    // less) round-trips back to even. Independent of profit_lock_dollars
    // (a fixed target) and panic_loss_* (a fixed floor) -- this one
    // moves with the peak.
    double trend_reversal_dollars = 5.0;
    double trend_reversal_pct = 1.0;
    double trend_reversal_arm_dollars = 1.0;

    std::deque<std::string> log; // newest first, capped
    std::function<void()> on_update;
    // Set by main.cpp to UiApp::pollRemoteBrokerNow() -- lets a forced
    // market sell (profit-lock, panic, etc.) get its fill confirmed
    // immediately instead of waiting up to 5s for the next scheduled
    // poll, closing the "paper trader applies instantly, Alpaca
    // doesn't feel like it does" gap. nullptr-safe (no-ops if unset,
    // e.g. in tests that construct AutoTraderBot without a UiApp).
    std::function<void()> request_immediate_poll;
    std::function<void(const std::string&, bool select)> open_symbol_cb;
    std::function<std::set<std::string>()> open_symbols_cb;

    GeneticTuner tuner;

    // Call once per tick per watched symbol with its live price.
    void evaluate(const std::string& symbol, double live_price) override;
    void maybeDiscover();
    void maybeDiscoverVolatile();

    bool isEnabled() const override { return enabled; }
    void setEnabled(bool e) override { enabled = e; }
    std::string name() const override { return "SwingRange"; }

    // Everything the UI needs to show live strategy state for one
    // symbol's tab — a single locked snapshot instead of several
    // separate (previously unlocked, racy) accessors.
    struct Snapshot {
        int sentiment = 0;
        std::string sentiment_headline;
        bool has_swing = false;
        double swing_low = 0, swing_high = 0, swing_avg = 0;
        std::string weekly_trend; // "" = unknown yet
        bool holding = false;
        double trade_age_sec = 0;
        double trade_peak = 0;
        bool on_cooldown = false;
    };
    Snapshot snapshot(const std::string& symbol);

    // Article-cache persistence: sentiment scores/headlines/seen-
    // headline sets are otherwise in-memory only and reset to empty on
    // every restart, meaning the bot's "opinion" of every symbol starts
    // from zero each run even though the actual articles behind that
    // opinion haven't gone anywhere. Saved/restored by PersistenceStore
    // alongside everything else so sentiment carries forward across
    // restarts instead of starting blank -- re-scored by maybeDiscover/
    // research() as usual going forward, this just seeds that state
    // from what was already known rather than discarding it.
    struct SentimentCacheEntry {
        int score = 0;
        std::string headline;
        std::set<std::string> seen_headlines;
    };
    std::map<std::string, SentimentCacheEntry> sentimentCacheSnapshot();
    void restoreSentimentCache(const std::map<std::string, SentimentCacheEntry>& cache);

private:
    BrokerInterface* broker_;
    ManualOverride* overrides_ = nullptr;
    void handleManualOverride(const std::string& symbol, double live_price, Position pos);
    MarketData& market_;
    MarketCache& market_cache_;
    DecisionManager& decisions_;
    AccountRiskManager& risk_;
    std::mutex mu_; // guards shared maps touched by background threads

    std::map<std::string, double> last_trade_ts_;
    std::map<std::string, double> last_research_ts_;
    // For remote brokers, the same anchor is evaluated many times while it
    // remains fresh. Keep its provider timestamp so one quote cannot count
    // as dozens of swing samples.
    std::map<std::string, double> last_recorded_source_ts_;
    std::map<std::string, int> sentiment_score_;
    std::map<std::string, std::string> sentiment_headline_;
    std::map<std::string, std::set<std::string>> seen_headlines_;
    std::map<std::string, std::deque<std::pair<double,double>>> price_history_; // ts, price
    std::map<std::string, double> open_trade_ts_;
    std::map<std::string, double> open_trade_peak_; // highest price seen while holding

    // App/process start time -- drives the "hold 10 min instead of 5
    // if the program just started" grace period below, since a
    // freshly-launched app's 5-min rolling window is itself still
    // warming up and a position opened in that window deserves a
    // little extra patience before the normal minimum hold applies.
    double process_start_ts_;
    static constexpr double kStartupGraceSec = 900.0; // 15 min "just started" window
    static constexpr double kMinHoldSec = 300.0;       // 5 min normal minimum hold
    static constexpr double kMinHoldStartupSec = 600.0; // 10 min during startup grace

    // Penny-chase: if a resting BUY hasn't filled after a short wait,
    // nudge its limit up by a cent at a time (capped at the current
    // 5-min high so the chase can never turn into an overpay) instead
    // of leaving it resting unreachable or jumping straight to the
    // much-higher 120s-low fallback. Tracks the last time this symbol's
    // buy order was nudged so nudges happen gradually, not every tick.
    std::map<std::string, double> last_buy_nudge_ts_;
    static constexpr double kBuyNudgeIntervalSec = 15.0;
    static constexpr double kBuyNudgeStepDollars = 0.01;

    // 5-day flat/near-breakeven trend override: if a symbol's last 5
    // daily bars' highs/lows net out to flat or a loss of 0.1% or less,
    // target whichever high price level actually RECURRED (appeared on
    // more than one of those days) instead of the normal 5-min rolling
    // high, and extend the max hold to 28 hours so the position can
    // wait for that level to reappear the next trading day. Cached per
    // symbol alongside a timestamp so this isn't refetched every tick.
    struct FlatTrendInfo {
        bool computed = false;
        bool is_flat = false;        // true if the 5-day net change qualifies
        double recurring_high = 0.0; // 0 if no level actually recurred
        double computed_ts = 0.0;
    };
    std::map<std::string, FlatTrendInfo> flat_trend_cache_;
    static constexpr double kFlatTrendRefreshSec = 3600.0; // recheck hourly
    static constexpr double kFlatTrendMaxNetPct = 0.1;
    static constexpr double kFlatTrendMaxHoldSec = 28.0 * 3600.0; // 28 hours
    // Returns a COPY (not a reference) -- the real value is refreshed
    // asynchronously on a background thread and written back into
    // flat_trend_cache_ under mu_, so a long-lived reference into the
    // map here could be invalidated by that write from another thread.
    FlatTrendInfo flatTrendSnapshot(const std::string& symbol);
    std::map<std::string, std::string> weekly_trend_; // "up"|"down"|"flat"
    std::map<std::string, double> weekly_trend_ts_;
    std::map<std::string, std::string> yearly_trend_; // "up"|"down"|"flat"
    std::map<std::string, double> yearly_trend_ts_;
    std::map<std::string, bool> yearly_had_big_dip_; // true if 1yr history dipped 10%+ off its peak
    std::set<std::string> yearly_fetching_;
    std::set<std::string> weekly_fetching_;
    double last_discover_ts_ = 0.0;
    bool discovering_ = false;
    double last_discover_volatile_ts_ = 0.0;
    bool discovering_volatile_ = false;
    std::map<std::string, double> last_status_ts_;
    double status_interval_sec_ = 60.0;

    void note(const std::string& msg);
    bool onCooldown(const std::string& symbol);
    void markTraded(const std::string& symbol);
    int openPositionCount();

    double effectiveCooldown() const;
    double swingBufferPct() const;
    double effectiveMomentumGuard() const;
    int minBuySentiment() const;

    bool needsResearch(const std::string& symbol);
    void research(const std::string& symbol); // spawns background thread
    void scoreHeadlines(const std::string& symbol, const std::vector<NewsItem>& items);

    void recordPrice(const std::string& symbol, double price,
                     double source_ts = 0.0);
    std::vector<double> windowedPrices(const std::string& symbol);
    bool swingRange(const std::string& symbol, double& low, double& high);
    bool swingAverage(const std::string& symbol, double& avg);

    // swingRange()/swingAverage() read a CONTINUOUSLY sliding 5-min
    // window, so calling them fresh every 0.5s tick means the buy/sell
    // targets drift almost constantly -- partly what made standing
    // orders get cancelled-and-repriced before they could fill (the
    // cancel-vs-already-fillable guards elsewhere help, but a target
    // that never holds still for more than a tick or two still thrashes
    // more than necessary). cachedSwingSnapshot() instead refreshes the
    // low/high/avg on a fixed 5-minute cadence per symbol and holds
    // that value steady in between, regardless of how often evaluate()
    // itself runs.
    struct SwingSnapshot {
        bool has_range = false, has_avg = false;
        double low = 0, high = 0, avg = 0;
        double computed_ts = 0;
    };
    std::map<std::string, SwingSnapshot> swing_snapshot_;
    // 60s (was 300s) -- the user found the 5-min cadence let a buy
    // order rest against a 5-min low that had gone stale (price moved
    // on, the real current low is now higher), resting unreachable for
    // up to 5 minutes before ever re-checking. The actual swing WINDOW
    // is still 5 minutes (swing_window_sec) -- only how often that
    // window's low/high/avg get recomputed changed.
    static constexpr double kSwingRefreshSec = 60.0;
    const SwingSnapshot& cachedSwingSnapshot(const std::string& symbol);
    // 90s default (was 20s) -- a 20s window could see "calm" in the
    // gaps between pushes of a multi-minute breakout, letting a buy
    // through mid-rally instead of catching a genuine dip. 90s is
    // long enough to reflect a sustained climb while still being much
    // shorter than the 5-min swing window the rest of the strategy
    // is built around.
    double recentMomentumPct(const std::string& symbol, double lookback_sec = 90.0);
    bool recentRange120s(const std::string& symbol, double& low, double& high);
    // Generalized window-range helper (recentRange120s wraps this with
    // window_sec=120.0) -- used directly with window_sec=30.0 for the
    // instant-buy trigger: when a standing BUY order's limit has been
    // reached, the actual fill price should be the lowest real print
    // in the last 30s, not just the standing order's own limit price
    // (which could be stale relative to an even lower recent dip).
    bool recentRangeWindow(const std::string& symbol, double window_sec, double& low, double& high);

    // Converts an already-resting BUY limit order to an immediate
    // market-equivalent fill at the lowest price seen in the last 30s,
    // the instant live price confirms the dip has actually reached
    // that order's limit -- rather than waiting for Alpaca's own book
    // to match the resting limit naturally. Scoped to symbols that
    // ALREADY have an open buy order (not a new-entry trigger).
    void maybeInstantBuyOnDip(const std::string& symbol, double live_price);

    // Symmetric to maybeInstantBuyOnDip(), for the sell side: scoped
    // to symbols with an already-resting SELL order only (checked via
    // standingAutobotOrder, not via held positions -- "not positions")
    // -- the moment live price rises to/above that order's limit,
    // force the sale at the HIGHEST price seen in the last 30s (the
    // best available exit, not just whatever live price happened to
    // be at the instant of trigger) instead of waiting for the
    // resting limit to match on the broker's own book.
    void maybeInstantSellOnRise(const std::string& symbol, double live_price);

    // True if this symbol's price has dropped by at least
    // fast_drop_dollars (in per-share terms * current shares held) at
    // some point within fast_drop_window_sec. Looks for the single
    // worst drop from any earlier point in the window to the current
    // price, not just window-start vs. now, so a spike-then-partial-
    // recovery still counts as a fast drop even if the two endpoints
    // alone wouldn't show it.
    bool fastDropDetected(const std::string& symbol, double live_price, int shares, double& dropDollars);

    bool needsWeeklyRefresh(const std::string& symbol);
    void maybeRefreshWeeklyTrend(const std::string& symbol);
    std::string weeklyTrendFor(const std::string& symbol);

    // 1-year counterpart to the 20-week trend above -- same up/down/
    // flat classification, computed from 1yr/1wk bars instead of the
    // weekly_bars() endpoint. A confirmed long-term trend (both the
    // 20wk AND 1yr readings agreeing) drives two things: an uptrend is
    // a stronger Discover candidate (so long as it hasn't dipped 10%+
    // off its peak within that history -- a "hike then crash" pattern,
    // not a clean trend), and a confirmed downtrend REPLACES the old
    // hard block on new buys with a lowball entry plus a tight 1%-
    // above-cost sell target that races the existing 300s-age rules
    // (whichever condition is met first wins).
    bool needsYearlyRefresh(const std::string& symbol);
    void maybeRefreshYearlyTrend(const std::string& symbol);
    std::string yearlyTrendFor(const std::string& symbol);
    // True only when 20wk AND 1yr both read "up" AND the 1yr history
    // never dipped 10%+ off its running peak (a real sustained climb,
    // not one that gave most of it back at the end).
    bool confirmedUptrend(const std::string& symbol);
    // True only when 20wk AND 1yr both read "down".
    bool confirmedDowntrend(const std::string& symbol);

    void maybeLogStatus(const std::string& symbol, const std::string& msg);
    void trackFills(const std::string& symbol);

    // These build a StrategySignal describing the desired trade and
    // submit() it to the DecisionManager — they no longer call the
    // broker themselves. consumeDecision() is what actually places
    // orders, after decide() has had a chance to weigh this
    // strategy's signal against any others registered for the symbol.
    void buyLow(const std::string& symbol, double live_price, double swing_avg, int sentiment,
               double swing_low_5min = 0.0, double swing_high = 0.0, bool have_high = false);
    void sellHigh(const std::string& symbol, Position pos, double swing_high);
    void sellAll(const std::string& symbol, double price, Position pos, const std::string& reason);
    void consumeDecision(const std::string& symbol, double live_price);
    bool standingAutobotOrder(const std::string& symbol, const std::string& side, Order*& out);
};
