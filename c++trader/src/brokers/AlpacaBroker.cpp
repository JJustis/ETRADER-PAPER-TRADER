#include "AlpacaBroker.h"
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdio>
#include <random>
#include <stdexcept>

using json = nlohmann::json;

namespace {
size_t writeCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    static_cast<std::string*>(userp)->append(static_cast<char*>(contents), total);
    return total;
}

// Default http_request — per-call curl easy handle, matching the
// thread-safety pattern already established in MarketData/EtradeBroker.
std::string curlRequest(const std::string& method, const std::string& url,
                        const std::string& api_key, const std::string& api_secret,
                        const std::string& body) {
    CURL* curl = curl_easy_init();
    if (!curl) throw std::runtime_error("curl_easy_init failed");

    std::string response;
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, ("APCA-API-KEY-ID: " + api_key).c_str());
    headers = curl_slist_append(headers, ("APCA-API-SECRET-KEY: " + api_secret).c_str());
    if (!body.empty()) headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);

    if (method == "POST") {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    } else if (method != "GET") {
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
        if (!body.empty()) curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    }

    CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        throw std::runtime_error(std::string("curl error: ") + curl_easy_strerror(res));
    }
    if (httpCode >= 400) {
        throw std::runtime_error("Alpaca HTTP " + std::to_string(httpCode) + ": " + response);
    }
    return response;
}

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
    char buf[16];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", std::localtime(&t));
    return buf;
}
} // namespace

AlpacaBroker::AlpacaBroker(AlpacaConfig config, double mirror_starting_cash)
    : config_(std::move(config)) {
    trading_base_url_ = config_.paper
        ? "https://paper-api.alpaca.markets/v2"
        : "https://api.alpaca.markets/v2";
    data_base_url_ = "https://data.alpaca.markets/v2";

    http_request = curlRequest;

    current_ = "default";
    addAccount("default", mirror_starting_cash);
}

std::string AlpacaBroker::authedRequest(const std::string& method, const std::string& url,
                                        const std::string& body) {
    // Deliberately NOT holding mu_ here -- this is the actual network
    // call, and it must never be made while holding the lock that
    // guards accounts_/current_, or every main-thread read (acct(),
    // position(), etc.) would block for the full HTTP round-trip
    // whenever a background thread is mid-request. Callers take mu_
    // only around the state they read/write, not around this call.
    return http_request(method, url, config_.api_key, config_.api_secret, body);
}

int AlpacaBroker::fetchRealHeldShares(const std::string& symbol) {
    try {
        std::string body = authedRequest("GET", trading_base_url_ + "/positions/" + symbol);
        json j = json::parse(body);
        return static_cast<int>(std::stod(j.value("qty", "0")));
    } catch (...) {
        return 0; // no position (404) or a transient failure -- either way, treat as "nothing confirmed held"
    }
}

