#include "test_framework.h"
#include "../src/brokers/PaperBroker.h"

TEST(buy_limit_fills_when_price_crosses) {
    PaperBroker b(10000.0);
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    ASSERT_FALSE(b.process("AAPL", 101.0)); // price above cap, no fill
    ASSERT_TRUE(b.process("AAPL", 100.0));  // price at cap, fills
    ASSERT_EQ(b.position("AAPL").shares, 10);
    ASSERT_NEAR(b.acct().cash, 10000.0 - 1000.0, 0.001);
}

TEST(sell_limit_fills_when_price_crosses) {
    PaperBroker b(10000.0);
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    b.process("AAPL", 100.0);
    b.submitLimit("AAPL", "SELL", 10, 110.0);
    ASSERT_FALSE(b.process("AAPL", 109.0)); // below target, no fill
    ASSERT_TRUE(b.process("AAPL", 110.0));  // at target, fills
    ASSERT_EQ(b.position("AAPL").shares, 0);
    ASSERT_NEAR(b.acct().realized_pnl, 100.0, 0.001); // 10 sh * $10 gain
}

TEST(buy_rejected_when_insufficient_cash) {
    PaperBroker b(100.0);
    ASSERT_THROWS(b.submitLimit("AAPL", "BUY", 10, 100.0)); // needs $1000, have $100
}

TEST(sell_rejected_when_insufficient_shares) {
    PaperBroker b(10000.0);
    ASSERT_THROWS(b.submitLimit("AAPL", "SELL", 10, 100.0)); // no position yet
}

TEST(cancel_removes_open_order) {
    PaperBroker b(10000.0);
    Order& o = b.submitLimit("AAPL", "BUY", 10, 100.0);
    ASSERT_TRUE(b.cancel(o.id));
    ASSERT_FALSE(b.process("AAPL", 100.0)); // cancelled, shouldn't fill
    ASSERT_EQ(b.position("AAPL").shares, 0);
}

TEST(panic_close_sells_all_positions_at_given_price) {
    PaperBroker b(10000.0);
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    b.process("AAPL", 100.0);
    int sold = b.panicClose({{"AAPL", 105.0}});
    ASSERT_EQ(sold, 1);
    ASSERT_EQ(b.position("AAPL").shares, 0);
    ASSERT_NEAR(b.acct().realized_pnl, 50.0, 0.001); // 10 sh * $5 gain
}

TEST(average_price_updates_correctly_across_two_buys) {
    PaperBroker b(10000.0);
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    b.process("AAPL", 100.0);
    b.submitLimit("AAPL", "BUY", 10, 110.0);
    b.process("AAPL", 110.0);
    ASSERT_EQ(b.position("AAPL").shares, 20);
    ASSERT_NEAR(b.position("AAPL").avg_price, 105.0, 0.001);
}
