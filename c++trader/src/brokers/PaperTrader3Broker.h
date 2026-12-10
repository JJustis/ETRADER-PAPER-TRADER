#pragma once
#include "BrokerInterface.h"
#include <functional>

// PaperTrader3: exact clone of PaperTrader2Broker, created as a starting
// point for a new strategy. See PaperTrader2Broker.h for the full design
// rationale (local sandbox that reproduces AlpacaV2Broker's order
// lifecycle -- SUBMITTING state, poll-driven fills, SELL share clamping,
// BUY debounce, day-order expiry -- with zero network calls). Nothing
// here has been changed from that class except the name.
class PaperTrader3Broker : public BrokerInterface {
public:
    explicit PaperTrader3Broker(double starting_cash = 10000.0,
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

    // Mirrors AlpacaV2Broker::submitMarket() -- a forced exit that must
    // not wait for a limit price to be crossed. Recorded as a market
    // order (limit_price 0) and treated as immediately fillable by
    // process() the next time a price is available.
    Order& submitMarket(const std::string& symbol, const std::string& side,
                        int shares, const std::string& note = "");

    double placementLatencySec() const { return placement_latency_sec_; }

    // Optional: when set, every real fill this engine's own local
    // matching decides (in process()) also mirrors as a real Alpaca
    // market order for the same symbol/side/shares. Nothing about this
    // class's own decision logic, timing, or local Account bookkeeping
    // changes -- the local engine remains the sole source of truth for
    // this broker's own ledger; Alpaca is only told "this trade just
    // happened, do the same thing for real," fire-and-forget. Set from
    // main.cpp to an AlpacaBroker/AlpacaV2Broker's submitMarket, kept as
    // a plain std::function here so this class stays broker-agnostic
    // and doesn't need to know which real adapter it's mirroring to.
    std::function<void(const std::string& symbol, const std::string& side, int shares)> mirror_fill_;

private:
    std::map<std::string, Account> accounts_;
    std::string current_;
    double placement_latency_sec_ = 0.25;
    double kBuyDebounceSec_ = 10.0;

    std::map<std::string, double> last_buy_ts_;

    std::string nextOrderId();
};