void AlpacaBroker::loadAccount() {
    std::string body = authedRequest("GET", trading_base_url_ + "/account");
    json j = json::parse(body);

    std::string accountId = j.value("account_number", "alpaca");
    double cash = std::stod(j.value("cash", "0"));

    // Seed positions from Alpaca's real holdings -- without this, cash
    // reflects every fill ever recorded against this paper account
    // (across every previous run) while positions/orders would start
    // blank every launch, a permanent and confusing mismatch.
    std::vector<std::pair<std::string, Position>> positions;
    try {
        std::string posBody = authedRequest("GET", trading_base_url_ + "/positions");
        json posArr = json::parse(posBody);
        if (posArr.is_array()) {
            for (auto& p : posArr) {
                Position pos;
                pos.shares = static_cast<int>(std::stod(p.value("qty", "0")));
                pos.avg_price = std::stod(p.value("avg_entry_price", "0"));
                positions.emplace_back(p.value("symbol", ""), pos);
            }
        }
    } catch (...) {
        // Non-fatal -- mirror just starts with no known positions,
        // same as before this fix existed.
    }

    // Seed still-open orders the same way, so a limit order placed in
    // a previous session (or from Alpaca's own dashboard) is visible
    // to standingAutobotOrder()/openOrders() instead of being invisible
    // dead weight reserving cash on Alpaca's side with no local trace.
    std::vector<Order> openOrdersFromAlpaca;
    try {
        std::string ordBody = authedRequest("GET", trading_base_url_ + "/orders?status=open&limit=200");
        json ordArr = json::parse(ordBody);
        if (ordArr.is_array()) {
            for (auto& o : ordArr) {
                Order order;
                order.id = o.value("id", "");
                order.symbol = o.value("symbol", "");
                std::string side = o.value("side", "buy");
                order.side = side == "buy" ? "BUY" : "SELL";
                order.shares = static_cast<int>(std::stod(o.value("qty", "0")));
                order.limit_price = o.contains("limit_price") && !o["limit_price"].is_null()
                    ? std::stod(o["limit_price"].get<std::string>()) : 0.0;
                order.status = "OPEN";
                order.account = accountId;
                order.note = "autobot (restored from Alpaca)";
                if (!order.id.empty() && order.shares > 0) openOrdersFromAlpaca.push_back(order);
            }
        }
    } catch (...) {
        // Non-fatal -- same tolerance as the positions fetch above.
    }

    std::lock_guard<std::mutex> lk(mu_);
    Account& a = accounts_[accountId.empty() ? "default" : accountId];
    a.name = accountId;
    a.cash = cash;
    a.starting_cash = cash;
    for (auto& [sym, pos] : positions) a.positions[sym] = pos;
    for (auto& o : openOrdersFromAlpaca) a.orders.push_back(o);
    current_ = accountId;
    account_loaded_ = true;
}

