#include "test_framework.h"
#include "../src/risk/RiskManager.h"

TEST(panic_loss_triggers_on_percent_threshold) {
    ASSERT_TRUE(RiskManager::isPanicLoss(-6.0, -10.0, -5.0, -50.0));
}

TEST(panic_loss_triggers_on_dollar_threshold) {
    ASSERT_TRUE(RiskManager::isPanicLoss(-2.0, -60.0, -5.0, -50.0));
}

TEST(panic_loss_does_not_trigger_within_both_thresholds) {
    ASSERT_FALSE(RiskManager::isPanicLoss(-2.0, -10.0, -5.0, -50.0));
}

TEST(panic_loss_does_not_trigger_on_profit) {
    ASSERT_FALSE(RiskManager::isPanicLoss(5.0, 50.0, -5.0, -50.0));
}

TEST(position_capacity_true_when_under_max) {
    ASSERT_TRUE(RiskManager::hasPositionCapacity(3, 5));
}

TEST(position_capacity_false_when_at_max) {
    ASSERT_FALSE(RiskManager::hasPositionCapacity(5, 5));
}

TEST(position_capacity_false_when_over_max) {
    ASSERT_FALSE(RiskManager::hasPositionCapacity(6, 5));
}

TEST(sufficient_cash_true_when_affordable) {
    ASSERT_TRUE(RiskManager::hasSufficientCash(500.0, 200.0, 1000.0));
}

TEST(sufficient_cash_false_when_committed_plus_cost_exceeds_cash) {
    ASSERT_FALSE(RiskManager::hasSufficientCash(500.0, 600.0, 1000.0));
}

TEST(sufficient_cash_true_at_exact_boundary) {
    ASSERT_TRUE(RiskManager::hasSufficientCash(500.0, 500.0, 1000.0));
}
