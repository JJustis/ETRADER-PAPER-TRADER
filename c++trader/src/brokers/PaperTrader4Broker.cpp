#include "PaperTrader4Broker.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <random>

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

// True when two unix timestamps fall on the same LOCAL calendar day.
// Alpaca V2 submits orders with time_in_force=day; this is the local
// analogue used to expire unfilled orders across a day boundary.
bool sameLocalDay(double a, double b) {
    std::time_t ta = static_cast<std::time_t>(a);
    std::time_t tb = static_cast<std::time_t>(b);
    struct tm x{}, y{};
    localtime_r(&ta, &x);
    localtime_r(&tb, &y);
    return x.tm_year == y.tm_year && x.tm_yday == y.tm_yday;
}
} // namespace

PaperTrader4Broker::PaperTrader4Broker(double starting_cash, double placement_latency_sec)
    : placement_latency_sec_(placement_latency_sec) {
    current_ = "default";
    addAccount("default", starting_cash);
}

Account& PaperTrader4Broker::addAccount(const std::string& nameIn, double cash) {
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

void PaperTrader4Broker::setCurrent(const std::string& name) {
    if (accounts_.count(name)) current_ = name;
}

Account& PaperTrader4Broker::acct() { return accounts_[current_]; }
const Account& PaperTrader4Broker::acct() const { return accounts_.at(current_); }

Position& PaperTrader4Broker::position(const std::string& symbol) {
    return acct().positions[symbol]; // default-constructs if absent
}

std::string PaperTrader4Broker::nextOrderId() { return hexId(); }

Order& PaperTrader4Broker::submitLimit(const std::string& symbol, const std::string& side,
                                       int shares, double limit_price,
                                       const std::string& parent_id,
                                       const std::string& note, bool allow_short) {
    if (shares <= 0) throw std::invalid_argument("Shares must be greater than zero.");
    if (limit_price <= 0) throw std::invalid_argument("Limit price must be greater than zero.");

    Account& a = acct();
    Position& pos = position(symbol);
    double now = nowTs();

    // AlpacaV2Broker-style SELL clamp: reserve already-pending sells
    // and clamp this request down to whatever is genuinely available.
    // Refusing outright (PaperBroker's behavior) is replaced with the
    // clamp so two racing sell paths can never oversell into a short.
    if (side == "SELL" && !allow_short) {
        int alreadyReserved = 0;
        for (auto& o : a.orders) {
            if (o.symbol == symbol && o.side == "SELL" &&
                (o.status == "OPEN" || o.status == "SUBMITTING")) {
                alreadyReserved += o.shares;
            }
        }
        int available = pos.shares - alreadyReserved;
        if (available <= 0) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                "Refusing SELL %s: no shares available locally (%d held, "
                "%d already reserved by other pending sells) -- would open a short",
                symbol.c_str(), pos.shares, alreadyReserved);
            throw std::invalid_argument(buf);
        }
        if (shares > available) shares = available;
    }

    if (side == "BUY") {
        // AlpacaV2Broker-style BUY debounce.
        auto dbIt = last_buy_ts_.find(symbol);
        if (dbIt != last_buy_ts_.end() && now - dbIt->second < kBuyDebounceSec_) {
            throw std::invalid_argument(
                "Refusing BUY " + symbol + ": another buy for this symbol was just placed, "
                "waiting for the local position mirror to catch up with its fill");
        }
        last_buy_ts_[symbol] = now;

        // Local cash validation (V2 delegates this to Alpaca).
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

    Order order;
    order.id = nextOrderId();
    order.symbol = symbol;
    order.side = side;
    order.shares = shares;
    order.limit_price = limit_price;
    order.created = hhmmss();
    order.created_ts = now;
    // The defining V2 behavior: the order is not OPEN yet. It stays
    // SUBMITTING until process() observes that placement latency has
    // elapsed, exactly like waiting for the remote POST to return.
    order.status = "SUBMITTING";
    order.account = current_;
    order.parent_id = parent_id;
    order.note = note;
    a.orders.push_back(order);
    return a.orders.back();
}

Order& PaperTrader4Broker::submitMarket(const std::string& symbol, const std::string& side,
                                        int shares, const std::string& note) {
    if (shares <= 0) throw std::invalid_argument("Shares must be greater than zero.");
    if (side != "BUY" && side != "SELL") throw std::invalid_argument("side must be BUY or SELL");

    Account& a = acct();
    Position& pos = position(symbol);
    double now = nowTs();

    if (side == "SELL") {
        int alreadyReserved = 0;
        for (auto& o : a.orders) {
            if (o.symbol == symbol && o.side == "SELL" &&
                (o.status == "OPEN" || o.status == "SUBMITTING")) {
                alreadyReserved += o.shares;
            }
        }
        int available = pos.shares - alreadyReserved;
        if (available <= 0) {
            throw std::invalid_argument(
                "Refusing SELL " + symbol + ": no shares available locally -- would open a short");
        }
        if (shares > available) shares = available;
    }

    Order order;
    order.id = nextOrderId();
    order.symbol = symbol;
    order.side = side;
    order.shares = shares;
    order.limit_price = 0.0; // market order marker, same as AlpacaV2Broker
    order.created = hhmmss();
    order.created_ts = now;
    order.status = "SUBMITTING";
    order.account = current_;
    order.note = note;
    a.orders.push_back(order);
    return a.orders.back();
}

