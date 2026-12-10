#include "test_framework.h"
#include "../src/brokers/PaperTrader2Broker.h"

// PaperTrader2 keeps PaperBroker's fill math but adopts AlpacaV2Broker's
// async lifecycle: orders start SUBMITTING and only become OPEN (and
// then fillable) on a subsequent process()/poll. Latency is set to 0
// here so the promotion is observable deterministically.

TEST(pt2_order_starts_submitting_then_fills_on_poll) {
    PaperTrader2Broker b(10000.0, 0.0);
    Order& o = b.submitLimit("AAPL", "BUY", 10, 100.0);
    ASSERT_EQ(o.status, std::string("SUBMITTING"));

    // First poll promotes SUBMITTING -> OPEN, but price 101 is above the cap.
    ASSERT_TRUE(b.process("AAPL", 101.0));
    ASSERT_EQ(b.position("AAPL").shares, 0);

    // Second poll matches the now-OPEN order at its limit.
    ASSERT_TRUE(b.process("AAPL", 100.0));
    ASSERT_EQ(b.position("AAPL").shares, 10);
    ASSERT_NEAR(b.acct().cash, 10000.0 - 1000.0, 0.001);

    bool filledFound = false;
    for (auto* f : b.fills()) if (f->symbol == "AAPL") filledFound = true;
    ASSERT_TRUE(filledFound);
}

TEST(pt2_sell_is_clamped_to_available_shares) {
    PaperTrader2Broker b(10000.0, 0.0);
    b.submitLimit("AAPL", "BUY", 5, 100.0);
    b.process("AAPL", 100.0);
    ASSERT_EQ(b.position("AAPL").shares, 5);

    // Asking to sell 10 with only 5 held should clamp to 5, not short.
    Order& sell = b.submitLimit("AAPL", "SELL", 10, 110.0);
    ASSERT_EQ(sell.shares, 5);
    b.process("AAPL", 110.0);
    ASSERT_EQ(b.position("AAPL").shares, 0);
    ASSERT_NEAR(b.acct().realized_pnl, 50.0, 0.001); // 5 sh * $10 gain
}

TEST(pt2_sell_rejected_when_no_shares) {
    PaperTrader2Broker b(10000.0, 0.0);
    ASSERT_THROWS(b.submitLimit("AAPL", "SELL", 10, 100.0));
}

TEST(pt2_buy_debounce_blocks_rapid_second_buy) {
    PaperTrader2Broker b(10000.0, 0.0);
    b.submitLimit("AAPL", "BUY", 1, 100.0);
    ASSERT_THROWS(b.submitLimit("AAPL", "BUY", 1, 100.0));
}

TEST(pt2_cancel_works_while_submitting) {
    PaperTrader2Broker b(10000.0, 0.0);
    Order& o = b.submitLimit("AAPL", "BUY", 10, 100.0);
    ASSERT_TRUE(b.cancel(o.id));
    ASSERT_FALSE(b.process("AAPL", 100.0)); // cancelled, nothing to promote/fill
    ASSERT_EQ(b.position("AAPL").shares, 0);
}

TEST(pt2_market_order_fills_on_next_poll) {
    PaperTrader2Broker b(10000.0, 0.0);
    b.submitMarket("AAPL", "BUY", 4, "test market");
    ASSERT_EQ(b.position("AAPL").shares, 0); // not fillable until polled
    b.process("AAPL", 50.0);
    ASSERT_EQ(b.position("AAPL").shares, 4);
    ASSERT_NEAR(b.acct().cash, 10000.0 - 200.0, 0.001);
}

TEST(pt2_bracket_releases_child_on_parent_fill) {
    PaperTrader2Broker b(10000.0, 0.0);
    auto [parent, child] = b.submitBracket("AAPL", 10, 100.0, 110.0);
    ASSERT_TRUE(parent != nullptr);
    ASSERT_TRUE(child != nullptr);
    ASSERT_EQ(child->status, std::string("PENDING_PARENT"));

    b.process("AAPL", 100.0); // parent fills, child should become OPEN
    ASSERT_EQ(b.position("AAPL").shares, 10);
    ASSERT_EQ(child->status, std::string("OPEN"));
}
