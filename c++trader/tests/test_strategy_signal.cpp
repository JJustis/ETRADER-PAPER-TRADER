#include "test_framework.h"
#include "../src/strategies/StrategySignal.h"

TEST(confidence_is_zero_for_no_signal) {
    double c = StrategySignal::confidenceFromInputs(0.0, 0, 0.0, false);
    ASSERT_NEAR(c, 0.0, 0.001);
}

TEST(confidence_increases_with_distance) {
    // Small inputs here on purpose -- the multiplier is tuned for
    // swing-range micro-trading (realistic moves ~0.1-0.4%), so 0.5%+
    // already saturates the 60-point base ceiling and can't
    // distinguish "far" from "farther."
    double near = StrategySignal::confidenceFromInputs(0.05, 0, 0.0, false);
    double far = StrategySignal::confidenceFromInputs(0.3, 0, 0.0, false);
    ASSERT_TRUE(far > near);
}

TEST(confidence_bonus_for_aligned_trend) {
    double without = StrategySignal::confidenceFromInputs(1.0, 0, 0.0, false);
    double with = StrategySignal::confidenceFromInputs(1.0, 0, 0.0, true);
    ASSERT_NEAR(with - without, 15.0, 0.001);
}

TEST(positive_sentiment_increases_confidence) {
    double neutral = StrategySignal::confidenceFromInputs(1.0, 0, 0.0, false);
    double bullish = StrategySignal::confidenceFromInputs(1.0, 5, 0.0, false);
    ASSERT_TRUE(bullish > neutral);
}

TEST(negative_sentiment_decreases_confidence) {
    double neutral = StrategySignal::confidenceFromInputs(1.0, 0, 0.0, false);
    double bearish = StrategySignal::confidenceFromInputs(1.0, -5, 0.0, false);
    ASSERT_TRUE(bearish < neutral);
}

TEST(high_momentum_penalizes_confidence) {
    double calm = StrategySignal::confidenceFromInputs(2.0, 0, 0.0, false);
    double chasing = StrategySignal::confidenceFromInputs(2.0, 0, 5.0, false);
    ASSERT_TRUE(chasing < calm);
}

TEST(confidence_never_exceeds_100) {
    double c = StrategySignal::confidenceFromInputs(100.0, 100, 0.0, true);
    ASSERT_TRUE(c <= 100.0);
}

TEST(confidence_never_goes_negative) {
    double c = StrategySignal::confidenceFromInputs(0.01, -100, 100.0, false);
    ASSERT_TRUE(c >= 0.0);
}

TEST(signal_action_tostring) {
    ASSERT_EQ(std::string(toString(SignalAction::Buy)), "BUY");
    ASSERT_EQ(std::string(toString(SignalAction::Sell)), "SELL");
    ASSERT_EQ(std::string(toString(SignalAction::Hold)), "HOLD");
}
