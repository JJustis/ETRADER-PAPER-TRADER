#include "PaperBroker.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>
#include <sstream>

namespace {
std::string hexId() {
    static std::mt19937_64 rng{std::random_device{}()};
    static const char* hex = "0123456789ABCDEF";
    std::string s(8, '0');
    for (auto& c : s) c = hex[rng() % 16];
    return s;
}

double nowTs() {
    return std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string hhmmss() {
    auto t = std::time(nullptr);
    struct tm tmResult;
    localtime_r(&t, &tmResult);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", &tmResult);
    return buf;
}
} // namespace

PaperBroker::PaperBroker(double starting_cash) {
    current_ = "default";
    addAccount("default", starting_cash);
}

Account& PaperBroker::addAccount(const std::string& nameIn, double cash) {
    std::string name = nameIn.empty() ? "default" : nameIn;
    auto it = accounts_.find(name);
    if (it != accounts_.end()) return it->second;
    Account a;
    a.name = name;
    a.cash = cash;
    a.starting_cash = cash;
    accounts_[name] = a;
    return accounts_[name];
}

void PaperBroker::setCurrent(const std::string& name) {
    if (accounts_.count(name)) current_ = name;
}

Account& PaperBroker::acct() { return accounts_[current_]; }
const Account& PaperBroker::acct() const { return accounts_.at(current_); }

Position& PaperBroker::position(const std::string& symbol) {
    return acct().positions[symbol]; // default-constructs if absent
}

std::string PaperBroker::nextOrderId() { return hexId(); }

Order& PaperBroker::submitLimit(const std::string& symbol, const std::string& side,
                          int shares, double limit_price,
                          const std::string& parent_id,
                          const std::string& note, bool allow_short) {
    if (shares <= 0) throw std::invalid_argument("Shares must be greater than zero.");
    if (limit_price <= 0) throw std::invalid_argument("Limit price must be greater than zero.");

    Account& a = acct();
    Position& pos = position(symbol);

    if (side == "BUY") {
        double estimated = shares * limit_price;
        double committed = 0.0;
        for (auto& o : a.orders) {
            if (o.status == "OPEN" && o.side == "BUY") {
                committed += o.limit_price * o.shares;
            }
        }
        if (estimated + committed > a.cash) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                "Insufficient cash. Need $%.2f (plus $%.2f reserved), have $%.2f.",
                estimated, committed, a.cash);
            throw std::invalid_argument(buf);
        }
    }
    if (side == "SELL" && !allow_short) {
        int committed = 0;
        for (auto& o : a.orders) {
            if (o.status == "OPEN" && o.side == "SELL" && o.symbol == symbol) {
                committed += o.shares;
            }
        }
        if (shares + committed > pos.shares) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                "Only %d shares available to sell (%d already reserved).",
                pos.shares, committed);
            throw std::invalid_argument(buf);
        }
    }

    Order order;
    order.id = nextOrderId();
    order.symbol = symbol;
    order.side = side;
    order.shares = shares;
    order.limit_price = limit_price;
    order.created = hhmmss();
    order.created_ts = nowTs();
    order.account = current_;
    order.parent_id = parent_id;
    order.note = note;
    a.orders.push_back(order);
    return a.orders.back();
}

std::pair<Order*, Order*> PaperBroker::submitBracket(const std::string& symbol,
                                                int shares, double buy_cap,
                                                double sell_target) {
    Order& parent = submitLimit(symbol, "BUY", shares, buy_cap, "", "bracket parent");
    if (sell_target <= 0) throw std::invalid_argument("Bracket needs a valid sell target.");

    Account& a = acct();
    Order child;
    child.id = nextOrderId();
    child.symbol = symbol;
    child.side = "SELL";
    child.shares = shares;
    child.limit_price = sell_target;
    child.created = hhmmss();
    child.created_ts = nowTs();
    child.status = "PENDING_PARENT";
    child.account = current_;
    child.parent_id = parent.id;
    child.note = "bracket child";
    a.orders.push_back(child);

    // parent.child_id must point at the child we just appended;
    // re-find parent since the vector may have reallocated.
    for (auto& o : a.orders) {
        if (o.id == parent.id) { o.child_id = child.id; break; }
    }
    Order* parentPtr = nullptr;
    Order* childPtr = nullptr;
    for (auto& o : a.orders) {
        if (o.id == parent.id) parentPtr = &o;
        if (o.id == child.id) childPtr = &o;
    }
    return {parentPtr, childPtr};
}

bool PaperBroker::cancel(const std::string& order_id) {
    Account& a = acct();
    for (auto& o : a.orders) {
        if (o.id == order_id &&
            (o.status == "OPEN" || o.status == "PENDING_PARENT")) {
            o.status = "CANCELLED";
            if (!o.parent_id.empty()) {
                for (auto& p : a.orders) {
                    if (p.id == o.parent_id && p.status == "OPEN") {
                        p.status = "CANCELLED";
                    }
                }
            }
            if (!o.child_id.empty()) {
                for (auto& c : a.orders) {
                    if (c.id == o.child_id && c.status == "PENDING_PARENT") {
                        c.status = "CANCELLED";
                    }
                }
            }
            return true;
        }
    }
    return false;
}

