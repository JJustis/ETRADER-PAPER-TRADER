#include "EtradeBroker.h"
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdio>
#include <random>
#include <sstream>
#include <stdexcept>

using json = nlohmann::json;

namespace {
size_t writeCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    static_cast<std::string*>(userp)->append(static_cast<char*>(contents), total);
    return total;
}

// Default http_request implementation — a per-call curl easy handle
// (never shared across threads/calls, matching the fix already
// applied to MarketData after a prior thread-safety bug there).
std::string curlRequest(const std::string& method, const std::string& url,
                        const std::string& auth_header, const std::string& body) {
    CURL* curl = curl_easy_init();
    if (!curl) throw std::runtime_error("curl_easy_init failed");

    std::string response;
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, ("Authorization: " + auth_header).c_str());
    if (!body.empty()) {
        headers = curl_slist_append(headers, "Content-Type: application/json");
    }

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
        throw std::runtime_error("E*TRADE HTTP " + std::to_string(httpCode) + ": " + response);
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

// Pulls a querystring param out of a response body like
// "oauth_token=X&oauth_token_secret=Y&oauth_callback_confirmed=true"
// (E*TRADE's request/access-token endpoints respond this way, not as
// JSON — the one place in this codebase that isn't JSON over REST).
std::string queryParam(const std::string& body, const std::string& key) {
    size_t pos = body.find(key + "=");
    if (pos == std::string::npos) return "";
    pos += key.size() + 1;
    size_t end = body.find('&', pos);
    return body.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
}
} // namespace

EtradeBroker::EtradeBroker(EtradeConfig config, double mirror_starting_cash)
    : config_(std::move(config)) {
    // E*TRADE hands out separate sandbox/production hosts; production
    // is intentionally not reachable through this class until Phase
    // 10 adds a deliberate, explicit real-money gate.
    base_url_ = config_.sandbox
        ? "https://apisb.etrade.com"
        : throw std::runtime_error("EtradeBroker: production mode not enabled (Phase 10 gate)");

    http_request = curlRequest;

    current_ = "default";
    addAccount("default", mirror_starting_cash);
}

std::string EtradeBroker::nextOrderId() { return hexId(); }

std::string EtradeBroker::authedRequest(const std::string& method, const std::string& url,
                                        const std::map<std::string, std::string>& params,
                                        const std::string& body) {
    std::string authHeader = oauth1::buildAuthHeader(
        method, url, config_.consumer_key, config_.consumer_secret,
        access_token_, access_token_secret_, params);
    return http_request(method, url, authHeader, body);
}

std::string EtradeBroker::requestToken() {
    std::string url = base_url_ + "/oauth/request_token";
    std::map<std::string, std::string> params = {{"oauth_callback", "oob"}};
    std::string authHeader = oauth1::buildAuthHeader(
        "GET", url, config_.consumer_key, config_.consumer_secret, "", "", params);
    std::string fullUrl = url + "?oauth_callback=oob";
    std::string body = http_request("GET", fullUrl, authHeader, "");

    request_token_ = queryParam(body, "oauth_token");
    request_token_secret_ = queryParam(body, "oauth_token_secret");
    if (request_token_.empty()) {
        throw std::runtime_error("EtradeBroker::requestToken: no oauth_token in response: " + body);
    }
    return authorizeUrl();
}

std::string EtradeBroker::authorizeUrl() const {
    if (request_token_.empty()) {
        throw std::runtime_error("EtradeBroker::authorizeUrl: call requestToken() first");
    }
    return "https://us.etrade.com/e/t/etws/authorize?key=" + config_.consumer_key +
           "&token=" + request_token_;
}

void EtradeBroker::exchangeVerifier(const std::string& verifier) {
    if (request_token_.empty()) {
        throw std::runtime_error("EtradeBroker::exchangeVerifier: call requestToken() first");
    }
    std::string url = base_url_ + "/oauth/access_token";
    std::string authHeader = oauth1::buildAuthHeader(
        "GET", url, config_.consumer_key, config_.consumer_secret,
        request_token_, request_token_secret_, {}, verifier);
    std::string body = http_request("GET", url, authHeader, "");

    access_token_ = queryParam(body, "oauth_token");
    access_token_secret_ = queryParam(body, "oauth_token_secret");
    if (access_token_.empty()) {
        throw std::runtime_error("EtradeBroker::exchangeVerifier: no oauth_token in response: " + body);
    }
}

