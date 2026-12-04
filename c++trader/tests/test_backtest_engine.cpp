#include "test_framework.h"
#include "../src/core/BacktestEngine.h"

namespace {
// Weekday unix timestamps (seconds), spaced one day apart. 1700000000
// is 2023-11-14 (Tue).
constexpr int64_t DAY = 86400;
constexpr int64_t T0 = 1700000000; // Tue

Bar bar(int64_t t, double c) {
    Bar b; b.t = t; b.o = b.h = b.l = b.c = c; return b;
}

// A trivial strategy wired to a real BrokerInterface at construction
// (same pattern AutoTraderBot uses) -- buys 1 share on the first
// evaluate() call it sees, never sells. Enough to exercise the engine
// end-to-end without needing AutoTraderBot's full live-app wiring
// (MarketData/MarketCache/DecisionManager).
class BuyOnceStrategy : public Strategy {
public:
    explicit BuyOnceStrategy(BrokerInterface& broker) : broker_(broker) {}

    void evaluate(const std::string& symbol, double live_price) override {
        if (!enabled_ || bought_) return;
        try {
            broker_.submitLimit(symbol, "BUY", 1, live_price);
            broker_.process(symbol, live_price);
            bought_ = true;
        } catch (...) {}
    }
    bool isEnabled() const override { return enabled_; }
    void setEnabled(bool e) override { enabled_ = e; }
    std::string name() const override { return "BuyOnce"; }

private:
    BrokerInterface& broker_;
    bool enabled_ = false;
    bool bought_ = false;
};
} // namespace

TEST(engine_replays_all_bars_in_window) {
    MarketData market;
    HistoricalData data(market);
    data.seed("AAPL", "1d", {
        bar(T0, 10.0), bar(T0 + DAY, 11.0), bar(T0 + 2 * DAY, 12.0)
    });
    BacktestConfig cfg;
    BacktestBroker broker(10000.0, cfg);
    BuyOnceStrategy strat(broker);
    BacktestEngine engine(data, strat, broker);
    auto result = engine.run("AAPL", T0, T0 + 2 * DAY, 10000.0, "1d");
    ASSERT_EQ(result.bars_replayed, 3);
}

TEST(engine_restores_strategy_enabled_state_after_run) {
    MarketData market;
    HistoricalData data(market);
    data.seed("AAPL", "1d", {bar(T0, 10.0)});
    BacktestConfig cfg;
    BacktestBroker broker(10000.0, cfg);
    BuyOnceStrategy strat(broker);
    strat.setEnabled(false);
    BacktestEngine engine(data, strat, broker);
    engine.run("AAPL", T0, T0, 10000.0);
    ASSERT_FALSE(strat.isEnabled()); // restored to pre-run state
}

TEST(engine_skips_weekend_bars_as_market_closed) {
    // T0 + 4 days = Saturday (Tue+4=Sat)
    int64_t satTs = T0 + 4 * DAY;
    MarketData market;
    HistoricalData data(market);
    data.seed("AAPL", "1d", {bar(T0, 10.0), bar(satTs, 10.5)});
    BacktestConfig cfg;
    BacktestBroker broker(10000.0, cfg);
    BuyOnceStrategy strat(broker);
    BacktestEngine engine(data, strat, broker);
    auto result = engine.run("AAPL", T0, satTs, 10000.0);
    ASSERT_EQ(result.bars_market_closed, 1);
}

TEST(engine_reports_starting_cash) {
    MarketData market;
    HistoricalData data(market);
    data.seed("AAPL", "1d", {bar(T0, 10.0)});
    BacktestConfig cfg;
    BacktestBroker broker(5000.0, cfg);
    BuyOnceStrategy strat(broker);
    BacktestEngine engine(data, strat, broker);
    auto result = engine.run("AAPL", T0, T0, 5000.0);
    ASSERT_NEAR(result.starting_cash, 5000.0, 0.001);
}

TEST(engine_executes_a_real_fill_through_the_strategy) {
    MarketData market;
    HistoricalData data(market);
    data.seed("AAPL", "1d", {bar(T0, 10.0)});
    BacktestConfig cfg;
    cfg.slippage_pct = 0.0;
    cfg.fee_per_trade = 0.0;
    cfg.partial_fill_prob = 0.0;
    cfg.rejection_prob = 0.0;
    BacktestBroker broker(10000.0, cfg);
    BuyOnceStrategy strat(broker);
    BacktestEngine engine(data, strat, broker);
    auto result = engine.run("AAPL", T0, T0, 10000.0);
    ASSERT_EQ(result.fills.size(), 1u);
    ASSERT_NEAR(result.fills[0].filled_price, 10.0, 0.001);
    ASSERT_NEAR(result.ending_equity, 10000.0, 0.001); // 1 share bought+held at cost == no P/L yet
}

TEST(empty_window_produces_zero_bars_replayed) {
    MarketData market;
    HistoricalData data(market);
    data.seed("AAPL", "1d", {bar(T0, 10.0)});
    BacktestConfig cfg;
    BacktestBroker broker(10000.0, cfg);
    BuyOnceStrategy strat(broker);
    BacktestEngine engine(data, strat, broker);
    auto result = engine.run("AAPL", T0 + 100 * DAY, T0 + 200 * DAY, 10000.0);
    ASSERT_EQ(result.bars_replayed, 0);
}