Account& AlpacaBroker::addAccount(const std::string& nameIn, double cash) {
    std::lock_guard<std::mutex> lk(mu_);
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

void AlpacaBroker::setCurrent(const std::string& name) {
    std::lock_guard<std::mutex> lk(mu_);
    if (accounts_.count(name)) current_ = name;
}

Account& AlpacaBroker::acct() {
    std::lock_guard<std::mutex> lk(mu_);
    return accounts_[current_];
}
const Account& AlpacaBroker::acct() const {
    std::lock_guard<std::mutex> lk(mu_);
    return accounts_.at(current_);
}

Position& AlpacaBroker::position(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    return accounts_[current_].positions[symbol];
}

Order& AlpacaBroker::submitLimit(const std::string& symbol, const std::string& side,
                                 int shares, double limit_price,
                                 const std::string& parent_id,
                                 const std::string& note, bool allow_short) {
    if (!account_loaded_) throw std::invalid_argument("AlpacaBroker: call loadAccount() first");
    if (shares <= 0) throw std::invalid_argument("Shares must be greater than zero.");
    if (limit_price <= 0) throw std::invalid_argument("Limit price must be greater than zero.");

    // allow_short was accepted but ignored -- a SELL for more shares
    // than actually held just got submitted to Alpaca verbatim, which
    // silently opens a short (Alpaca's paper API doesn't reject this on
    // its own). Confirmed live: a stale/drifted local position count
    // let several SELLs oversell into real short positions (AR, DIS,
    // JNJ, OKTA, OLLI) that then sat completely unmanaged, since every
    // exit check in evaluate() is gated on `pos.shares > 0` -- none of
    // the strategies can see or close a short at all. None of this
    // app's strategies are designed to hold shorts, so this is a hard
    // clamp rather than a soft warning.
    if (side == "SELL" && !allow_short) {
        // Ask Alpaca directly rather than trusting the local mirror or
        // a timer -- see fetchRealHeldShares()'s header comment. Done
        // OUTSIDE mu_ since it's a real network call (same rule as
        // authedRequest() generally).
        int held = fetchRealHeldShares(symbol);
        std::lock_guard<std::mutex> lk(mu_);
        if (shares > held) {
            if (held <= 0) {
                throw std::invalid_argument(
                    "Refusing SELL " + symbol + ": no shares held (would open a short)");
            }
            shares = held; // clamp instead of rejecting outright -- still get out of what's actually held
        }
    } else if (side == "BUY") {
        std::lock_guard<std::mutex> lk(mu_);
        auto dbIt = last_buy_ts_.find(symbol);
        if (dbIt != last_buy_ts_.end() && nowTs() - dbIt->second < kBuyDebounceSec) {
            throw std::invalid_argument(
                "Refusing BUY " + symbol + ": another buy for this symbol was just placed, "
                "waiting for the local position mirror to catch up with its fill");
        }
        last_buy_ts_[symbol] = nowTs();
    }

    // Insert a placeholder synchronously (fast, no network) so the
    // caller gets an immediate Order& the same way every other
    // broker's submitLimit() does. The real Alpaca order id and
    // OPEN/REJECTED status land later via placeOrderInBackground(),
    // which updates THIS SAME Order object in place (matched by its
    // temporary placeholder id) rather than inserting a new one --
    // callers that re-look-up "the standing order" by symbol/side/note
    // (see AutoTraderBot::standingAutobotOrder) see the update
    // naturally on their next tick without needing to track IDs.
    std::string placeholderId = "pending-" + hexId();
    {
        std::lock_guard<std::mutex> lk(mu_);
        Order order;
        order.id = placeholderId;
        order.symbol = symbol;
        order.side = side;
        order.shares = shares;
        order.limit_price = limit_price;
        order.created = hhmmss();
        order.created_ts = nowTs();
        order.status = "SUBMITTING"; // not OPEN yet -- Alpaca hasn't accepted it
        order.account = current_;
        order.parent_id = parent_id;
        order.note = note;
        accounts_[current_].orders.push_back(order);
    }

    std::thread(&AlpacaBroker::placeOrderInBackground, this,
               placeholderId, symbol, side, shares, limit_price).detach();

    std::lock_guard<std::mutex> lk(mu_);
    for (auto& o : accounts_[current_].orders) {
        if (o.id == placeholderId) return o;
    }
    throw std::runtime_error("AlpacaBroker::submitLimit: placeholder order vanished");
}

void AlpacaBroker::placeOrderInBackground(std::string placeholderId, std::string symbol,
                                          std::string side, int shares, double limit_price) {
    json body;
    if (limit_price > 0) {
        body = {
            {"symbol", symbol},
            {"qty", std::to_string(shares)},
            {"side", side == "BUY" ? "buy" : "sell"},
            {"type", "limit"},
            {"limit_price", std::to_string(limit_price)},
            {"time_in_force", "day"},
        };
    } else {
        // limit_price <= 0 is this function's signal for a market
        // order (no price field at all) -- used by submitMarketSell(),
        // which needs to execute regardless of any locally-known
        // price, unlike every other caller here which always has a
        // real limit_price > 0.
        body = {
            {"symbol", symbol},
            {"qty", std::to_string(shares)},
            {"side", side == "BUY" ? "buy" : "sell"},
            {"type", "market"},
            {"time_in_force", "day"},
        };
    }

    std::string alpacaOrderId;
    bool rejected = false;
    try {
        std::string respBody = authedRequest("POST", trading_base_url_ + "/orders", body.dump());
        json resp = json::parse(respBody);
        alpacaOrderId = resp.value("id", "");
        if (alpacaOrderId.empty()) rejected = true;
    } catch (...) {
        rejected = true;
    }

    std::lock_guard<std::mutex> lk(mu_);
    for (auto& [name, acct] : accounts_) {
        for (auto& o : acct.orders) {
            if (o.id != placeholderId) continue;
            if (rejected) {
                o.status = "REJECTED";
            } else {
                o.id = alpacaOrderId; // swap placeholder id for the real one
                o.status = "OPEN";
            }
            return;
        }
    }
    // Placeholder no longer exists (e.g. account state was reset) --
    // nothing to update, the request was already sent either way.
}

Order& AlpacaBroker::submitMarket(const std::string& symbol, const std::string& side,
                                 int shares, const std::string& note) {
    if (!account_loaded_) throw std::invalid_argument("AlpacaBroker: call loadAccount() first");
    if (shares <= 0) throw std::invalid_argument("Shares must be greater than zero.");
    if (side != "BUY" && side != "SELL") throw std::invalid_argument("side must be BUY or SELL");

    // Same oversell guard as submitLimit() -- this is the path
    // sellAll() (forced panic/TP/trend-reversal exits), instant-
    // sell-on-rise, and the manual "Sell now" button all use. Queries
    // Alpaca directly (see fetchRealHeldShares()) rather than trusting
    // the local mirror or a timer -- done OUTSIDE mu_ since it's a
    // real network call.
    if (side == "SELL") {
        int held = fetchRealHeldShares(symbol);
        if (shares > held) {
            if (held <= 0) {
                throw std::invalid_argument(
                    "Refusing SELL " + symbol + ": no shares held (would open a short)");
            }
            shares = held;
        }
    }

    std::string placeholderId = "pending-" + hexId();
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (side == "BUY") {
            auto dbIt = last_buy_ts_.find(symbol);
            if (dbIt != last_buy_ts_.end() && nowTs() - dbIt->second < kBuyDebounceSec) {
                throw std::invalid_argument(
                    "Refusing BUY " + symbol + ": another buy for this symbol was just placed, "
                    "waiting for the local position mirror to catch up with its fill");
            }
            last_buy_ts_[symbol] = nowTs();
        }
        Order order;
        order.id = placeholderId;
        order.symbol = symbol;
        order.side = side;
        order.shares = shares;
        order.limit_price = 0.0; // market order -- no limit price
        order.created = hhmmss();
        order.created_ts = nowTs();
        order.status = "SUBMITTING";
        order.account = current_;
        order.note = note;
        accounts_[current_].orders.push_back(order);
    }

    // limit_price = 0 tells placeOrderInBackground() to send a market
    // order instead of a limit order (see its comment).
    std::thread(&AlpacaBroker::placeOrderInBackground, this,
               placeholderId, symbol, side, shares, 0.0).detach();

    std::lock_guard<std::mutex> lk(mu_);
    for (auto& o : accounts_[current_].orders) {
        if (o.id == placeholderId) return o;
    }
    throw std::runtime_error("AlpacaBroker::submitMarket: placeholder order vanished");
}

