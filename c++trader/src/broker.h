#pragma once
#include "models.h"
#include <map>
#include <string>
#include <vector>
#include <stdexcept>

class Broker {
public:
    explicit Broker(double starting_cash = 10000.0);

    Account& addAccount(const std::string& name, double cash);
    void setCurrent(const std::string& name);
    Account& acct();
    const Account& acct() const;
    const std::string& current() const { return current_; }
    std::map<std::string, Account>& accounts() { return accounts_; }

    Position& position(const std::string& symbol);

    // Throws std::invalid_argument on validation failure (mirrors
    // Python's ValueError), matching the original's "reject, don't
    // crash the UI" behavior at the call site.
    Order& submitLimit(const std::string& symbol, const std::string& side,
                      int shares, double limit_price,
                      const std::string& parent_id = "",
                      const std::string& note = "",
                      bool allow_short = false);

    std::pair<Order*, Order*> submitBracket(const std::string& symbol,
                                            int shares, double buy_cap,
                                            double sell_target);

    bool cancel(const std::string& order_id);
    int cancelAll();
    int cancelAutobotOrders(const std::string& symbol);

    // Returns true if any order filled/changed for this symbol.
    bool process(const std::string& symbol, double price);

    int panicClose(const std::map<std::string, double>& prices,
                   bool cancel_first = true);

    double marketValue(const std::map<std::string, double>& prices) const;
    double equity(const std::map<std::string, double>& prices) const;
    double unrealized(const std::string& symbol, double price) const;
    double totalUnrealized(const std::map<std::string, double>& prices) const;

    std::vector<Order*> fills();
    std::vector<Order*> openOrders();

private:
    std::map<std::string, Account> accounts_;
    std::string current_;
    int order_seq_ = 0;

    std::string nextOrderId();
};