void EtradeBroker::loadAccounts() {
    if (!isAuthorized()) throw std::runtime_error("EtradeBroker::loadAccounts: not authorized yet");
    std::string url = base_url_ + "/v1/accounts/list.json";
    std::string body = authedRequest("GET", url, {});

    json j = json::parse(body);
    auto& accountsArr = j["AccountListResponse"]["Accounts"]["Account"];
    if (accountsArr.empty()) {
        throw std::runtime_error("EtradeBroker::loadAccounts: sandbox account list is empty");
    }
    auto& first = accountsArr[0];
    etrade_account_id_key_ = first.value("accountIdKey", "");
    std::string accountId = first.value("accountId", "etrade");

    Account& a = addAccount(accountId, 0.0);
    current_ = accountId;

    // Pull the real (sandbox) cash balance to seed the mirror —
    // afterward, fills (not this call) keep it in sync.
    std::string balUrl = base_url_ + "/v1/accounts/" + etrade_account_id_key_ + "/balance.json";
    std::map<std::string, std::string> balParams = {
        {"instType", "BROKERAGE"}, {"realTimeNAV", "true"}};
    try {
        std::string balBody = authedRequest("GET", balUrl, balParams);
        json bj = json::parse(balBody);
        double cash = bj["BalanceResponse"]["Computed"]["cashAvailableForInvestment"].get<double>();
        a.cash = cash;
        a.starting_cash = cash;
    } catch (...) {
        // Sandbox balance payloads vary by E*TRADE's own mock data —
        // not fatal to leave cash at 0 if the shape doesn't match;
        // the mirror just won't reflect a real balance until an order
        // fill updates it from elsewhere.
    }
}