std::pair<Order*, Order*> AlpacaBroker::submitBracket(const std::string& symbol,
                                                      int shares, double buy_cap,
                                                      double sell_target) {
    // Alpaca DOES support native bracket orders (order_class:
    // "bracket" with take_profit/stop_loss legs) but that's a
    // different request shape than submitLimit's single-leg POST
    // /v2/orders body above. Not wired up yet -- same documented
    // limitation as EtradeBroker::submitBracket for now: place the
    // parent leg through the existing single-order path and refuse
    // to pretend the second leg is live.
    Order& parent = submitLimit(symbol, "BUY", shares, buy_cap, "", "bracket parent");
    if (sell_target <= 0) throw std::invalid_argument("Bracket needs a valid sell target.");
    throw std::runtime_error(
        "AlpacaBroker::submitBracket: not supported yet -- Alpaca has a "
        "native bracket order type (order_class=bracket) but this "
        "adapter doesn't construct that request shape yet (parent leg " +
        parent.id + " was placed as a plain limit order; cancel it manually).");
}

bool AlpacaBroker::cancel(const std::string& order_id) {
    if (!account_loaded_) return false;
    bool existedAndCancellable = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& o : accounts_[current_].orders) {
            if (o.id == order_id && (o.status == "OPEN" || o.status == "PENDING_PARENT" ||
                                     o.status == "SUBMITTING")) {
                existedAndCancellable = true;
                o.status = "CANCELLED"; // optimistic -- see cancelInBackground's comment
            }
        }
    }
    if (existedAndCancellable) {
        std::thread(&AlpacaBroker::cancelInBackground, this, order_id).detach();
    }
    return existedAndCancellable;
}

