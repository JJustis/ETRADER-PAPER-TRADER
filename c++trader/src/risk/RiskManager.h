#pragma once

// Pure policy checks extracted from AutoTraderBot: the questions
// "is this loss bad enough to panic-sell," "do we have room for
// another position," and "do we actually have the cash for this
// order" used to be inline conditionals scattered across evaluate()/
// buyLow()/maybeDiscover(). Centralizing them here means Phase 8's
// fuller risk system (max daily loss, max exposure per symbol, trade
// rate limiting, duplicate-order prevention, a kill switch) has one
// place to grow into, instead of hunting through strategy code for
// every place a risk decision was made inline.
//
// Deliberately stateless (free functions via a namespace, not a class
// with a constructor) for this phase — AutoTraderBot still owns the
// actual threshold values (panic_loss_pct, max_positions, etc.) as
// its own config fields, since those are per-strategy tuning knobs,
// not global risk policy yet. Phase 8 is where this becomes a real
// stateful RiskManager owning account-wide limits that apply across
// every strategy, with its own config separate from any one
// strategy's parameters.
namespace RiskManager {

inline bool isPanicLoss(double unrealized_pct, double unrealized_dollars,
                        double panic_loss_pct, double panic_loss_dollars) {
    return unrealized_pct <= panic_loss_pct ||
           unrealized_dollars <= panic_loss_dollars;
}

inline bool hasPositionCapacity(int current_open_positions, int max_positions) {
    return current_open_positions < max_positions;
}

inline bool hasSufficientCash(double order_cost, double cash_already_committed,
                              double available_cash) {
    return order_cost + cash_already_committed <= available_cash;
}

} // namespace RiskManager
