#pragma once
#include "../models.h"
#include <deque>
#include <map>
#include <string>

// Phase 8: account-wide risk policy, independent of any one
// strategy's own tuning knobs (panic_loss_pct, max_positions, etc. on
// AutoTraderBot stay as per-strategy parameters — see RiskManager.h's
// header comment). This is the layer that applies regardless of which
// or how many strategies are running: a kill switch that halts all
// NEW entries once today's realized loss crosses a limit, a cap on
// how much equity can be concentrated in one symbol, a trade-rate
// limiter so a bug or a bad market minute can't fire fifty orders in
// a second, and duplicate-order suppression.
//
// Stateful by design (unlike RiskManager.h's free functions) because
// "today's realized loss" and "trades in the last N seconds" are
// running totals that must persist across calls within a session.
// Deliberately NOT persisted across app restarts (see
// PersistenceStore) — daily loss limits reset with the trading day,
// not with the app's lifetime.
// Declared at namespace scope (not nested inside AccountRiskManager)
// because GCC/Clang both reject a nested class with default member
// initializers being used as `= {}` in an enclosing member function's
// default argument within the same class body — the same two-phase
// name lookup issue BacktestBroker's Config hit (see BacktestBroker.h).
struct AccountRiskConfig {
    double max_daily_loss_dollars = -500.0; // kill switch: halt new entries once crossed
    double max_symbol_exposure_pct = 25.0;  // max % of equity in any one symbol
    int max_trades_per_window = 10;         // rate limit
    double trade_rate_window_sec = 60.0;
    double duplicate_order_window_sec = 2.0; // suppress identical same-symbol/side orders this close together
};

class AccountRiskManager {
public:
    using Config = AccountRiskConfig;

    explicit AccountRiskManager(Config config = {}) : config_(config) {}

    // Call once when a fill's realized P/L is known (e.g. from
    // trackFills()) — accumulates toward the daily loss kill switch.
    // Resets automatically on the first call after local midnight.
    void recordRealizedPnl(double pnl);

    // True once max_daily_loss_dollars has been crossed — once
    // tripped, stays tripped for the rest of the trading day (does
    // not un-trip on a subsequent winning trade; a day that went bad
    // enough to hit the limit should stay halted, not resume trading
    // on the next uptick).
    bool killSwitchActive() const { return kill_switch_active_; }
    double todayRealizedPnl() const { return today_pnl_; }

    // Manual override — lets the UI's panic-close button also arm
    // this for the rest of the day, independent of whether the
    // dollar threshold was actually crossed.
    void manualKillSwitch() { kill_switch_active_ = true; }
    void resetKillSwitch() { kill_switch_active_ = false; today_pnl_ = 0.0; }

    // Call before buying `symbol` for `cost` dollars against a
    // portfolio currently worth `total_equity` (cash + market value
    // of all positions) — rejects if this purchase would push that
    // symbol's post-trade value over max_symbol_exposure_pct of
    // equity.
    bool exceedsSymbolExposure(double existing_position_value, double additional_cost,
                               double total_equity) const;

    // Call before placing any order — records the attempt and
    // returns false if this would exceed max_trades_per_window trades
    // within trade_rate_window_sec. Call only once per actual
    // placement attempt (not per evaluate() tick), since this both
    // checks AND records.
    bool allowTrade();

    // True if an order for this exact symbol/side/price combination
    // was placed within duplicate_order_window_sec — guards against a
    // retry loop or race resubmitting the same order before the
    // broker/UI has caught up.
    bool isDuplicateOrder(const std::string& symbol, const std::string& side, double price);
    void recordOrderPlacement(const std::string& symbol, const std::string& side, double price);

    const Config& config() const { return config_; }
    void setConfig(const Config& c) { config_ = c; }

private:
    Config config_;
    double today_pnl_ = 0.0;
    bool kill_switch_active_ = false;
    long today_day_marker_ = -1; // days-since-epoch of today_pnl_'s accumulation window

    std::deque<double> trade_timestamps_; // for rate limiting

    struct LastOrderKey {
        std::string symbol, side;
        double price = 0.0;
        double ts = 0.0;
    };
    std::map<std::string, LastOrderKey> last_order_by_symbol_side_;

    void rollDailyWindowIfNeeded();
};