void AlpacaBroker::cancelInBackground(std::string order_id) {
    // Fire-and-forget DELETE -- the local mirror was already marked
    // CANCELLED optimistically in cancel() (matching the instant
    // feedback PaperBroker gives), since Alpaca cancels are
    // near-always honored for a resting limit order and waiting for
    // this round-trip before updating the UI would reintroduce the
    // exact stutter this whole async refactor exists to remove. If
    // the DELETE actually fails, the next process()/applyOrderUpdates()
    // poll will reconcile status from Alpaca's own order list anyway.
    try {
        authedRequest("DELETE", trading_base_url_ + "/orders/" + order_id);
    } catch (...) {
        // Reconciled on next poll regardless -- see comment above.
    }
}

int AlpacaBroker::cancelAll() {
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& o : accounts_[current_].orders) {
            if (o.status == "OPEN" || o.status == "PENDING_PARENT" || o.status == "SUBMITTING") {
                ids.push_back(o.id);
            }
        }
    }
    int n = 0;
    for (auto& id : ids) if (cancel(id)) ++n;
    return n;
}

int AlpacaBroker::cancelAutobotOrders(const std::string& symbol) {
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& o : accounts_[current_].orders) {
            if (o.symbol == symbol && o.status == "OPEN" &&
                o.note.rfind("autobot", 0) == 0) {
                ids.push_back(o.id);
            }
        }
    }
    int n = 0;
    for (auto& id : ids) if (cancel(id)) ++n;
    return n;
}

bool AlpacaBroker::process(const std::string& symbol, double /*price*/) {
    std::string body = fetchOrdersJson(symbol);
    if (body.empty()) return false;
    return applyOrderUpdates(symbol, body);
}

std::string AlpacaBroker::fetchOrdersJson(const std::string& symbol) {
    // Network-only, no state mutation -- safe to call from a
    // background thread (see UiApp::pollRemoteBrokerInBackground,
    // which calls this off the main thread and then marshals the
    // result back to applyOrderUpdates() on the main thread instead
    // of calling process() directly, since process()/applyOrderUpdates()
    // mutate this object's Account/Position/orders state and running
    // that concurrently with the main thread's reads for display
    // would be a data race).
    if (!account_loaded_) return "";
    std::string url = trading_base_url_ + "/orders?symbols=" + symbol + "&status=all&limit=50";
    try {
        return authedRequest("GET", url);
    } catch (...) {
        return ""; // transient network/API failure -- retry next poll
    }
}

