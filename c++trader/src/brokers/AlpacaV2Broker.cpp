#include "AlpacaV2Broker.h"
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <stdexcept>

using json = nlohmann::json;

namespace {
size_t writeCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    static_cast<std::string*>(userp)->append(static_cast<char*>(contents), total);
    return total;
}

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
    struct tm tmResult;
    localtime_r(&t, &tmResult);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", &tmResult);
    return buf;
}

// Share-weighted average price of `symbol`'s FILLED BUYs in the last 5
// minutes, computed fresh from this mirror's own order history every
// time rather than trusted from a long-lived mutable Position.avg_price
// field. Per direct user request, after that field kept ending up
// stale/wrong in ways that were hard to fully pin down across several
// real, confirmed incidents this session -- a short bounded window
// recomputed from scratch can't accumulate the kind of cross-lot
// contamination a single running average is vulnerable to. Returns 0.0
// if no BUY fill for this symbol exists in the window (caller falls
// back to pos.avg_price in that case).
constexpr double kRecentBuyWindowSec = 300.0;
double recentBuyAvgPrice(const Account& a, const std::string& symbol, double now) {
    double totalCost = 0.0;
    int totalShares = 0;
    for (auto& o : a.orders) {
        if (o.symbol != symbol || o.side != "BUY" || o.status != "FILLED") continue;
        if (o.filled_ts <= 0.0 || (now - o.filled_ts) > kRecentBuyWindowSec) continue;
        totalCost += o.filled_price * o.shares;
        totalShares += o.shares;
    }
    return totalShares > 0 ? totalCost / totalShares : 0.0;
}

// Separate baseline file from AlpacaBroker's -- same persisted-once,
// keyed-by-account-number pattern (see AlpacaBroker.cpp's
// loadOrSetStartingCash for the full "why" -- restarting while cash is
// tied up in open positions makes raw current cash a nonsense baseline
// if re-captured every launch).
std::string baselinePath() {
    const char* home = std::getenv("HOME");
    return (home ? std::string(home) : std::string(".")) + "/.cpptrader_alpacav2_baseline.json";
}

double loadOrSetStartingCash(const std::string& accountId, double currentCash) {
    std::string path = baselinePath();
    json root;
    {
        std::ifstream in(path);
        if (in) { try { in >> root; } catch (...) { root = json::object(); } }
    }
    if (root.contains(accountId)) return root[accountId].get<double>();
    root[accountId] = currentCash;
    std::ofstream out(path);
    if (out) out << root.dump(2);
    return currentCash;
}
} // namespace

AlpacaV2Broker::AlpacaV2Broker(AlpacaConfig config, double mirror_starting_cash)
    : config_(std::move(config)) {
    trading_base_url_ = config_.paper
        ? "https://paper-api.alpaca.markets/v2"
        : "https://api.alpaca.markets/v2";
    data_base_url_ = "https://data.alpaca.markets/v2";

    http_request = curlRequest;

    current_ = "default";
    addAccount("default", mirror_starting_cash);
}

std::string AlpacaV2Broker::authedRequest(const std::string& method, const std::string& url,
                                          const std::string& body) {
    // Deliberately NOT holding mu_ -- same rule as AlpacaBroker::
    // authedRequest: a real network call must never run while holding
    // the lock that guards accounts_/current_, or every main-thread
    // read would block for the full HTTP round-trip.
    return http_request(method, url, config_.api_key, config_.api_secret, body);
}

std::string AlpacaV2Broker::nextPlaceholderId() { return "pending-" + hexId(); }

