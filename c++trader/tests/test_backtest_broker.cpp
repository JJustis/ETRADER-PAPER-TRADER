#include "test_framework.h"
#include "../src/brokers/BacktestBroker.h"

TEST(zero_friction_config_fills_like_paper_broker) {
    BacktestConfig cfg;
    cfg.slippage_pct = 0.0;
    cfg.fee_per_trade = 0.0;
    cfg.partial_fill_prob = 0.0;
    cfg.rejection_prob = 0.0;
    BacktestBroker b(10000.0, cfg);
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    b.process("AAPL", 100.0);
    ASSERT_EQ(b.position("AAPL").shares, 10);
    ASSERT_NEAR(b.acct().cash, 10000.0 - 1000.0, 0.001);
}

TEST(slippage_makes_buys_fill_worse_than_crossed_price) {
    BacktestConfig cfg;
    cfg.slippage_pct = 0.01; // 1%
    cfg.fee_per_trade = 0.0;
    cfg.partial_fill_prob = 0.0;
    cfg.rejection_prob = 0.0;
    BacktestBroker b(100000.0, cfg);
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    b.process("AAPL", 100.0);
    // 1% slippage against the buyer -> avg_price > 100.0
    ASSERT_TRUE(b.position("AAPL").avg_price > 100.0);
    ASSERT_NEAR(b.position("AAPL").avg_price, 101.0, 0.01);
}

TEST(slippage_makes_sells_fill_worse_than_crossed_price) {
    BacktestConfig cfg;
    cfg.slippage_pct = 0.01;
    cfg.fee_per_trade = 0.0;
    cfg.partial_fill_prob = 0.0;
    cfg.rejection_prob = 0.0;
    BacktestBroker b(100000.0, cfg);
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    b.process("AAPL", 100.0);
    b.submitLimit("AAPL", "SELL", 10, 100.0);
    b.process("AAPL", 100.0);
    // sells fill lower than crossed price -> realized P/L should be
    // negative-ish (worse than a frictionless round trip at the same
    // price), not exactly zero.
    ASSERT_TRUE(b.acct().realized_pnl < 0.0);
}

TEST(fee_is_deducted_from_cash_on_fill) {
    BacktestConfig cfg;
    cfg.slippage_pct = 0.0;
    cfg.fee_per_trade = 5.0;
    cfg.partial_fill_prob = 0.0;
    cfg.rejection_prob = 0.0;
    BacktestBroker b(10000.0, cfg);
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    b.process("AAPL", 100.0);
    ASSERT_NEAR(b.acct().cash, 10000.0 - 1000.0 - 5.0, 0.001);
    ASSERT_NEAR(b.totalFeesCharged(), 5.0, 0.001);
}

TEST(rejection_prob_one_always_rejects) {
    BacktestConfig cfg;
    cfg.rejection_prob = 1.0;
    BacktestBroker b(10000.0, cfg);
    Order& o = b.submitLimit("AAPL", "BUY", 10, 100.0);
    ASSERT_EQ(o.status, std::string("REJECTED"));
    ASSERT_EQ(b.totalRejections(), 1);
}

TEST(rejection_prob_zero_never_rejects) {
    BacktestConfig cfg;
    cfg.rejection_prob = 0.0;
    BacktestBroker b(10000.0, cfg);
    Order& o = b.submitLimit("AAPL", "BUY", 10, 100.0);
    ASSERT_EQ(o.status, std::string("OPEN"));
}

TEST(partial_fill_prob_one_always_splits_the_order) {
    BacktestConfig cfg;
    cfg.slippage_pct = 0.0;
    cfg.fee_per_trade = 0.0;
    cfg.partial_fill_prob = 1.0;
    cfg.min_partial_fraction = 0.5;
    cfg.rejection_prob = 0.0;
    cfg.rng_seed = 42; // reproducible
    BacktestBroker b(100000.0, cfg);
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    b.process("AAPL", 100.0);
    ASSERT_TRUE(b.totalPartialFills() >= 1);
    // position should be less than the full 10 shares requested
    ASSERT_TRUE(b.position("AAPL").shares < 10);
    ASSERT_TRUE(b.position("AAPL").shares > 0);
}

TEST(market_closed_blocks_all_fills) {
    BacktestConfig cfg;
    cfg.rejection_prob = 0.0;
    BacktestBroker b(10000.0, cfg);
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    b.setMarketOpen(false);
    bool changed = b.process("AAPL", 100.0);
    ASSERT_FALSE(changed);
    ASSERT_EQ(b.position("AAPL").shares, 0);
}

TEST(market_reopens_and_fills_resume) {
    BacktestConfig cfg;
    cfg.slippage_pct = 0.0;
    cfg.fee_per_trade = 0.0;
    cfg.partial_fill_prob = 0.0;
    cfg.rejection_prob = 0.0;
    BacktestBroker b(10000.0, cfg);
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    b.setMarketOpen(false);
    b.process("AAPL", 100.0);
    b.setMarketOpen(true);
    b.process("AAPL", 100.0);
    ASSERT_EQ(b.position("AAPL").shares, 10);
}

TEST(reproducible_with_same_seed) {
    BacktestConfig cfg;
    cfg.partial_fill_prob = 0.5;
    cfg.rejection_prob = 0.3;
    cfg.rng_seed = 777;

    BacktestBroker b1(100000.0, cfg);
    BacktestBroker b2(100000.0, cfg);
    for (int i = 0; i < 10; ++i) {
        try {
            b1.submitLimit("AAPL", "BUY", 10, 100.0);
            b1.process("AAPL", 100.0);
        } catch (...) {}
        try {
            b2.submitLimit("AAPL", "BUY", 10, 100.0);
            b2.process("AAPL", 100.0);
        } catch (...) {}
    }
    ASSERT_EQ(b1.totalRejections(), b2.totalRejections());
    ASSERT_EQ(b1.totalPartialFills(), b2.totalPartialFills());
}
