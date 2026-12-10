#pragma once
#include "BrokerInterface.h"

// PaperTrader2: a purely local paper broker that reproduces the
// Alpaca V2 adapter's *order lifecycle* without any network calls.
//
// The original PaperBroker (and this class's fill accounting, which is
// a direct clone of it) makes every order OPEN synchronously and fills
// it on the very next process() tick. AlpacaV2Broker instead:
//   1. records a placeholder order as SUBMITTING and returns immediately,
//   2. hands the real placement to a detached background thread,
//   3. only marks the order OPEN once the broker round-trip returns,
//   4. discovers fills later through a periodic poll (process()).
//
// This class keeps all of PaperBroker's proven matching/avg-cost math
// but adopts that lifecycle: submitLimit()/submitMarket() leave the
// order SUBMITTING, and a poll (process()) promotes it to OPEN after a
// short simulated placement latency before matching it. The result is a
// local sandbox you can select from the broker dropdown that behaves
// like the Alpaca V2 engine (SUBMITTING state, poll-driven fills, SELL
// share clamping, BUY debounce, day-order expiry) with zero risk and
// zero HTTP.
//
// Deliberately single-threaded — unlike AlpacaV2Broker this needs no
// background thread, because the "placement" is just a timestamp check
// in process(). That keeps every account/position read free of the
// cross-thread races the remote adapters have to guard against.
class PaperTrader2Broker : public BrokerInterface {
public:
    explicit PaperTrader2Broker(double starting_cash = 10000.0,
                                double placement_latency_sec = 0.25);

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

    // Promotes due SUBMITTING orders to OPEN, expires prior-day day
    // orders, then runs PaperBroker's local matching engine for `symbol`.
    bool process(const std::string& symbol, double price) override;

    int panicClose(const std::map<std::string, double>& prices,
                   bool cancel_first = true) override;

    double marketValue(const std::map<std::string, double>& prices) const override;
    double equity(const std::map<std::string, double>& prices) const override;
    double unrealized(const std::string& symbol, double price) const override;
    double totalUnrealized(const std::map<std::string, double>& prices) const override;

    std::vector<Order*> fills() override;
    std::vector<Order*> openOrders() override;

    // Mirrors AlpacaV2Broker::submitMarket() — a forced exit that must
    // not wait for a limit price to be crossed. Recorded as a market
    // order (limit_price 0) and treated as immediately fillable by
    // process() the next time a price is available.
    Order& submitMarket(const std::string& symbol, const std::string& side,
                        int shares, const std::string& note = "");

    double placementLatencySec() const { return placement_latency_sec_; }

private:
    std::map<std::string, Account> accounts_;
    std::string current_;
    double placement_latency_sec_ = 0.25;
    double kBuyDebounceSec_ = 10.0;

    std::map<std::string, double> last_buy_ts_;

    std::string nextOrderId();
};
