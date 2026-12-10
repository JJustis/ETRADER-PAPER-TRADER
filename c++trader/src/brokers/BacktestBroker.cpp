#include "BacktestBroker.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>

namespace {
std::string hexId(std::mt19937& rng) {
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

BacktestBroker::BacktestBroker(double starting_cash, BacktestConfig config)
    : config_(config),
      rng_(config.rng_seed != 0 ? config.rng_seed
                                : std::random_device{}()) {
    current_ = "default";
    addAccount("default", starting_cash);
}

double BacktestBroker::rollUniform() {
    std::uniform_real_distribution<double> d(0.0, 1.0);
    return d(rng_);
}

Account& BacktestBroker::addAccount(const std::string& nameIn, double cash) {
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

void BacktestBroker::setCurrent(const std::string& name) {
    if (accounts_.count(name)) current_ = name;
}

Account& BacktestBroker::acct() { return accounts_[current_]; }
const Account& BacktestBroker::acct() const { return accounts_.at(current_); }

Position& BacktestBroker::position(const std::string& symbol) {
    return acct().positions[symbol];
}

std::string BacktestBroker::nextOrderId() { return hexId(rng_); }

Order& BacktestBroker::submitLimit(const std::string& symbol, const std::string& side,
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
            if (o.status == "OPEN" && o.side == "BUY") committed += o.limit_price * o.shares;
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

    // Rejection is modeled as a post-validation broker/exchange
    // hiccup, not a validation failure — the order is well-formed and
    // affordable, it just doesn't make it to the book this time.
    if (config_.rejection_prob > 0.0 && rollUniform() < config_.rejection_prob) {
        order.status = "REJECTED";
        ++total_rejections_;
        a.orders.push_back(order);
        return a.orders.back();
    }

    a.orders.push_back(order);
    return a.orders.back();
}

std::pair<Order*, Order*> BacktestBroker::submitBracket(const std::string& symbol,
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

bool BacktestBroker::cancel(const std::string& order_id) {
    Account& a = acct();
    for (auto& o : a.orders) {
        if (o.id == order_id && (o.status == "OPEN" || o.status == "PENDING_PARENT")) {
            o.status = "CANCELLED";
            if (!o.parent_id.empty()) {
                for (auto& p : a.orders) {
                    if (p.id == o.parent_id && p.status == "OPEN") p.status = "CANCELLED";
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

int BacktestBroker::cancelAll() {
    int n = 0;
    for (auto& o : acct().orders) {
        if (o.status == "OPEN" || o.status == "PENDING_PARENT") {
            o.status = "CANCELLED";
            ++n;
        }
    }
    return n;
}

int BacktestBroker::cancelAutobotOrders(const std::string& symbol) {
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

bool BacktestBroker::process(const std::string& symbol, double price) {
    if (!market_open_) return false; // no fills outside market hours
    bool changed = false;
    Account& a = acct();
    for (auto& order : a.orders) {
        if (order.status != "OPEN" || order.symbol != symbol) continue;
        if (order.side == "BUY") {
            if (price > order.limit_price) continue;
        } else {
            if (price < order.limit_price) continue;
        }

        // Slippage: always against the trader. Buys fill a bit worse
        // (higher), sells fill a bit worse (lower) than the crossed
        // price — a backtest that fills at the exact touch price
        // every time is quietly overstating performance.
        double slip = price * config_.slippage_pct;
        double fill_price = order.side == "BUY" ? price + slip : price - slip;
        double slip_cost = slip * order.shares;

        // Partial fill: covers a random fraction of the order's
        // shares (at least min_partial_fraction), leaving the rest
        // OPEN to fill on a later tick — same as how a real limit
        // order can rest partially filled against available
        // liquidity.
        int fillShares = order.shares;
        bool isPartial = config_.partial_fill_prob > 0.0 &&
                         rollUniform() < config_.partial_fill_prob &&
                         order.shares > 1;
        if (isPartial) {
            double frac = config_.min_partial_fraction +
                         rollUniform() * (1.0 - config_.min_partial_fraction);
            fillShares = std::max(1, static_cast<int>(order.shares * frac));
            if (fillShares >= order.shares) fillShares = order.shares - 1;
        }

        Position& pos = position(symbol);
        double fee = config_.fee_per_trade;

        if (order.side == "BUY") {
            double cost = fill_price * fillShares + fee;
            if (cost > a.cash) {
                order.status = "REJECTED";
                changed = true;
                continue;
            }
            double old_value = pos.shares * pos.avg_price;
            int new_shares = pos.shares + fillShares;
            pos.avg_price = (old_value + fill_price * fillShares) / new_shares;
            pos.shares = new_shares;
            a.cash -= cost;
            a.total_bought += fill_price * fillShares;
            order.pnl = 0.0;
        } else {
            double proceeds = fill_price * fillShares - fee;
            double pnl = (fill_price - pos.avg_price) * fillShares - fee;
            a.cash += proceeds;
            a.realized_pnl += pnl;
            pos.shares -= fillShares;
            if (pos.shares == 0) pos.avg_price = 0;
            a.total_sold += fill_price * fillShares;
            order.pnl = pnl;
        }

        total_fees_ += fee;
        total_slippage_cost_ += slip_cost;
        a.total_fills += 1;

        if (isPartial && fillShares < order.shares) {
            // Split: this order becomes the filled portion; a new
            // OPEN order carries the remainder, same id prefix so
            // it's traceable in the blotter.
            ++total_partial_fills_;
            int remaining = order.shares - fillShares;
            Order remainder = order;
            remainder.id = order.id + "-R";
            remainder.shares = remaining;
            remainder.created_ts = nowTs();
            a.orders.push_back(remainder);

            order.shares = fillShares;
            order.status = "FILLED";
            order.filled_price = fill_price;
            order.filled_at = hhmmss();
            order.filled_ts = nowTs();
        } else {
            order.status = "FILLED";
            order.filled_price = fill_price;
            order.filled_at = hhmmss();
            order.filled_ts = nowTs();
            if (!order.child_id.empty()) {
                for (auto& c : a.orders) {
                    if (c.id == order.child_id && c.status == "PENDING_PARENT") {
                        c.status = "OPEN";
                    }
                }
            }
        }
        changed = true;
    }
    return changed;
}

int BacktestBroker::panicClose(const std::map<std::string, double>& prices,
                               bool cancel_first) {
    if (cancel_first) cancelAll();
    int sold = 0;
    Account& a = acct();
    for (auto& [sym, pos] : a.positions) {
        if (pos.shares <= 0) continue;
        auto it = prices.find(sym);
        if (it == prices.end()) continue;
        double px = it->second;
        double proceeds = px * pos.shares - config_.fee_per_trade;
        double pnl = (px - pos.avg_price) * pos.shares - config_.fee_per_trade;
        a.cash += proceeds;
        a.realized_pnl += pnl;
        a.total_sold += px * pos.shares;
        total_fees_ += config_.fee_per_trade;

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
        order.filled_at = hhmmss();
        order.filled_ts = nowTs();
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

double BacktestBroker::marketValue(const std::map<std::string, double>& prices) const {
    double mv = 0.0;
    for (auto& [sym, pos] : acct().positions) {
        if (pos.shares) {
            auto it = prices.find(sym);
            if (it != prices.end()) mv += pos.shares * it->second;
        }
    }
    return mv;
}

double BacktestBroker::equity(const std::map<std::string, double>& prices) const {
    return acct().cash + marketValue(prices);
}

double BacktestBroker::unrealized(const std::string& symbol, double price) const {
    auto it = acct().positions.find(symbol);
    if (it == acct().positions.end() || it->second.shares == 0) return 0.0;
    return (price - it->second.avg_price) * it->second.shares;
}

double BacktestBroker::totalUnrealized(const std::map<std::string, double>& prices) const {
    double total = 0.0;
    for (auto& [sym, pos] : acct().positions) {
        if (pos.shares) {
            auto it = prices.find(sym);
            if (it != prices.end()) total += (it->second - pos.avg_price) * pos.shares;
        }
    }
    return total;
}

std::vector<Order*> BacktestBroker::fills() {
    std::vector<Order*> out;
    for (auto& o : acct().orders) if (o.status == "FILLED") out.push_back(&o);
    return out;
}

std::vector<Order*> BacktestBroker::openOrders() {
    std::vector<Order*> out;
    for (auto& o : acct().orders) {
        if (o.status == "OPEN" || o.status == "PENDING_PARENT") out.push_back(&o);
    }
    return out;
}
