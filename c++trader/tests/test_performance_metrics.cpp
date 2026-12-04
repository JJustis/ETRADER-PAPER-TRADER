#include "test_framework.h"
#include "../src/core/PerformanceMetrics.h"

namespace {
Order sell(double pnl) {
    Order o;
    o.side = "SELL";
    o.status = "FILLED";
    o.pnl = pnl;
    return o;
}
Order buy() {
    Order o;
    o.side = "BUY";
    o.status = "FILLED";
    o.pnl = 0.0;
    return o;
}
} // namespace

TEST(no_fills_produces_zeroed_metrics) {
    auto m = PerformanceMetrics::compute({});
    ASSERT_EQ(m.closed_trades, 0);
    ASSERT_NEAR(m.total_pnl, 0.0, 0.001);
}

TEST(buy_fills_are_ignored_only_sells_count_as_closed_trades) {
    std::vector<Order> fills = {buy(), sell(10.0), buy(), sell(-5.0)};
    auto m = PerformanceMetrics::compute(fills);
    ASSERT_EQ(m.closed_trades, 2);
}

TEST(win_rate_counts_positive_pnl_trades) {
    std::vector<Order> fills = {sell(10.0), sell(5.0), sell(-3.0)};
    auto m = PerformanceMetrics::compute(fills);
    ASSERT_EQ(m.wins, 2);
    ASSERT_EQ(m.losses, 1);
    ASSERT_NEAR(m.win_rate, 200.0 / 3.0, 0.01);
}

TEST(profit_factor_is_gross_profit_over_gross_loss) {
    std::vector<Order> fills = {sell(20.0), sell(-10.0)};
    auto m = PerformanceMetrics::compute(fills);
    ASSERT_NEAR(m.gross_profit, 20.0, 0.001);
    ASSERT_NEAR(m.gross_loss, 10.0, 0.001);
    ASSERT_NEAR(m.profit_factor, 2.0, 0.001);
}

TEST(profit_factor_is_infinite_when_no_losses_but_has_wins) {
    std::vector<Order> fills = {sell(20.0), sell(5.0)};
    auto m = PerformanceMetrics::compute(fills);
    ASSERT_TRUE(std::isinf(m.profit_factor));
}

TEST(max_drawdown_tracks_largest_peak_to_trough_drop) {
    // cumulative: 10, 15, 5, 20 -> peak 15 before dropping to 5 = dd 10
    std::vector<Order> fills = {sell(10.0), sell(5.0), sell(-10.0), sell(15.0)};
    auto m = PerformanceMetrics::compute(fills);
    ASSERT_NEAR(m.max_drawdown, 10.0, 0.001);
}

TEST(total_pnl_sums_all_closed_trades) {
    std::vector<Order> fills = {sell(10.0), sell(-4.0), sell(6.0)};
    auto m = PerformanceMetrics::compute(fills);
    ASSERT_NEAR(m.total_pnl, 12.0, 0.001);
}

TEST(sharpe_is_zero_when_all_trades_have_identical_pnl) {
    std::vector<Order> fills = {sell(5.0), sell(5.0), sell(5.0)};
    auto m = PerformanceMetrics::compute(fills);
    ASSERT_NEAR(m.sharpe, 0.0, 0.001); // stddev 0 -> defined as 0, not NaN/inf
}

TEST(sharpe_is_positive_for_consistently_profitable_trades_with_variance) {
    std::vector<Order> fills = {sell(10.0), sell(8.0), sell(12.0)};
    auto m = PerformanceMetrics::compute(fills);
    ASSERT_TRUE(m.sharpe > 0.0);
}
