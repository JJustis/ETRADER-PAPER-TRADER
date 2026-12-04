#pragma once
#include "../models.h"
#include <map>
#include <string>
#include <vector>
#include <stdexcept>

// Abstraction over "something that can hold an account, accept orders,
// and fill them" — implemented today by PaperBroker (the original
// Broker, local matching engine) and eventually by ETradeBroker
// (routes through the real E*TRADE API instead of a local matching
// loop). AutoTraderBot and UiApp should depend on this interface, not
// on PaperBroker directly, so swapping in the live broker later is a
// constructor-time choice rather than a code change at every call site.
//
// Throws std::invalid_argument on order-validation failure (mirrors
// the original Python app's ValueError), matching the existing
// "reject, don't crash the UI" behavior at call sites.
class BrokerInterface {
public:
    virtual ~BrokerInterface() = default;

    virtual Account& addAccount(const std::string& name, double cash) = 0;
    virtual void setCurrent(const std::string& name) = 0;
    virtual Account& acct() = 0;
    virtual const Account& acct() const = 0;
    virtual const std::string& current() const = 0;
    virtual std::map<std::string, Account>& accounts() = 0;

    virtual Position& position(const std::string& symbol) = 0;

    virtual Order& submitLimit(const std::string& symbol, const std::string& side,
                              int shares, double limit_price,
                              const std::string& parent_id = "",
                              const std::string& note = "",
                              bool allow_short = false) = 0;

    virtual std::pair<Order*, Order*> submitBracket(const std::string& symbol,
                                                    int shares, double buy_cap,
                                                    double sell_target) = 0;

    virtual bool cancel(const std::string& order_id) = 0;
    virtual int cancelAll() = 0;
    virtual int cancelAutobotOrders(const std::string& symbol) = 0;

    // Returns true if any order filled/changed for this symbol.
    virtual bool process(const std::string& symbol, double price) = 0;

    virtual int panicClose(const std::map<std::string, double>& prices,
                           bool cancel_first = true) = 0;

    virtual double marketValue(const std::map<std::string, double>& prices) const = 0;
    virtual double equity(const std::map<std::string, double>& prices) const = 0;
    virtual double unrealized(const std::string& symbol, double price) const = 0;
    virtual double totalUnrealized(const std::map<std::string, double>& prices) const = 0;

    virtual std::vector<Order*> fills() = 0;
    virtual std::vector<Order*> openOrders() = 0;
};
