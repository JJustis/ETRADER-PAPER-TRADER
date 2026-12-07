#include "test_framework.h"
#include "../src/risk/AccountRiskManager.h"
#include <thread>
#include <chrono>

TEST(kill_switch_inactive_before_daily_loss_limit_crossed) {
    AccountRiskManager::Config cfg;
    cfg.max_daily_loss_dollars = -500.0;
    AccountRiskManager rm(cfg);
    rm.recordRealizedPnl(-100.0);
    rm.recordRealizedPnl(-200.0);
    ASSERT_FALSE(rm.killSwitchActive());
    ASSERT_NEAR(rm.todayRealizedPnl(), -300.0, 0.001);
}

TEST(kill_switch_trips_once_daily_loss_limit_crossed) {
    AccountRiskManager::Config cfg;
    cfg.max_daily_loss_dollars = -500.0;
    AccountRiskManager rm(cfg);
    rm.recordRealizedPnl(-300.0);
    rm.recordRealizedPnl(-250.0);
    ASSERT_TRUE(rm.killSwitchActive());
}

TEST(kill_switch_stays_tripped_after_a_winning_trade_same_day) {
    AccountRiskManager::Config cfg;
    cfg.max_daily_loss_dollars = -500.0;
    AccountRiskManager rm(cfg);
    rm.recordRealizedPnl(-600.0);
    ASSERT_TRUE(rm.killSwitchActive());
    rm.recordRealizedPnl(1000.0); // big win -- should NOT un-trip
    ASSERT_TRUE(rm.killSwitchActive());
}

TEST(manual_kill_switch_can_be_armed_independent_of_pnl) {
    AccountRiskManager rm;
    ASSERT_FALSE(rm.killSwitchActive());
    rm.manualKillSwitch();
    ASSERT_TRUE(rm.killSwitchActive());
}

TEST(reset_kill_switch_clears_state) {
    AccountRiskManager::Config cfg;
    cfg.max_daily_loss_dollars = -500.0;
    AccountRiskManager rm(cfg);
    rm.recordRealizedPnl(-600.0);
    ASSERT_TRUE(rm.killSwitchActive());
    rm.resetKillSwitch();
    ASSERT_FALSE(rm.killSwitchActive());
    ASSERT_NEAR(rm.todayRealizedPnl(), 0.0, 0.001);
}

TEST(symbol_exposure_within_limit_is_allowed) {
    AccountRiskManager::Config cfg;
    cfg.max_symbol_exposure_pct = 25.0;
    AccountRiskManager rm(cfg);
    // existing $1000 + buying $500 more = $1500 of $10000 equity = 15%
    ASSERT_FALSE(rm.exceedsSymbolExposure(1000.0, 500.0, 10000.0));
}

TEST(symbol_exposure_over_limit_is_rejected) {
    AccountRiskManager::Config cfg;
    cfg.max_symbol_exposure_pct = 25.0;
    AccountRiskManager rm(cfg);
    // $2000 existing + $1000 more = $3000 of $10000 = 30% > 25%
    ASSERT_TRUE(rm.exceedsSymbolExposure(2000.0, 1000.0, 10000.0));
}

TEST(symbol_exposure_at_exact_boundary_is_allowed) {
    AccountRiskManager::Config cfg;
    cfg.max_symbol_exposure_pct = 25.0;
    AccountRiskManager rm(cfg);
    ASSERT_FALSE(rm.exceedsSymbolExposure(1500.0, 1000.0, 10000.0)); // exactly 25%
}

TEST(zero_equity_rejects_rather_than_dividing_by_zero) {
    AccountRiskManager rm;
    ASSERT_TRUE(rm.exceedsSymbolExposure(0.0, 100.0, 0.0));
}

TEST(trade_rate_limit_allows_up_to_the_configured_max) {
    AccountRiskManager::Config cfg;
    cfg.max_trades_per_window = 3;
    cfg.trade_rate_window_sec = 60.0;
    AccountRiskManager rm(cfg);
    ASSERT_TRUE(rm.allowTrade());
    ASSERT_TRUE(rm.allowTrade());
    ASSERT_TRUE(rm.allowTrade());
    ASSERT_FALSE(rm.allowTrade()); // 4th within the window -- rejected
}

TEST(trade_rate_limit_allows_again_after_old_timestamps_age_out) {
    AccountRiskManager::Config cfg;
    cfg.max_trades_per_window = 1;
    cfg.trade_rate_window_sec = 0.05; // 50ms window for a fast test
    AccountRiskManager rm(cfg);
    ASSERT_TRUE(rm.allowTrade());
    ASSERT_FALSE(rm.allowTrade());
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    ASSERT_TRUE(rm.allowTrade()); // old timestamp aged out of the window
}

TEST(duplicate_order_detected_within_window_at_same_price) {
    AccountRiskManager::Config cfg;
    cfg.duplicate_order_window_sec = 5.0;
    AccountRiskManager rm(cfg);
    rm.recordOrderPlacement("AAPL", "BUY", 100.0);
    ASSERT_TRUE(rm.isDuplicateOrder("AAPL", "BUY", 100.0));
}

TEST(duplicate_order_not_flagged_at_a_different_price) {
    AccountRiskManager::Config cfg;
    cfg.duplicate_order_window_sec = 5.0;
    AccountRiskManager rm(cfg);
    rm.recordOrderPlacement("AAPL", "BUY", 100.0);
    ASSERT_FALSE(rm.isDuplicateOrder("AAPL", "BUY", 105.0));
}

TEST(duplicate_order_not_flagged_for_a_different_symbol_or_side) {
    AccountRiskManager rm;
    rm.recordOrderPlacement("AAPL", "BUY", 100.0);
    ASSERT_FALSE(rm.isDuplicateOrder("MSFT", "BUY", 100.0));
    ASSERT_FALSE(rm.isDuplicateOrder("AAPL", "SELL", 100.0));
}

TEST(duplicate_order_clears_after_window_elapses) {
    AccountRiskManager::Config cfg;
    cfg.duplicate_order_window_sec = 0.05;
    AccountRiskManager rm(cfg);
    rm.recordOrderPlacement("AAPL", "BUY", 100.0);
    ASSERT_TRUE(rm.isDuplicateOrder("AAPL", "BUY", 100.0));
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    ASSERT_FALSE(rm.isDuplicateOrder("AAPL", "BUY", 100.0));
}