void AlpacaV2Broker::loadAccount() {
    std::string body = authedRequest("GET", trading_base_url_ + "/account");
    json j = json::parse(body);

    std::string accountId = j.value("account_number", "alpaca");
    double cash = std::stod(j.value("cash", "0"));
    double startingCash = loadOrSetStartingCash(accountId, cash);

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
        // Non-fatal -- mirror just starts with no known positions.
    }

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
        // Non-fatal.
    }

    std::lock_guard<std::mutex> lk(mu_);
    Account& a = accounts_[accountId.empty() ? "default" : accountId];
    a.name = accountId;
    a.cash = cash;
    a.starting_cash = startingCash;
    for (auto& [sym, pos] : positions) {
        a.positions[sym] = pos;
        // Protect a seeded position's real cost basis from reconciliation
        // the same way a same-session fill does -- without this, a
        // symbol with shares already held BEFORE this launch (seeded
        // with a real avg_price from Alpaca's own /positions here) had
        // NO fill history yet from this session's perspective, so it
        // was still exposed to the exact share-count reconciliation race
        // applyPositionUpdates() guards against for already-fill-tracked
        // symbols. Confirmed live: AMZN, seeded with a real $190.97 avg
        // cost from a pre-existing position, had its FIRST same-session
        // BUY's weighted-average update corrupted by this gap, then a
        // SELL minutes later computed pnl against the stale $190.97
        // instead of the correct blended cost, reporting +$381.67 on a
        // real ~$0.84 loss.
        if (pos.shares != 0) symbols_with_local_fill_history_.insert(sym);
    }
    for (auto& o : openOrdersFromAlpaca) a.orders.push_back(o);
    current_ = accountId;
    account_loaded_ = true;
    // realized_pnl deliberately starts at whatever the freshly-
    // constructed Account default is (0.0) -- this broker's
    // realized_pnl is purely a running sum of per-fill pnl going
    // forward, exactly like PaperBroker after a fresh construction, not
    // a re-derivation from Alpaca's all-time equity history.
}

Account& AlpacaV2Broker::addAccount(const std::string& nameIn, double cash) {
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

void AlpacaV2Broker::setCurrent(const std::string& name) {
    std::lock_guard<std::mutex> lk(mu_);
    if (accounts_.count(name)) current_ = name;
}

Account& AlpacaV2Broker::acct() {
    std::lock_guard<std::mutex> lk(mu_);
    return accounts_[current_];
}
const Account& AlpacaV2Broker::acct() const {
    std::lock_guard<std::mutex> lk(mu_);
    return accounts_.at(current_);
}

Position& AlpacaV2Broker::position(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    return accounts_[current_].positions[symbol];
}

Order& AlpacaV2Broker::submitLimit(const std::string& symbol, const std::string& side,
                                   int shares, double limit_price,
                                   const std::string& parent_id,
                                   const std::string& note, bool allow_short) {
    if (!account_loaded_) throw std::invalid_argument("AlpacaV2Broker: call loadAccount() first");
    if (shares <= 0) throw std::invalid_argument("Shares must be greater than zero.");
    if (limit_price <= 0) throw std::invalid_argument("Limit price must be greater than zero.");

    // Hard, ATOMIC clamp against the local mirror -- this is what makes
    // a short actually impossible, not just unlikely. Two concurrent
    // SELL calls for the same symbol (profit-lock and panic firing in
    // the same 0.5s tick, or a cancel-then-resubmit race) previously
    // could both pass a per-order fetchRealHeldShares() check and each
    // independently sell up to the full position, collectively
    // overselling into a real short -- confirmed live. Reserving shares
    // HERE, synchronously, under the SAME lock as placeholder creation
    // (no gap between "check" and "commit" for a second concurrent call
    // to race into) is what actually closes that hole. The background-
    // thread real-Alpaca check in placeOrderInBackground() remains as a
    // second, independent safety net against local-mirror drift, but it
    // alone was provably not enough against same-process concurrency.
    if (side == "SELL" && !allow_short) {
        std::lock_guard<std::mutex> lk(mu_);
        int localHeld = accounts_[current_].positions[symbol].shares;
        int alreadyReserved = 0;
        for (auto& o : accounts_[current_].orders) {
            if (o.symbol == symbol && o.side == "SELL" &&
                (o.status == "OPEN" || o.status == "SUBMITTING")) {
                alreadyReserved += o.shares;
            }
        }
        int available = localHeld - alreadyReserved;
        if (available <= 0) {
            throw std::invalid_argument(
                "Refusing SELL " + symbol + ": no shares available locally (" +
                std::to_string(localHeld) + " held, " + std::to_string(alreadyReserved) +
                " already reserved by other pending sells) -- would open a short");
        }
        if (shares > available) shares = available;
    }
    if (side == "BUY") {
        std::lock_guard<std::mutex> lk(mu_);
        auto dbIt = last_buy_ts_.find(symbol);
        if (dbIt != last_buy_ts_.end() && nowTs() - dbIt->second < kBuyDebounceSec) {
            throw std::invalid_argument(
                "Refusing BUY " + symbol + ": another buy for this symbol was just placed, "
                "waiting for the local position mirror to catch up with its fill");
        }
        last_buy_ts_[symbol] = nowTs();
    }

    std::string placeholderId = nextPlaceholderId();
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
        order.status = "SUBMITTING";
        order.account = current_;
        order.parent_id = parent_id;
        order.note = note;
        accounts_[current_].orders.push_back(order);
        // Protect this symbol from applyPositionUpdates()'s remote-
        // snapshot reconciliation starting NOW, before the order even
        // reaches Alpaca -- marking it only once applyOrderUpdates()
        // later confirms a FILL left a real gap for a brand-new symbol's
        // FIRST-EVER order: the position poll (a separate background
        // cycle) could read Alpaca's real /positions showing the fill
        // already landed and set pos.shares from that BEFORE
        // applyOrderUpdates() got to apply the matching BUY's weighted-
        // average formula, which then added filledQty on TOP of that
        // already-synced share count against a cost basis that only
        // reflected it once -- confirmed live: SENS bought 93 shares
        // once, for real, at $10.72, and ended up with shares=186,
        // avg_price=$5.36 (off by exactly 2x, the signature of shares
        // counted twice against cost counted once).
        symbols_with_local_fill_history_.insert(symbol);
    }

    std::thread(&AlpacaV2Broker::placeOrderInBackground, this,
               placeholderId, symbol, side, shares, limit_price, allow_short).detach();

    std::lock_guard<std::mutex> lk(mu_);
    for (auto& o : accounts_[current_].orders) {
        if (o.id == placeholderId) return o;
    }
    throw std::runtime_error("AlpacaV2Broker::submitLimit: placeholder order vanished");
}