Account& EtradeBroker::addAccount(const std::string& nameIn, double cash) {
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

void EtradeBroker::setCurrent(const std::string& name) {
    if (accounts_.count(name)) current_ = name;
}

Account& EtradeBroker::acct() { return accounts_[current_]; }
const Account& EtradeBroker::acct() const { return accounts_.at(current_); }

Position& EtradeBroker::position(const std::string& symbol) {
    return acct().positions[symbol];
}

Order& EtradeBroker::submitLimit(const std::string& symbol, const std::string& side,
                                 int shares, double limit_price,
                                 const std::string& parent_id,
                                 const std::string& note, bool /*allow_short*/) {
    if (!isAuthorized()) throw std::invalid_argument("EtradeBroker: not authorized yet");
    if (shares <= 0) throw std::invalid_argument("Shares must be greater than zero.");
    if (limit_price <= 0) throw std::invalid_argument("Limit price must be greater than zero.");

    // E*TRADE's order placement is itself a two-call preview+place
    // flow (preview returns a previewId that place must echo back) —
    // both go to the same orders endpoint with different request
    // bodies per their docs.
    std::string previewUrl = base_url_ + "/v1/accounts/" + etrade_account_id_key_ + "/orders/preview.json";
    json orderDetail = {
        {"PreviewOrderRequest", {
            {"orderType", "EQ"},
            {"clientOrderId", nextOrderId()},
            {"Order", json::array({{
                {"allOrNone", false},
                {"priceType", "LIMIT"},
                {"orderTerm", "GOOD_FOR_DAY"},
                {"limitPrice", limit_price},
                {"Instrument", json::array({{
                    {"Product", {{"securityType", "EQ"}, {"symbol", symbol}}},
                    {"orderAction", side}, // "BUY" | "SELL"
                    {"quantityType", "QUANTITY"},
                    {"quantity", shares}
                }})}
            }})}
        }}
    };
    std::string previewBody = authedRequest("POST", previewUrl, {}, orderDetail.dump());
    json previewResp = json::parse(previewBody);
    std::string previewId = std::to_string(
        previewResp["PreviewOrderResponse"]["PreviewIds"][0]["previewId"].get<int64_t>());

    std::string placeUrl = base_url_ + "/v1/accounts/" + etrade_account_id_key_ + "/orders/place.json";
    json placeDetail = orderDetail;
    placeDetail["PlaceOrderRequest"] = placeDetail["PreviewOrderRequest"];
    placeDetail.erase("PreviewOrderRequest");
    placeDetail["PlaceOrderRequest"]["PreviewIds"] = json::array({{{"previewId", std::stoll(previewId)}}});
    std::string placeBody = authedRequest("POST", placeUrl, {}, placeDetail.dump());
    json placeResp = json::parse(placeBody);
    std::string etradeOrderId = std::to_string(
        placeResp["PlaceOrderResponse"]["OrderIds"][0]["orderId"].get<int64_t>());

    Order order;
    order.id = etradeOrderId; // mirror keyed by E*TRADE's own order id, not a local hexId
    order.symbol = symbol;
    order.side = side;
    order.shares = shares;
    order.limit_price = limit_price;
    order.created = hhmmss();
    order.created_ts = nowTs();
    order.account = current_;
    order.parent_id = parent_id;
    order.note = note;
    acct().orders.push_back(order);
    return acct().orders.back();
}

std::pair<Order*, Order*> EtradeBroker::submitBracket(const std::string& symbol,
                                                      int shares, double buy_cap,
                                                      double sell_target) {
    // E*TRADE sandbox doesn't expose a native bracket/OCO order type
    // through this adapter yet — synthesize the same two-leg,
    // parent/child relationship PaperBroker uses locally. The SELL
    // leg is placed for real against E*TRADE immediately (unlike
    // PaperBroker's PENDING_PARENT, which waits for a local fill
    // simulation) is NOT done here: E*TRADE has no concept of "wait
    // for sibling order to fill first" in a single call, so the
    // caller is responsible for not relying on bracket atomicity with
    // this broker. This is a known limitation, not an oversight.
    Order& parent = submitLimit(symbol, "BUY", shares, buy_cap, "", "bracket parent");
    if (sell_target <= 0) throw std::invalid_argument("Bracket needs a valid sell target.");
    throw std::runtime_error(
        "EtradeBroker::submitBracket: not supported — E*TRADE has no "
        "OCO/bracket primitive and this adapter does not synthesize "
        "one yet (parent leg " + parent.id + " was placed; cancel it manually).");
}

bool EtradeBroker::cancel(const std::string& order_id) {
    if (!isAuthorized()) return false;
    std::string url = base_url_ + "/v1/accounts/" + etrade_account_id_key_ + "/orders/cancel.json";
    json body = {{"CancelOrderRequest", {{"orderId", std::stoll(order_id)}}}};
    try {
        authedRequest("PUT", url, {}, body.dump());
    } catch (...) {
        return false;
    }
    for (auto& o : acct().orders) {
        if (o.id == order_id && (o.status == "OPEN" || o.status == "PENDING_PARENT")) {
            o.status = "CANCELLED";
            return true;
        }
    }
    return false;
}

int EtradeBroker::cancelAll() {
    int n = 0;
    for (auto& o : acct().orders) {
        if (o.status == "OPEN" || o.status == "PENDING_PARENT") {
            if (cancel(o.id)) ++n;
        }
    }
    return n;
}

int EtradeBroker::cancelAutobotOrders(const std::string& symbol) {
    int n = 0;
    for (auto& o : acct().orders) {
        if (o.symbol == symbol && o.status == "OPEN" &&
            o.note.rfind("autobot", 0) == 0) {
            if (cancel(o.id)) ++n;
        }
    }
    return n;
}

bool EtradeBroker::process(const std::string& symbol, double /*price*/) {
    if (!isAuthorized()) return false;
    std::string url = base_url_ + "/v1/accounts/" + etrade_account_id_key_ + "/orders.json";
    std::map<std::string, std::string> params = {{"symbol", symbol}};
    std::string body;
    try {
        body = authedRequest("GET", url, params);
    } catch (...) {
        return false; // transient network/API failure — try again next poll
    }

    json j;
    try {
        j = json::parse(body);
    } catch (...) {
        return false;
    }
    if (!j.contains("OrdersResponse") || !j["OrdersResponse"].contains("Order")) return false;

    bool changed = false;
    Account& a = acct();
    for (auto& remoteOrder : j["OrdersResponse"]["Order"]) {
        std::string orderId = std::to_string(remoteOrder.value("orderId", int64_t{0}));
        if (!remoteOrder.contains("OrderDetail")) continue;
        auto& detail = remoteOrder["OrderDetail"][0];
        std::string remoteStatus = detail.value("status", "");

        Order* local = nullptr;
        for (auto& o : a.orders) if (o.id == orderId) { local = &o; break; }
        if (!local) continue; // orders this mirror didn't place (e.g. placed from E*TRADE's own UI) are ignored

        std::string mappedStatus =
            remoteStatus == "EXECUTED" ? "FILLED" :
            remoteStatus == "CANCELLED" ? "CANCELLED" :
            remoteStatus == "REJECTED" ? "REJECTED" :
            remoteStatus == "OPEN" ? "OPEN" : local->status;

        if (mappedStatus != local->status) {
            if (mappedStatus == "FILLED" && local->status != "FILLED") {
                auto& instrument = detail["Instrument"][0];
                double fillPrice = instrument.value("averageExecutionPrice", local->limit_price);
                int filledQty = instrument.value("filledQuantity", local->shares);

                Position& pos = position(symbol);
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

int EtradeBroker::panicClose(const std::map<std::string, double>& prices, bool cancel_first) {
    if (cancel_first) cancelAll();
    int sold = 0;
    for (auto& [sym, pos] : acct().positions) {
        if (pos.shares <= 0) continue;
        auto it = prices.find(sym);
        double limitPrice = it != prices.end() ? it->second * 0.99 : pos.avg_price * 0.99;
        try {
            // Panic exit uses a marketable limit (1% through the last
            // known price) rather than a true market order — keeps
            // this adapter's only order-placement path (submitLimit)
            // as the single place order-shape logic lives.
            submitLimit(sym, "SELL", pos.shares, limitPrice, "", "PANIC CLOSE");
            ++sold;
        } catch (...) {
            // Leave the position open if even the panic order fails
            // to place — better to surface a stuck position than to
            // silently pretend it was closed.
        }
    }
    return sold;
}

double EtradeBroker::marketValue(const std::map<std::string, double>& prices) const {
    double mv = 0.0;
    for (auto& [sym, pos] : acct().positions) {
        if (pos.shares) {
            auto it = prices.find(sym);
            if (it != prices.end()) mv += pos.shares * it->second;
        }
    }
    return mv;
}

double EtradeBroker::equity(const std::map<std::string, double>& prices) const {
    return acct().cash + marketValue(prices);
}

double EtradeBroker::unrealized(const std::string& symbol, double price) const {
    auto it = acct().positions.find(symbol);
    if (it == acct().positions.end() || it->second.shares == 0) return 0.0;
    return (price - it->second.avg_price) * it->second.shares;
}

double EtradeBroker::totalUnrealized(const std::map<std::string, double>& prices) const {
    double total = 0.0;
    for (auto& [sym, pos] : acct().positions) {
        if (pos.shares) {
            auto it = prices.find(sym);
            if (it != prices.end()) total += (it->second - pos.avg_price) * pos.shares;
        }
    }
    return total;
}

std::vector<Order*> EtradeBroker::fills() {
    std::vector<Order*> out;
    for (auto& o : acct().orders) if (o.status == "FILLED") out.push_back(&o);
    return out;
}

std::vector<Order*> EtradeBroker::openOrders() {
    std::vector<Order*> out;
    for (auto& o : acct().orders) {
        if (o.status == "OPEN" || o.status == "PENDING_PARENT") out.push_back(&o);
    }
    return out;
}

double EtradeBroker::fetchSandboxQuote(const std::string& symbol) {
    if (!isAuthorized()) throw std::runtime_error("EtradeBroker: not authorized yet");
    std::string url = base_url_ + "/v1/market/quote/" + symbol + ".json";
    std::string body = authedRequest("GET", url, {});
    json j = json::parse(body);
    auto& all = j["QuoteResponse"]["QuoteData"][0]["All"];
    return all.value("lastTrade", 0.0);
}
