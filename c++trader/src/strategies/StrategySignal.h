#pragma once
#include <string>
#include <algorithm>
#include <cmath>

// Phase 5: strategies no longer place orders directly — they emit a
// StrategySignal describing what they'd like to do and how strongly,
// and a DecisionManager (core/DecisionManager.h) decides whether to
// actually act on it. This is the seam that lets multiple strategies'
// opinions on the same symbol be compared (the roadmap's example
// table: Momentum says Buy/82, VWAP says Buy/76, etc.) instead of each
// strategy independently calling the broker.
enum class SignalAction { Buy, Sell, Hold };

inline const char* toString(SignalAction a) {
    switch (a) {
        case SignalAction::Buy:  return "BUY";
        case SignalAction::Sell: return "SELL";
        case SignalAction::Hold: return "HOLD";
    }
    return "?";
}

struct StrategySignal {
    std::string strategy_name;
    std::string symbol;
    SignalAction action = SignalAction::Hold;

    // 0..100, calibrated from the observable inputs that produced
    // this signal (see confidenceFromInputs below) — not an arbitrary
    // number. A coordinator comparing signals across strategies needs
    // these to mean roughly the same thing from each strategy, so the
    // formula is shared rather than each strategy inventing its own
    // scale.
    double confidence = 0.0;

    std::string reason; // human-readable, for the signal-table UI

    // If action != Hold, the price the strategy wants to transact at
    // and how many shares — the DecisionManager still decides whether
    // to actually submit this.
    double target_price = 0.0;
    int shares = 0;

    // Confidence model: combines how far price has moved from its
    // reference level (the stronger the dislocation, the more
    // confident the mean-reversion/swing read is) with corroborating
    // signals (sentiment, weekly trend direction) and a momentum
    // penalty (chasing a move already in progress is lower-confidence
    // than catching it at the turn). Every term is clamped to keep the
    // final score in a sane 0..100 range regardless of input scale.
    static double confidenceFromInputs(double distance_pct, int sentiment,
                                       double momentum_pct, bool trend_aligned) {
        // Multiplier tuned for swing-range micro-trading, where a
        // "strong" dislocation is ~0.1-0.3% (GA-evolved buffer_pct is
        // bounded to 0.05%-0.25%, see GeneticTuner.cpp's BUFFER_LO/HI)
        // — NOT the 1-3%+ moves a multiplier of 20 was calibrated for.
        // At 20x, a typical 0.15% lowball distance scored ~3 points,
        // nowhere near DecisionManager's 50-point floor, so signals
        // were silently resolving to Hold almost every time regardless
        // of how textbook-correct the dip was. 150x puts a 0.2% move
        // at base=30 and a 0.4% move at the 60 ceiling, a realistic
        // range for this strategy's actual price action.
        double base = std::clamp(std::fabs(distance_pct) * 150.0, 0.0, 60.0);
        double sentiment_bonus = std::clamp(sentiment * 3.0, -15.0, 15.0);
        double momentum_penalty = std::clamp(std::fabs(momentum_pct) * 10.0, 0.0, 20.0);
        double trend_bonus = trend_aligned ? 15.0 : 0.0;
        double score = base + sentiment_bonus + trend_bonus - momentum_penalty;
        return std::clamp(score, 0.0, 100.0);
    }
};