int AlpacaV2Broker::fetchRealHeldShares(const std::string& symbol) {
    try {
        std::string body = authedRequest("GET", trading_base_url_ + "/positions/" + symbol);
        json j = json::parse(body);
        return static_cast<int>(std::stod(j.value("qty", "0")));
    } catch (...) {
        return 0;
    }
}

void AlpacaV2Broker::placeOrderInBackground(std::string placeholderId, std::string symbol,
                                            std::string side, int shares, double limit_price,
                                            bool allow_short) {
    // Final real-shares confirmation against Alpaca itself, done HERE
    // (on this already-async background thread, right before the real
    // POST) rather than back in submitLimit()/submitMarket() on the
    // caller's thread. An earlier version trusted the LOCAL position
    // mirror directly at that point to avoid a blocking network call
    // on the main UI thread (which did fix a real freeze) -- but the
    // local mirror can be stale/wrong in exactly the ways Alpaca's own
    // books never are (a fill not yet applied, a reconciliation race,
    // two sell paths racing before either updates shares), and trusting
    // it let a real SELL slip through for more shares than actually
    // held, silently opening a genuine short on the live paper account.
    // Confirmed live: shorts showing up that should never have been
    // possible. This network call costs nothing extra on the main
    // thread since placeOrderInBackground already runs detached and
    // already makes one network call (the POST) -- adding a GET first
    // keeps the safety check real without reintroducing the freeze.
    if (side == "SELL" && !allow_short) {
        int held = fetchRealHeldShares(symbol);
        if (shares > held) {
            if (held <= 0) {
                std::lock_guard<std::mutex> lk(mu_);
                for (auto& [name, acct] : accounts_) {
                    for (auto& o : acct.orders) {
                        if (o.id == placeholderId) {
                            o.status = "REJECTED";
                            o.note += " (rejected: no shares actually held on Alpaca)";
                            return;
                        }
                    }
                }
                return;
            }
            shares = held;
        }
    }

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
                o.id = alpacaOrderId;
                o.status = "OPEN";
            }
            return;
        }
    }
}