bool AlpacaBroker::applyOrderUpdates(const std::string& symbol, const std::string& ordersJsonBody) {
    json arr;
    try {
        arr = json::parse(ordersJsonBody);
    } catch (...) {
        return false;
    }
    if (!arr.is_array()) return false;

    std::lock_guard<std::mutex> lk(mu_);
    Account& a = accounts_[current_];
    bool changed = false;
    for (auto& remote : arr) {
        std::string orderId = remote.value("id", "");
        std::string remoteStatus = remote.value("status", "");

        Order* local = nullptr;
        for (auto& o : a.orders) if (o.id == orderId) { local = &o; break; }
        if (!local) continue; // order this mirror didn't place -- ignore

        std::string mappedStatus =
            remoteStatus == "filled" ? "FILLED" :
            remoteStatus == "canceled" ? "CANCELLED" :
            remoteStatus == "rejected" ? "REJECTED" :
            (remoteStatus == "new" || remoteStatus == "accepted" ||
             remoteStatus == "partially_filled") ? "OPEN" : local->status;

        if (mappedStatus != local->status) {
            if (mappedStatus == "FILLED" && local->status != "FILLED") {
                double fillPrice = remote.contains("filled_avg_price") &&
                                   !remote["filled_avg_price"].is_null()
                    ? std::stod(remote["filled_avg_price"].get<std::string>())
                    : local->limit_price;
                int filledQty = remote.contains("filled_qty")
                    ? std::stoi(remote.value("filled_qty", "0"))
                    : local->shares;
                if (filledQty <= 0) filledQty = local->shares;

                Position& pos = a.positions[symbol];
                if (local->side == "BUY") {
                    double cost = fillPrice * filledQty;
                    double old_value = pos.shares * pos.avg_price;
                    int new_shares = pos.shares + filledQty;
                    pos.avg_price = new_shares > 0 ? (old_value + cost) / new_shares : 0.0;
                    pos.shares = new_shares;
                    a.cash -= cost;
                    a.total_bought += cost;
                    local->pnl = 0.0;
                } else {
                    double proceeds = fillPrice * filledQty;
                    double pnl = (fillPrice - pos.avg_price) * filledQty;
                    a.cash += proceeds;
                    a.realized_pnl += pnl;
                    pos.shares -= filledQty;
                    if (pos.shares <= 0) { pos.shares = 0; pos.avg_price = 0; }
                    a.total_sold += proceeds;
                    local->pnl = pnl;
                }
                local->filled_price = fillPrice;
                local->filled_at = hhmmss();
                local->filled_ts = nowTs();
                a.total_fills += 1;
            }
            local->status = mappedStatus;
            changed = true;
        }
    }
    return changed;
}

std::string AlpacaBroker::fetchPositionsJson() {
    if (!account_loaded_) return "";
    try {
        return authedRequest("GET", trading_base_url_ + "/positions");
    } catch (...) {
        return ""; // transient network/API failure -- retry next poll
    }
}

bool AlpacaBroker::applyPositionUpdates(const std::string& positionsJsonBody) {
    json arr;
    try {
        arr = json::parse(positionsJsonBody);
    } catch (...) {
        return false;
    }
    if (!arr.is_array()) return false;

    std::lock_guard<std::mutex> lk(mu_);
    Account& a = accounts_[current_];

    std::map<std::string, Position> remotePositions;
    for (auto& p : arr) {
        Position pos;
        pos.shares = static_cast<int>(std::stod(p.value("qty", "0")));
        pos.avg_price = std::stod(p.value("avg_entry_price", "0"));
        remotePositions[p.value("symbol", "")] = pos;
    }

    bool changed = false;
    for (auto& [sym, remotePos] : remotePositions) {
        Position& local = a.positions[sym];
        if (local.shares != remotePos.shares ||
            std::abs(local.avg_price - remotePos.avg_price) > 0.0001) {
            local = remotePos;
            changed = true;
        }
    }
    // A symbol with a local position but no corresponding remote entry
    // has been fully closed on Alpaca's side (e.g. the fill that
    // zeroed it raced past applyOrderUpdates() entirely).
    for (auto& [sym, local] : a.positions) {
        if (local.shares != 0 && !remotePositions.count(sym)) {
            local.shares = 0;
            local.avg_price = 0;
            changed = true;
        }
    }
    return changed;
}

int AlpacaBroker::panicClose(const std::map<std::string, double>& prices, bool cancel_first) {
    if (cancel_first) cancelAll();
    std::vector<std::pair<std::string, Position>> toSell;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& [sym, pos] : accounts_[current_].positions) {
            if (pos.shares > 0) toSell.emplace_back(sym, pos);
        }
    }
    int sold = 0;
    for (auto& [sym, pos] : toSell) {
        auto it = prices.find(sym);
        double limitPrice = it != prices.end() ? it->second * 0.99 : pos.avg_price * 0.99;
        try {
            submitLimit(sym, "SELL", pos.shares, limitPrice, "", "PANIC CLOSE");
            ++sold;
        } catch (...) {
            // Leave the position open if even the panic order fails to
            // place -- surfacing a stuck position beats pretending it
            // closed.
        }
    }
    return sold;
}

