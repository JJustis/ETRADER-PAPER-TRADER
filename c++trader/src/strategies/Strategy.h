#pragma once
#include <string>

// Phase 2 abstraction point: any trading strategy that can be asked
// "given this symbol and its live price, what should happen" and
// "entries are gated: are you in or flat on this symbol."
//
// AutoTraderBot (src/autotrader_bot.*) implements this today as
// SwingRangeStrategy — the swing-range lowball/highball logic that
// used to be the entirety of AutoTraderBot is now reachable through
// this interface, so Phase 4's additional strategies (Momentum, VWAP,
// Scalping, Mean reversion) and Phase 5's multi-strategy coordinator
// have a common seam to plug into, without requiring
// AutoTraderBot's research/discovery/GA machinery to be duplicated by
// every new strategy.
//
// Deliberately minimal for this phase: evaluate() is the single entry
// point a coordinator would call per symbol per tick. Splitting the
// entry/exit math further (separate methods for "should I buy" vs
// "should I sell") is left for when a second concrete strategy
// actually needs to share that shape — speculative subdivision before
// there's a second implementation to validate it against would be
// guessing at the wrong abstraction.
class Strategy {
public:
    virtual ~Strategy() = default;

    // Called once per symbol per tick with its live price. Implementations
    // decide entirely internally whether/what to do (place orders, log
    // status, etc.) — this call is fire-and-forget from the caller's side.
    virtual void evaluate(const std::string& symbol, double live_price) = 0;

    virtual bool isEnabled() const = 0;
    virtual void setEnabled(bool enabled) = 0;

    virtual std::string name() const = 0;
};
