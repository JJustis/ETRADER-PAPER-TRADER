#include "test_framework.h"
#include "../src/core/DecisionManager.h"

namespace {
StrategySignal makeSignal(const std::string& name, const std::string& sym,
                          SignalAction action, double confidence) {
    StrategySignal s;
    s.strategy_name = name;
    s.symbol = sym;
    s.action = action;
    s.confidence = confidence;
    s.reason = "test";
    return s;
}
} // namespace

TEST(decide_with_no_signals_holds) {
    DecisionManager dm;
    StrategySignal out = dm.decide("AAPL");
    ASSERT_TRUE(out.action == SignalAction::Hold);
    ASSERT_NEAR(out.confidence, 0.0, 0.001);
}

TEST(single_high_confidence_buy_is_accepted) {
    DecisionManager dm(50.0);
    dm.submit(makeSignal("SwingRange", "AAPL", SignalAction::Buy, 80.0));
    StrategySignal out = dm.decide("AAPL");
    ASSERT_TRUE(out.action == SignalAction::Buy);
    ASSERT_TRUE(out.confidence > 0.0);
}

TEST(single_low_confidence_signal_is_rejected) {
    DecisionManager dm(50.0);
    dm.submit(makeSignal("SwingRange", "AAPL", SignalAction::Buy, 30.0)); // below floor
    StrategySignal out = dm.decide("AAPL");
    ASSERT_TRUE(out.action == SignalAction::Hold);
}

TEST(two_strategies_agree_on_buy) {
    DecisionManager dm(50.0);
    dm.submit(makeSignal("Momentum", "AAPL", SignalAction::Buy, 70.0));
    dm.submit(makeSignal("VWAP", "AAPL", SignalAction::Buy, 60.0));
    StrategySignal out = dm.decide("AAPL");
    ASSERT_TRUE(out.action == SignalAction::Buy);
}

TEST(conflicting_signals_of_equal_weight_hold) {
    DecisionManager dm(50.0);
    dm.submit(makeSignal("Momentum", "AAPL", SignalAction::Buy, 70.0));
    dm.submit(makeSignal("MeanReversion", "AAPL", SignalAction::Sell, 70.0));
    StrategySignal out = dm.decide("AAPL");
    ASSERT_TRUE(out.action == SignalAction::Hold);
}

TEST(majority_wins_over_minority) {
    DecisionManager dm(50.0);
    dm.submit(makeSignal("Momentum", "AAPL", SignalAction::Buy, 90.0));
    dm.submit(makeSignal("VWAP", "AAPL", SignalAction::Buy, 80.0));
    dm.submit(makeSignal("MeanReversion", "AAPL", SignalAction::Sell, 60.0));
    StrategySignal out = dm.decide("AAPL");
    ASSERT_TRUE(out.action == SignalAction::Buy);
}

TEST(decide_clears_pending_signals_for_symbol) {
    DecisionManager dm(50.0);
    dm.submit(makeSignal("Momentum", "AAPL", SignalAction::Buy, 90.0));
    dm.decide("AAPL");
    StrategySignal second = dm.decide("AAPL"); // nothing new submitted
    ASSERT_TRUE(second.action == SignalAction::Hold);
}

TEST(signals_for_different_symbols_dont_interfere) {
    DecisionManager dm(50.0);
    dm.submit(makeSignal("Momentum", "AAPL", SignalAction::Buy, 90.0));
    dm.submit(makeSignal("Momentum", "MSFT", SignalAction::Sell, 90.0));
    StrategySignal aapl = dm.decide("AAPL");
    StrategySignal msft = dm.decide("MSFT");
    ASSERT_TRUE(aapl.action == SignalAction::Buy);
    ASSERT_TRUE(msft.action == SignalAction::Sell);
}

TEST(last_signals_for_returns_submitted_history) {
    DecisionManager dm;
    dm.submit(makeSignal("Momentum", "AAPL", SignalAction::Buy, 70.0));
    dm.submit(makeSignal("VWAP", "AAPL", SignalAction::Hold, 10.0));
    auto history = dm.lastSignalsFor("AAPL");
    ASSERT_EQ(history.size(), 2u);
}

TEST(last_signals_for_unknown_symbol_is_empty) {
    DecisionManager dm;
    auto history = dm.lastSignalsFor("NOPE");
    ASSERT_TRUE(history.empty());
}

TEST(min_confidence_is_configurable) {
    DecisionManager dm(90.0);
    dm.submit(makeSignal("Momentum", "AAPL", SignalAction::Buy, 85.0)); // below new floor
    StrategySignal out = dm.decide("AAPL");
    ASSERT_TRUE(out.action == SignalAction::Hold);
}