int PaperBroker::cancelAll() {
    int n = 0;
    for (auto& o : acct().orders) {
        if (o.status == "OPEN" || o.status == "PENDING_PARENT") {
            o.status = "CANCELLED";
            ++n;
        }
    }
    return n;
}

int PaperBroker::cancelAutobotOrders(const std::string& symbol) {
    int n = 0;
    for (auto& o : acct().orders) {
        if (o.symbol == symbol && o.status == "OPEN" &&
            o.note.rfind("autobot", 0) == 0) {
            o.status = "CANCELLED";
            ++n;
        }
    }
    return n;
}

bool PaperBroker::process(const std::string& symbol, double price) {
    bool changed = false;
    Account& a = acct();
    for (auto& order : a.orders) {
        if (order.status != "OPEN" || order.symbol != symbol) continue;
        if (order.side == "BUY") {
            if (price > order.limit_price) continue;
        } else {
            if (price < order.limit_price) continue;
        }

        double fill_price = price;
        Position& pos = position(symbol);
        if (order.side == "BUY") {
            double cost = fill_price * order.shares;
            if (cost > a.cash) {
                order.status = "REJECTED";
                changed = true;
                continue;
            }
            double old_value = pos.shares * pos.avg_price;
            int new_shares = pos.shares + order.shares;
            pos.avg_price = (old_value + cost) / new_shares;
            pos.shares = new_shares;
            a.cash -= cost;
            a.total_bought += cost;
            order.pnl = 0.0;
            if (!order.child_id.empty()) {
                for (auto& c : a.orders) {
                    if (c.id == order.child_id && c.status == "PENDING_PARENT") {
                        c.status = "OPEN";
                    }
                }
            }
        } else {
            double proceeds = fill_price * order.shares;
            double pnl = (fill_price - pos.avg_price) * order.shares;
            a.cash += proceeds;
            a.realized_pnl += pnl;
            pos.shares -= order.shares;
            if (pos.shares == 0) pos.avg_price = 0;
            a.total_sold += proceeds;
            order.pnl = pnl;
        }

        order.status = "FILLED";
        order.filled_price = fill_price;
        order.filled_at = hhmmss(); order.filled_ts = nowTs();
        a.total_fills += 1;
        changed = true;
    }
    return changed;
}

int PaperBroker::panicClose(const std::map<std::string, double>& prices, bool cancel_first) {
    if (cancel_first) cancelAll();
    int sold = 0;
    Account& a = acct();
    for (auto& [sym, pos] : a.positions) {
        if (pos.shares <= 0) continue;
        auto it = prices.find(sym);
        if (it == prices.end()) continue;
        double px = it->second;
        double proceeds = px * pos.shares;
        double pnl = (px - pos.avg_price) * pos.shares;
        a.cash += proceeds;
        a.realized_pnl += pnl;
        a.total_sold += proceeds;

        Order order;
        order.id = nextOrderId();
        order.symbol = sym;
        order.side = "SELL";
        order.shares = pos.shares;
        order.limit_price = px;
        order.created = hhmmss();
        order.created_ts = nowTs();
        order.status = "FILLED";
        order.filled_price = px;
        order.filled_at = hhmmss(); order.filled_ts = nowTs();
        order.pnl = pnl;
        order.account = current_;
        order.note = "PANIC CLOSE";
        a.orders.push_back(order);
        a.total_fills += 1;
        pos.shares = 0;
        pos.avg_price = 0;
        ++sold;
    }
    return sold;
}

double PaperBroker::marketValue(const std::map<std::string, double>& prices) const {
    double mv = 0.0;
    for (auto& [sym, pos] : acct().positions) {
        if (pos.shares) {
            auto it = prices.find(sym);
            if (it != prices.end()) mv += pos.shares * it->second;
        }
    }
    return mv;
}

double PaperBroker::equity(const std::map<std::string, double>& prices) const {
    return acct().cash + marketValue(prices);
}

double PaperBroker::unrealized(const std::string& symbol, double price) const {
    const Position* pos = nullptr;
    auto it = acct().positions.find(symbol);
    if (it == acct().positions.end() || it->second.shares == 0) return 0.0;
    pos = &it->second;
    return (price - pos->avg_price) * pos->shares;
}

double PaperBroker::totalUnrealized(const std::map<std::string, double>& prices) const {
    double total = 0.0;
    for (auto& [sym, pos] : acct().positions) {
        if (pos.shares) {
            auto it = prices.find(sym);
            if (it != prices.end()) total += (it->second - pos.avg_price) * pos.shares;
        }
    }
    return total;
}

std::vector<Order*> PaperBroker::fills() {
    std::vector<Order*> out;
    for (auto& o : acct().orders) if (o.status == "FILLED") out.push_back(&o);
    return out;
}

std::vector<Order*> PaperBroker::openOrders() {
    std::vector<Order*> out;
    for (auto& o : acct().orders) {
        if (o.status == "OPEN" || o.status == "PENDING_PARENT") out.push_back(&o);
    }
    return out;
}