Order& AlpacaV2Broker::submitMarket(const std::string& symbol, const std::string& side,
                                   int shares, const std::string& note) {
    if (!account_loaded_) throw std::invalid_argument("AlpacaV2Broker: call loadAccount() first");
    if (shares <= 0) throw std::invalid_argument("Shares must be greater than zero.");
    if (side != "BUY" && side != "SELL") throw std::invalid_argument("side must be BUY or SELL");

    // Same atomic reserve-against-the-local-mirror clamp as
    // submitLimit() above -- see its comment for why a per-order-only
    // check (even against real Alpaca data) isn't enough against two
    // concurrent SELLs for the same symbol racing each other.
    if (side == "SELL") {
        std::lock_guard<std::mutex> lk(mu_);
        int localHeld = accounts_[current_].positions[symbol].shares;
        int alreadyReserved = 0;
        for (auto& o : accounts_[current_].orders) {
            if (o.symbol == symbol && o.side == "SELL" &&
                (o.status == "OPEN" || o.status == "SUBMITTING")) {
                alreadyReserved += o.shares;
            }
        }
        int available = localHeld - alreadyReserved;
        if (available <= 0) {
            throw std::invalid_argument(
                "Refusing SELL " + symbol + ": no shares available locally (" +
                std::to_string(localHeld) + " held, " + std::to_string(alreadyReserved) +
                " already reserved by other pending sells) -- would open a short");
        }
        if (shares > available) shares = available;
    }

    std::string placeholderId = nextPlaceholderId();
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
        order.limit_price = 0.0;
        order.created = hhmmss();
        order.created_ts = nowTs();
        order.status = "SUBMITTING";
        order.account = current_;
        order.note = note;
        accounts_[current_].orders.push_back(order);
        // Same reasoning as submitLimit() -- protect from the moment an
        // order for this symbol exists, not from the moment it fills.
        symbols_with_local_fill_history_.insert(symbol);
    }

    std::thread(&AlpacaV2Broker::placeOrderInBackground, this,
               placeholderId, symbol, side, shares, 0.0, /*allow_short=*/false).detach();

    std::lock_guard<std::mutex> lk(mu_);
    for (auto& o : accounts_[current_].orders) {
        if (o.id == placeholderId) return o;
    }
    throw std::runtime_error("AlpacaV2Broker::submitMarket: placeholder order vanished");
}

std::pair<Order*, Order*> AlpacaV2Broker::submitBracket(const std::string& symbol,
                                                        int shares, double buy_cap,
                                                        double sell_target) {
    Order& parent = submitLimit(symbol, "BUY", shares, buy_cap, "", "bracket parent");
    if (sell_target <= 0) throw std::invalid_argument("Bracket needs a valid sell target.");
    throw std::runtime_error(
        "AlpacaV2Broker::submitBracket: not supported yet -- parent leg " +
        parent.id + " was placed as a plain limit order; cancel it manually.");
}

bool AlpacaV2Broker::cancel(const std::string& order_id) {
    if (!account_loaded_) return false;
    bool existedAndCancellable = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& o : accounts_[current_].orders) {
            if (o.id == order_id && (o.status == "OPEN" || o.status == "PENDING_PARENT" ||
                                     o.status == "SUBMITTING")) {
                existedAndCancellable = true;
            }
        }
    }
    if (!existedAndCancellable) return false;

    // Synchronous DELETE, not fire-and-forget on a detached thread --
    // callers (maybeInstantBuyOnDip/OnRise, the 300s force-exit paths,
    // penny-chase) treat this bool return as "the old order is gone,
    // safe to submit a replacement now." A detached background DELETE
    // with no confirmation meant the replacement could go out before
    // Alpaca actually processed the cancellation -- if the ORIGINAL
    // order filled for real in that gap, both it and the replacement
    // fill against the same position, and whichever fill lands second
    // reads a cost basis already mutated by the first, producing a
    // phantom pnl on what looks like one clean trade (confirmed live:
    // JLHL showed a BUY 108 @ $9.21 then SELL 108 @ $9.12 seconds
    // later reporting +$487.62 -- the sell's cost basis was read from
    // an entirely separate, still-open JLHL lot at $4.61 avg, exactly
    // consistent with two real fills interleaving against one shared
    // Position). This costs one extra network round-trip per cancel,
    // but a wrong confirmation here is worse than being slightly slower.
    bool reallyCancelled = false;
    try {
        authedRequest("DELETE", trading_base_url_ + "/orders/" + order_id);
        reallyCancelled = true;
    } catch (...) {
        // Alpaca rejected the cancel -- most commonly because the order
        // already filled or is in a non-cancellable state. Treat as
        // "did not cancel" so the caller does NOT submit a replacement
        // on top of an order that's actually still live/already filled.
        reallyCancelled = false;
    }
    if (reallyCancelled) {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& o : accounts_[current_].orders) {
            if (o.id == order_id && (o.status == "OPEN" || o.status == "PENDING_PARENT" ||
                                     o.status == "SUBMITTING")) {
                o.status = "CANCELLED";
            }
        }
    }
    return reallyCancelled;
}