double AlpacaBroker::marketValue(const std::map<std::string, double>& prices) const {
    std::lock_guard<std::mutex> lk(mu_);
    double mv = 0.0;
    for (auto& [sym, pos] : accounts_.at(current_).positions) {
        if (pos.shares) {
            auto it = prices.find(sym);
            if (it != prices.end()) mv += pos.shares * it->second;
        }
    }
    return mv;
}

double AlpacaBroker::equity(const std::map<std::string, double>& prices) const {
    return acct().cash + marketValue(prices);
}

double AlpacaBroker::unrealized(const std::string& symbol, double price) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto& positions = accounts_.at(current_).positions;
    auto it = positions.find(symbol);
    if (it == positions.end() || it->second.shares == 0) return 0.0;
    return (price - it->second.avg_price) * it->second.shares;
}

double AlpacaBroker::totalUnrealized(const std::map<std::string, double>& prices) const {
    std::lock_guard<std::mutex> lk(mu_);
    double total = 0.0;
    for (auto& [sym, pos] : accounts_.at(current_).positions) {
        if (pos.shares) {
            auto it = prices.find(sym);
            if (it != prices.end()) total += (it->second - pos.avg_price) * pos.shares;
        }
    }
    return total;
}

std::vector<Order*> AlpacaBroker::fills() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<Order*> out;
    for (auto& o : accounts_[current_].orders) if (o.status == "FILLED") out.push_back(&o);
    return out;
}

std::vector<Order*> AlpacaBroker::openOrders() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<Order*> out;
    for (auto& o : accounts_[current_].orders) {
        if (o.status == "OPEN" || o.status == "PENDING_PARENT" || o.status == "SUBMITTING") {
            out.push_back(&o);
        }
    }
    return out;
}

double AlpacaBroker::fetchQuote(const std::string& symbol) {
    if (!account_loaded_) throw std::runtime_error("AlpacaBroker: call loadAccount() first");
    std::string url = data_base_url_ + "/stocks/" + symbol + "/trades/latest";
    std::string body = authedRequest("GET", url);
    json j = json::parse(body);
    return j["trade"].value("p", 0.0);
}

Quote AlpacaBroker::fetchMarketQuote(const std::string& symbol) {
    if (!account_loaded_) throw std::runtime_error("AlpacaBroker: call loadAccount() first");

    std::string tradeBody = authedRequest(
        "GET", data_base_url_ + "/stocks/" + symbol + "/trades/latest");
    std::string quoteBody = authedRequest(
        "GET", data_base_url_ + "/stocks/" + symbol + "/quotes/latest");
    json trade = json::parse(tradeBody);
    json quote = json::parse(quoteBody);

    Quote out;
    out.symbol = symbol;
    out.price = trade["trade"].value("p", 0.0);
    out.bid = quote["quote"].value("bp", 0.0);
    out.ask = quote["quote"].value("ap", 0.0);
    out.bid_size = quote["quote"].value("bs", int64_t{0});
    out.ask_size = quote["quote"].value("as", int64_t{0});
    out.has_bid_ask = out.bid > 0.0 && out.ask > 0.0;

    // Alpaca's free IEX feed (single-exchange, not consolidated) can
    // return ask=0 or a spread far wider than any real market for a
    // thin/choppy symbol -- confirmed live: RBLX ask=0, PANW spread
    // $443-$493, AZO spread $2842-$3239 on stocks that normally trade
    // pennies to a couple dollars wide. Flagged here via
    // bid_ask_estimated (despite bid/ask still holding the raw,
    // possibly-broken values) so the caller -- UiApp, which has real
    // 5-min price history this broker doesn't -- knows to substitute
    // its own 5-min low/high instead of trusting these numbers.
    out.bid_ask_estimated = !out.has_bid_ask ||
        (out.price > 0.0 && (out.ask - out.bid) / out.price > 0.02); // >2% of price

    out.fetched_at = nowTs();
    out.source = DataSource::Live;
    return out;
}