std::pair<Order*, Order*> PaperTrader4Broker::submitBracket(const std::string& symbol,
                                                            int shares, double buy_cap,
                                                            double sell_target) {
    Order& parent = submitLimit(symbol, "BUY", shares, buy_cap, "", "bracket parent");
    if (sell_target <= 0) throw std::invalid_argument("Bracket needs a valid sell target.");

    std::string parentId = parent.id;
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
    child.parent_id = parentId;
    child.note = "bracket child";
    a.orders.push_back(child);

    for (auto& o : a.orders) {
        if (o.id == parentId) { o.child_id = child.id; break; }
    }
    Order* parentPtr = nullptr;
    Order* childPtr = nullptr;
    for (auto& o : a.orders) {
        if (o.id == parentId) parentPtr = &o;
        if (o.id == child.id) childPtr = &o;
    }
    return {parentPtr, childPtr};
}

bool PaperTrader4Broker::cancel(const std::string& order_id) {
    Account& a = acct();
    for (auto& o : a.orders) {
        if (o.id == order_id &&
            (o.status == "OPEN" || o.status == "PENDING_PARENT" ||
             o.status == "SUBMITTING")) {
            o.status = "CANCELLED";
            if (!o.parent_id.empty()) {
                for (auto& p : a.orders) {
                    if (p.id == o.parent_id && (p.status == "OPEN" || p.status == "SUBMITTING")) {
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

int PaperTrader4Broker::cancelAll() {
    int n = 0;
    for (auto& o : acct().orders) {
        if (o.status == "OPEN" || o.status == "PENDING_PARENT" || o.status == "SUBMITTING") {
            o.status = "CANCELLED";
            ++n;
        }
    }
    return n;
}

int PaperTrader4Broker::cancelAutobotOrders(const std::string& symbol) {
    int n = 0;
    for (auto& o : acct().orders) {
        if (o.symbol == symbol &&
            (o.status == "OPEN" || o.status == "SUBMITTING") &&
            o.note.rfind("autobot", 0) == 0) {
            o.status = "CANCELLED";
            ++n;
        }
    }
    return n;
}

bool PaperTrader4Broker::process(const std::string& symbol, double price) {
    bool changed = false;
    Account& a = acct();
    double now = nowTs();

    // 1. Lifecycle transitions, done for ALL symbols (not just this
    //    one) so an order whose tab was closed still advances/expires.
    for (auto& order : a.orders) {
        if (order.status == "SUBMITTING" &&
            now - order.created_ts >= placement_latency_sec_) {
            order.status = "OPEN";
            changed = true;
        }
        // Alpaca day-order analogue: an unfilled order from a previous
        // local calendar day expires instead of resting forever.
        if (order.status == "OPEN" && !sameLocalDay(order.created_ts, now)) {
            order.status = "EXPIRED";
            changed = true;
        }
    }

    if (price <= 0.0) return changed;

    // 2. PaperBroker's exact local matching engine.
    for (auto& order : a.orders) {
        if (order.status != "OPEN" || order.symbol != symbol) continue;

        bool isMarket = order.limit_price <= 0.0;
        if (!isMarket) {
            if (order.side == "BUY") {
                if (price > order.limit_price) continue;
            } else {
                if (price < order.limit_price) continue;
            }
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
        order.filled_at = hhmmss();
        order.filled_ts = nowTs();
        a.total_fills += 1;
        changed = true;

        // Mirror this real decision onto Alpaca, fire-and-forget. Called
        // AFTER the local ledger above is fully updated so the mirror
        // can never influence or race against this engine's own
        // accounting -- it's purely "also do this for real," not a
        // dependency this class relies on for anything.
        if (mirror_fill_) mirror_fill_(order.symbol, order.side, order.shares);
    }
    return changed;
}

int PaperTrader4Broker::panicClose(const std::map<std::string, double>& prices, bool cancel_first) {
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

double PaperTrader4Broker::marketValue(const std::map<std::string, double>& prices) const {
    double mv = 0.0;
    for (auto& [sym, pos] : acct().positions) {
        if (pos.shares) {
            auto it = prices.find(sym);
            if (it != prices.end()) mv += pos.shares * it->second;
        }
    }
    return mv;
}

double PaperTrader4Broker::equity(const std::map<std::string, double>& prices) const {
    return acct().cash + marketValue(prices);
}

double PaperTrader4Broker::unrealized(const std::string& symbol, double price) const {
    const Position* pos = nullptr;
    auto it = acct().positions.find(symbol);
    if (it == acct().positions.end() || it->second.shares == 0) return 0.0;
    pos = &it->second;
    return (price - pos->avg_price) * pos->shares;
}

double PaperTrader4Broker::totalUnrealized(const std::map<std::string, double>& prices) const {
    double total = 0.0;
    for (auto& [sym, pos] : acct().positions) {
        if (pos.shares) {
            auto it = prices.find(sym);
            if (it != prices.end()) total += (it->second - pos.avg_price) * pos.shares;
        }
    }
    return total;
}

std::vector<Order*> PaperTrader4Broker::fills() {
    std::vector<Order*> out;
    for (auto& o : acct().orders) if (o.status == "FILLED") out.push_back(&o);
    return out;
}

std::vector<Order*> PaperTrader4Broker::openOrders() {
    std::vector<Order*> out;
    for (auto& o : acct().orders) {
        if (o.status == "OPEN" || o.status == "PENDING_PARENT" ||
            o.status == "SUBMITTING") {
            out.push_back(&o);
        }
    }
    return out;
}