int AlpacaV2Broker::cancelAll() {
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

int AlpacaV2Broker::cancelAutobotOrders(const std::string& symbol) {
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

bool AlpacaV2Broker::process(const std::string& symbol, double /*price*/) {
    std::string body = fetchOrdersJson(symbol);
    if (body.empty()) return false;
    return applyOrderUpdates(symbol, body);
}

std::string AlpacaV2Broker::fetchOrdersJson(const std::string& symbol) {
    if (!account_loaded_) return "";
    std::string url = trading_base_url_ + "/orders?symbols=" + symbol + "&status=all&limit=500";
    try {
        return authedRequest("GET", url);
    } catch (...) {
        return "";
    }
}

bool AlpacaV2Broker::applyOrderUpdates(const std::string& /*symbol*/, const std::string& ordersJsonBody) {
    json arr;
    try {
        arr = json::parse(ordersJsonBody);
    } catch (...) {
        return false;
    }
    if (!arr.is_array()) return false;

    // Sort by filled_at (the real fill time), NOT submitted_at -- a
    // resting limit order can be submitted long before a brand-new
    // order that fills first; processing out of fill-order computes a
    // SELL's pnl against a stale/zero avg_price from before an
    // earlier-filling BUY in the same batch had updated it. filled_at
    // is present-but-null (not absent) for any not-yet-filled order --
    // nlohmann's .value() THROWS type_error.302 on a present-but-null
    // key rather than returning the default, so a null-safe accessor is
    // required here, not .value("filled_at", "").
    auto filledAtOrEmpty = [](const json& o) -> std::string {
        if (!o.contains("filled_at") || o["filled_at"].is_null()) return "";
        return o["filled_at"].get<std::string>();
    };
    std::vector<json> sorted;
    sorted.reserve(arr.size());
    for (auto& item : arr) sorted.push_back(item);
    std::stable_sort(sorted.begin(), sorted.end(), [&filledAtOrEmpty](const json& x, const json& y) {
        return filledAtOrEmpty(x) < filledAtOrEmpty(y);
    });

    std::lock_guard<std::mutex> lk(mu_);
    Account& a = accounts_[current_];
    bool changed = false;
    for (auto& remote : sorted) {
        std::string orderId = remote.value("id", "");
        std::string remoteStatus = remote.value("status", "");

        Order* local = nullptr;
        for (auto& o : a.orders) if (o.id == orderId) { local = &o; break; }
        if (!local) continue;

        // Idempotency guard: a fill must be applied to the position/cash
        // bookkeeping AT MOST ONCE, no matter how many times this order
        // id is matched/processed across polls or within one batch.
        // Confirmed live, repeatedly (SENS, OKTA, STAK all showed it):
        // a BUY's real share count landed correctly, but its avg_price
        // came out roughly HALF the real fill price -- the exact
        // signature of pos.shares already equal to filledQty (i.e. this
        // fill's shares applied once already) going into a SECOND
        // application of the weighted-average formula, which then adds
        // filledQty again on top against a cost basis that only ever
        // reflected it once. The status-transition guard below
        // (`mappedStatus != local->status`) was assumed sufficient to
        // prevent re-applying an already-FILLED order, but was never
        // actually proven airtight against every path that can touch
        // local->status or re-match this order id. This set is the
        // actual, direct guarantee: once a real order id's fill has been
        // applied here, it can never be applied again, full stop,
        // regardless of what local->status says.
        if (applied_fill_order_ids_.count(orderId)) continue;

        std::string mappedStatus =
            remoteStatus == "filled" ? "FILLED" :
            remoteStatus == "canceled" ? "CANCELLED" :
            remoteStatus == "rejected" ? "REJECTED" :
            (remoteStatus == "new" || remoteStatus == "accepted" ||
             remoteStatus == "partially_filled") ? "OPEN" : local->status;

        if (mappedStatus != local->status) {
            if (mappedStatus == "FILLED" && local->status != "FILLED") {
                applied_fill_order_ids_.insert(orderId);
                double fillPrice = remote.contains("filled_avg_price") &&
                                   !remote["filled_avg_price"].is_null()
                    ? std::stod(remote["filled_avg_price"].get<std::string>())
                    : local->limit_price;
                int filledQty = remote.contains("filled_qty")
                    ? std::stoi(remote.value("filled_qty", "0"))
                    : local->shares;
                if (filledQty <= 0) filledQty = local->shares;

                // Use the matched LOCAL order's own symbol, not this
                // function's parameter -- a caller batching multiple
                // symbols into one request with an empty-string symbol
                // arg would otherwise cross-contaminate every position
                // in the batch into one shared bucket.
                Position& pos = a.positions[local->symbol];
                symbols_with_local_fill_history_.insert(local->symbol);
                if (local->side == "BUY") {
                    std::fprintf(stderr,
                        "[PNL-DEBUG] BUY fill %s id=%s qty=%d fillPrice=%.4f "
                        "BEFORE: shares=%d avg=%.4f\n",
                        local->symbol.c_str(), orderId.c_str(), filledQty, fillPrice,
                        pos.shares, pos.avg_price);
                    // PaperBroker::process()'s exact BUY formula.
                    double cost = fillPrice * filledQty;
                    double old_value = pos.shares * pos.avg_price;
                    int new_shares = pos.shares + filledQty;
                    pos.avg_price = new_shares > 0 ? (old_value + cost) / new_shares : 0.0;
                    pos.shares = new_shares;
                    std::fprintf(stderr,
                        "[PNL-DEBUG] BUY fill %s AFTER: shares=%d avg=%.4f\n",
                        local->symbol.c_str(), pos.shares, pos.avg_price);
                    a.cash -= cost;
                    a.total_bought += cost;
                    local->pnl = 0.0;
                    // A fresh BUY re-opening this position makes any
                    // earlier flat-fallback stale -- confirmed live: left
                    // unindexed, a later SELL for this NEW position could
                    // still read last_known_avg_price_ from a completely
                    // unrelated earlier closing trade (JLHL/OLLI/CHWY all
                    // showed this: a real ~1% loss reported as a ~$475-500
                    // phantom "profit" because went_flat_ts_ was still
                    // "recent enough" from the OLD trade when the new
                    // SELL hit the pos.shares<=0 race below).
                    last_known_avg_price_.erase(local->symbol);
                    went_flat_ts_.erase(local->symbol);
                } else {
                    // PaperBroker::process()'s exact SELL formula, with
                    // one added guard: pos.shares <= 0 means this local
                    // mirror has no real tracked cost basis for this
                    // symbol right now -- computing (fillPrice - 0) *
                    // filledQty against a phantom zero basis would
                    // fabricate the entire sale as "profit" (the exact
                    // bug AlpacaBroker hit with DJT/BB). Falls back to
                    // the last known real avg_price (if this symbol
                    // went flat very recently) rather than silently
                    // treating pnl as 0.0 -- a forced-exit market sell
                    // and the standing limit sell it was meant to
                    // replace can BOTH end up filling for real (cancel()
                    // is fire-and-forget, doesn't confirm Alpaca actually
                    // cancelled first), and whichever fill processes
                    // second previously reported pnl as 0.0 for a sale
                    // that demonstrably moved real money (confirmed
                    // live: account cash/value increased but realized
                    // P&L never reflected it).
                    //
                    // pos.avg_price itself kept going stale/wrong in
                    // ways that were hard to fully pin down (confirmed
                    // live, repeatedly: JLHL/OLLI/CHWY/GME all showed a
                    // SELL's pnl computed against some OTHER, unrelated
                    // lot's cost basis). Per direct user request: stop
                    // trusting the long-lived mutable pos.avg_price
                    // field for pnl at all. Instead compute the real
                    // average BUY fill price for this symbol over the
                    // last 5 minutes, fresh, straight from this
                    // mirror's own already-confirmed order history
                    // every time -- a short, bounded window that can't
                    // accumulate cross-lot contamination the way one
                    // long-lived running average can.
                    double effectiveAvgPrice = recentBuyAvgPrice(a, local->symbol, nowTs());
                    if (effectiveAvgPrice <= 0.0) effectiveAvgPrice = pos.avg_price;
                    bool haveCostBasis = effectiveAvgPrice > 0.0;
                    double proceeds = fillPrice * filledQty;
                    double pnl = haveCostBasis ? (fillPrice - effectiveAvgPrice) * filledQty : 0.0;
                    a.cash += proceeds;
                    a.realized_pnl += pnl;
                    pos.shares -= filledQty;
                    if (pos.shares <= 0) {
                        if (pos.avg_price > 0.0) {
                            last_known_avg_price_[local->symbol] = pos.avg_price;
                            went_flat_ts_[local->symbol] = nowTs();
                        }
                        pos.shares = 0;
                        pos.avg_price = 0;
                    }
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

std::string AlpacaV2Broker::fetchPositionsJson() {
    if (!account_loaded_) return "";
    try {
        return authedRequest("GET", trading_base_url_ + "/positions");
    } catch (...) {
        return "";
    }
}

bool AlpacaV2Broker::applyPositionUpdates(const std::string& positionsJsonBody) {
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
        // Two separate time-window "grace period" attempts (20s, then
        // a recency check keyed off last_position_fill_ts_) BOTH kept
        // recurring the same bug, just shifted which field it hit:
        // Alpaca's own /positions snapshot can lag a just-confirmed
        // local fill for an UNPREDICTABLE stretch, not a fixed window,
        // so any time-based cutoff eventually gets outrun by real-world
        // lag. Confirmed live, repeatedly: a SELL immediately following
        // a BUY on the same symbol got pos.shares/avg_price silently
        // zeroed or reverted by THIS reconciliation pass between the
        // BUY's fill and the SELL's fill being processed, producing
        // phantom huge "profit" (stale fallback cost basis from an
        // unrelated earlier trade) or phantom exactly-$0.00 "profit"
        // (no fallback available) on real, measurable gains/losses.
        //
        // Fix: stop reconciling against TIME entirely. Key off whether
        // THIS mirror has ever recorded a real fill for this symbol at
        // all (has_local_fill_history, tracked permanently below, never
        // time-limited) -- if it has, the local mirror's own order-fill-
        // driven bookkeeping is authoritative, full stop, since it's
        // built from fills this code itself confirmed via Alpaca's real
        // order responses. Remote /positions is only trusted to seed a
        // symbol this mirror has NEVER touched (a position opened by
        // something other than this app -- Alpaca's own dashboard, a
        // previous binary, etc.) or to catch a genuinely missed fill on
        // a symbol with no fill history here at all.
        if (symbols_with_local_fill_history_.count(sym)) continue;
        // Reconcile SHARES ONLY -- never overwrite avg_price from this
        // remote snapshot even for a symbol this mirror has no fill
        // history for; avg_price for anything this mirror ever actually
        // trades is set exclusively by applyOrderUpdates() on a real
        // confirmed fill. This destroys the exact cost basis
        // AlpacaV2Broker's incremental realized_pnl formula
        // depends on -- confirmed live, repeatedly: a profit-lock sell
        // reported exactly $0.00 pnl moments after its own BUY had
        // filled, even with a 20s grace window in place. avg_price is
        // purely local bookkeeping from here on, updated ONLY by
        // applyOrderUpdates() on a real fill THIS mirror witnessed --
        // the actual risk this reconciliation pass exists to catch
        // (a missed/partially-raced fill leaving the SHARE COUNT wrong)
        // is still fully covered by the shares check below.
        if (local.shares != remotePos.shares) {
            local.shares = remotePos.shares;
            changed = true;
        }
    }
    // A symbol with a local position but no corresponding remote entry
    // SHOULD mean "fully closed on Alpaca's side" -- but Alpaca's own
    // /positions snapshot lags a just-filled BUY by up to a few seconds
    // (eventual consistency), and this poll's positions fetch and the
    // order-fill poll that just set a real avg_price run concurrently
    // with no ordering guarantee between them. Zeroing avg_price here
    // on a stale/premature "not found yet" reading destroys the exact
    // cost basis AlpacaV2Broker's incremental realized_pnl formula
    // depends on (unlike AlpacaBroker, which re-derives pnl from /account
    // equity and never relies on this field for pnl math) -- confirmed
    // live: every SELL reported exactly $0.00 pnl because pos.shares had
    // already been zeroed out here before the SELL's own fill was
    // processed. Only trust "remote says zero" once a real fill hasn't
    // touched this position very recently, giving Alpaca's own snapshot
    // time to catch up with a fill this mirror already knows is real.
    // Same fix as above, same reasoning: a time-based grace window here
    // kept getting outrun by Alpaca's unpredictable eventual-consistency
    // lag. A symbol this mirror has real fill history for is never
    // force-zeroed by "remote doesn't list it yet" -- that zeroing only
    // ever happens through applyOrderUpdates() actually confirming a
    // SELL fill that closes the position, which is always correct by
    // construction (it's driven by a real fill, not a remote snapshot
    // race).
    for (auto& [sym, local] : a.positions) {
        if (local.shares != 0 && !remotePositions.count(sym) &&
            !symbols_with_local_fill_history_.count(sym)) {
            local.shares = 0;
            local.avg_price = 0;
            changed = true;
        }
    }
    return changed;
}

int AlpacaV2Broker::panicClose(const std::map<std::string, double>& prices, bool cancel_first) {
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
            // Leave the position open if even the panic order fails to place.
        }
    }
    return sold;
}

double AlpacaV2Broker::marketValue(const std::map<std::string, double>& prices) const {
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

double AlpacaV2Broker::equity(const std::map<std::string, double>& prices) const {
    return acct().cash + marketValue(prices);
}

double AlpacaV2Broker::unrealized(const std::string& symbol, double price) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto& positions = accounts_.at(current_).positions;
    auto it = positions.find(symbol);
    if (it == positions.end() || it->second.shares == 0) return 0.0;
    return (price - it->second.avg_price) * it->second.shares;
}

double AlpacaV2Broker::totalUnrealized(const std::map<std::string, double>& prices) const {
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

std::vector<Order*> AlpacaV2Broker::fills() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<Order*> out;
    for (auto& o : accounts_[current_].orders) if (o.status == "FILLED") out.push_back(&o);
    return out;
}

std::vector<Order*> AlpacaV2Broker::openOrders() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<Order*> out;
    for (auto& o : accounts_[current_].orders) {
        if (o.status == "OPEN" || o.status == "PENDING_PARENT" || o.status == "SUBMITTING") {
            out.push_back(&o);
        }
    }
    return out;
}

double AlpacaV2Broker::fetchQuote(const std::string& symbol) {
    if (!account_loaded_) throw std::runtime_error("AlpacaV2Broker: call loadAccount() first");
    std::string url = data_base_url_ + "/stocks/" + symbol + "/trades/latest";
    std::string body = authedRequest("GET", url);
    json j = json::parse(body);
    return j["trade"].value("p", 0.0);
}

Quote AlpacaV2Broker::fetchMarketQuote(const std::string& symbol) {
    if (!account_loaded_) throw std::runtime_error("AlpacaV2Broker: call loadAccount() first");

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
    out.bid_ask_estimated = !out.has_bid_ask ||
        (out.price > 0.0 && (out.ask - out.bid) / out.price > 0.02);
    out.fetched_at = nowTs();
    out.source = DataSource::Live;
    return out;
}
