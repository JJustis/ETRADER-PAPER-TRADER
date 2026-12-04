#pragma once
#include "BrokerInterface.h"
#include <cstdint>
#include <random>

// Phase 6: a BrokerInterface implementation for backtesting, with
// realistic execution friction that PaperBroker deliberately doesn't
// model (PaperBroker is "local paper trading," meant to feel
// responsive for live manual/bot use — adding slippage noise there
// would make every manual trade confusing). BacktestBroker instead
// applies, on every fill:
//   - slippage: a configurable fraction of price, against the trader
//     (buys fill worse/higher, sells fill worse/lower)
//   - a fixed per-trade fee, deducted from cash
//   - partial fills: a configurable probability that a fill only
//     covers part of the order's shares, leaving the remainder open
//   - order rejection: a configurable probability that an otherwise
//     valid order is rejected outright (simulates a broker/exchange
//     hiccup, not a validation failure)
//   - market-hours awareness: fills can be restricted to a supplied
//     "is market open" predicate
//
// This is a SEPARATE implementation from PaperBroker, not a wrapper —
// per the roadmap, "the live adapter must never share the paper
// broker's order execution code," and the same separation principle
// applies here: a backtest result that was quietly exercising
// PaperBroker's friction-free matching would overstate performance.
//
// BacktestConfig is declared at namespace scope (not nested inside
// BacktestBroker) because GCC/Clang both reject a nested class with
// default member initializers being used as `= {}` in an enclosing
// member function's default argument — the standard's two-phase
// lookup considers the nested type incomplete for that purpose until
// the enclosing class itself is complete.
struct BacktestConfig {
    double slippage_pct = 0.0005;      // 0.05% against the trader per fill
    double fee_per_trade = 1.0;        // flat $ fee per fill
    double partial_fill_prob = 0.1;    // chance a fill only covers part of the order
    double min_partial_fraction = 0.3; // partial fills cover at least this fraction
    double rejection_prob = 0.02;      // chance a valid order is rejected anyway
    uint64_t rng_seed = 0;             // 0 = non-deterministic; nonzero = reproducible
};

class BacktestBroker : public BrokerInterface {
public:
    explicit BacktestBroker(double starting_cash, BacktestConfig config = {});

    Account& addAccount(const std::string& name, double cash) override;
    void setCurrent(const std::string& name) override;
    Account& acct() override;
    const Account& acct() const override;
    const std::string& current() const override { return current_; }
    std::map<std::string, Account>& accounts() override { return accounts_; }

    Position& position(const std::string& symbol) override;

    Order& submitLimit(const std::string& symbol, const std::string& side,
                      int shares, double limit_price,
                      const std::string& parent_id = "",
                      const std::string& note = "",
                      bool allow_short = false) override;

    std::pair<Order*, Order*> submitBracket(const std::string& symbol,
                                            int shares, double buy_cap,
                                            double sell_target) override;

    bool cancel(const std::string& order_id) override;
    int cancelAll() override;
    int cancelAutobotOrders(const std::string& symbol) override;

    // Same contract as PaperBroker::process(): called with a price for
    // a symbol, fills any crossed open orders — but applies slippage/
    // fees/partial-fill/rejection on top of the basic cross check.
    bool process(const std::string& symbol, double price) override;

    int panicClose(const std::map<std::string, double>& prices,
                   bool cancel_first = true) override;

    double marketValue(const std::map<std::string, double>& prices) const override;
    double equity(const std::map<std::string, double>& prices) const override;
    double unrealized(const std::string& symbol, double price) const override;
    double totalUnrealized(const std::map<std::string, double>& prices) const override;

    std::vector<Order*> fills() override;
    std::vector<Order*> openOrders() override;

    // Backtest-specific: lets the replay engine gate fills to market
    // hours (e.g. only fill during 9:30-16:00 on weekdays for the bar
    // being replayed) without BacktestBroker needing to know about
    // calendars itself.
    void setMarketOpen(bool open) { market_open_ = open; }

    // Running totals of execution friction actually applied, for the
    // performance-metrics report ("net profit after costs").
    double totalFeesCharged() const { return total_fees_; }
    double totalSlippageCost() const { return total_slippage_cost_; }
    int totalRejections() const { return total_rejections_; }
    int totalPartialFills() const { return total_partial_fills_; }

private:
    std::map<std::string, Account> accounts_;
    std::string current_;
    int order_seq_ = 0;
    BacktestConfig config_;
    bool market_open_ = true;
    std::mt19937 rng_;

    double total_fees_ = 0.0;
    double total_slippage_cost_ = 0.0;
    int total_rejections_ = 0;
    int total_partial_fills_ = 0;

    std::string nextOrderId();
    double rollUniform();
};
