#pragma once
#include "BrokerInterface.h"
#include <string>
#include <vector>
#include <functional>
#include <mutex>
#include <thread>

// Alpaca Trading API adapter. Much simpler auth than E*TRADE
// (EtradeBroker.h) — two static headers (APCA-API-KEY-ID /
// APCA-API-SECRET-KEY), no OAuth dance, no request/access token
// exchange. Works against either paper-api.alpaca.markets (paper,
// fake money, same API shape) or api.alpaca.markets (live, real
// money) depending on AlpacaConfig::paper — the base URL is the ONLY
// thing that differs between paper and live for this API, unlike
// E*TRADE's hard sandbox/production split.
//
// Like EtradeBroker, this does NOT run a local matching loop — Alpaca
// decides fills. submitLimit()/cancel() place/cancel real orders;
// process() polls Alpaca's order-list endpoint and updates the local
// Account/Position mirror to reflect whatever Alpaca reports. The
// `price` argument to process() is accepted only for BrokerInterface
// signature parity and is otherwise unused.
//
// submitLimit()/cancel() are asynchronous internally: the network
// call is dispatched to a detached background thread so callers
// (AutoTraderBot, UiApp) never block the calling thread on an Alpaca
// round-trip. submitLimit() returns immediately with a placeholder
// Order (status "SUBMITTING") inserted synchronously (fast, no
// network) — once the background request completes, the SAME Order
// object is updated in place (its real Alpaca id, and status OPEN or
// REJECTED) under mu_, rather than via a vector insert/erase that
// could invalidate references other threads might be holding.
// Callers that need the final id/status should re-look the order up
// by matching symbol+side+note shortly after, same as how
// AutoTraderBot already re-finds "the standing autobot order" each
// tick rather than holding onto the Order& submitLimit() returned.
struct AlpacaConfig {
    std::string api_key;
    std::string api_secret;
    bool paper = true; // true -> paper-api.alpaca.markets, false -> api.alpaca.markets (real money)
};

class AlpacaBroker : public BrokerInterface {
public:
    explicit AlpacaBroker(AlpacaConfig config, double mirror_starting_cash = 10000.0);

    // Pulls the account's real cash/equity AND seeds the local mirror
    // with every currently-open position and open order already on
    // Alpaca's books (from this or any previous session/run) — call
    // once after construction before any trading call. Without this,
    // the mirror's cash reflects Alpaca's full real history (every
    // fill ever recorded against this paper account) while positions/
    // orders would start blank, producing a permanent, confusing
    // mismatch between "cash spent" and "what's actually held."
    void loadAccount();
    bool isReady() const { return account_loaded_; }

    // Separated out of loadAccount() so it can run on a background
    // thread -- a full FIFO replay of Alpaca's fill history (to give
    // every restored trade a correct real pnl, not the "+0.00"
    // placeholder a lazier version of this left behind) means
    // paginating through hundreds-to-thousands of fills, which made
    // the whole app visibly hang for 10-20+ seconds on startup when it
    // ran synchronously inside loadAccount() before the window even
    // appeared. Safe to call once loadAccount() has returned (needs
    // account_loaded_/current_ set); merges its results into the same
    // Account loadAccount() already set up.
    void loadHistoricalFillsInBackground();

    // --- BrokerInterface --------------------------------------------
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

    // Polls Alpaca's order-list endpoint for `symbol` and updates the
    // local mirror; `price` is unused (kept for interface parity).
    // Convenience wrapper around fetchOrdersJson()+applyOrderUpdates()
    // below for callers that don't need to split network from
    // mutation across threads (tests, BacktestEngine-style synchronous
    // use).
    bool process(const std::string& symbol, double price) override;

    // Network-only half of process() -- makes the HTTP GET and
    // returns the raw response body (or "" on failure), with no
    // mutation of this object's state. Safe to call from a background
    // thread.
    std::string fetchOrdersJson(const std::string& symbol);

    // Mutation-only half of process() -- parses a response body
    // already fetched via fetchOrdersJson() and applies any status
    // changes to the local Account/Position/orders mirror. Must be
    // called on whichever thread owns this AlpacaBroker instance's
    // state (the main/UI thread in UiApp's usage).
    bool applyOrderUpdates(const std::string& symbol, const std::string& ordersJsonBody);

    // Reconciles the local Position mirror against Alpaca's real
    // /positions endpoint. Position tracking is otherwise built up
    // purely from locally-known order fills (applyOrderUpdates()) with
    // no ongoing resync, so any missed/partial fill during a
    // cancel-race (confirmed live: a SHOP sell landed as
    // partially_filled right as our own code was cancelling/replacing
    // it) permanently drifts the local share count away from reality
    // until the next full app restart (loadAccount() is the only other
    // place positions get set). That drift is also how a profit-lock
    // check can silently never fire on a real, profitable position --
    // if the local mirror thinks shares == 0, evaluate()'s
    // `pos.shares > 0` branch (where profit-lock/panic/TP all live)
    // never even runs. Same network/mutation split as
    // fetchOrdersJson()/applyOrderUpdates() for the same off-main-
    // thread reason.
    std::string fetchPositionsJson();
    bool applyPositionUpdates(const std::string& positionsJsonBody);

    // Same problem as positions above, but for cash/realized_pnl:
    // these were only ever updated incrementally, inside
    // applyOrderUpdates(), for fills on orders THIS local mirror
    // already knew about (`if (!local) continue;` skips anything
    // else). Any fill that happened while the app was killed/
    // restarted -- which happens often during active development --
    // is real on Alpaca's side but invisible to that incremental path,
    // so local cash/realized_pnl silently drift further from Alpaca's
    // truth with every restart (confirmed live: local mirror showed
    // $99,778.85 account value / $16,791.34 realized P&L while
    // Alpaca's own /account reported $92,604.09 equity). Re-fetching
    // and overwriting cash/equity directly from Alpaca on every poll
    // makes this drift structurally impossible instead of chasing each
    // new incremental-accounting edge case.
    std::string fetchAccountJson();
    bool applyAccountUpdate(const std::string& accountJsonBody);

    int panicClose(const std::map<std::string, double>& prices,
                   bool cancel_first = true) override;

    double marketValue(const std::map<std::string, double>& prices) const override;
    double equity(const std::map<std::string, double>& prices) const override;
    double unrealized(const std::string& symbol, double price) const override;
    double totalUnrealized(const std::map<std::string, double>& prices) const override;

    std::vector<Order*> fills() override;
    std::vector<Order*> openOrders() override;

    // Diagnostics/UI helper, not part of BrokerInterface — fetches a
    // live quote for connectivity confirmation, same role as
    // EtradeBroker::fetchSandboxQuote.
    double fetchQuote(const std::string& symbol);

    // Fetches the last trade plus the current best bid/ask from Alpaca's
    // market-data feed. A last trade is useful for display, but a limit
    // BUY can only fill against the ask and a limit SELL can only fill
    // against the bid.
    Quote fetchMarketQuote(const std::string& symbol);

    // Places a true market order (no limit price, fills at whatever
    // the current market price is) for either side. Originally
    // SELL-only (the UI's manual "Sell now" action, which needs to
    // execute regardless of a valid last_prices_/quote being
    // available locally -- BrokerInterface's submitLimit() always
    // requires a limit_price > 0, so it can't express "just get me
    // out now"); generalized to both sides for AutoTraderBot's
    // instant-fill trigger (converts a resting BUY limit to a market
    // order the moment live price drops to/below it, instead of
    // waiting for Alpaca's own book to match the resting limit). Not
    // part of BrokerInterface since that abstraction is limit-order-
    // only by design; this is deliberately Alpaca-specific, called
    // directly by code that already dynamic_casts to AlpacaBroker for
    // other reasons. Async internally, same placeholder-then-update
    // pattern as submitLimit().
    Order& submitMarket(const std::string& symbol, const std::string& side,
                       int shares, const std::string& note = "");
    // Kept as a thin wrapper -- existing callers (UiApp's manual
    // "Sell now") don't need to change.
    Order& submitMarketSell(const std::string& symbol, int shares, const std::string& note = "") {
        return submitMarket(symbol, "SELL", shares, note);
    }

    bool isPaper() const { return config_.paper; }

    // Swappable for tests — defaults to a real libcurl HTTP call.
    // Returns the response body; throws std::runtime_error on a
    // non-2xx HTTP status or transport failure.
    std::function<std::string(const std::string& method, const std::string& url,
                              const std::string& api_key, const std::string& api_secret,
                              const std::string& body)>
        http_request;

private:
    AlpacaConfig config_;
    std::string trading_base_url_;  // paper-api.alpaca.markets/v2 or api.alpaca.markets/v2
    std::string data_base_url_;     // market-data endpoint is the same host for both paper/live
    bool account_loaded_ = false;

    std::map<std::string, Account> accounts_;
    std::string current_;

    // Session-relative Realized P/L: set once by loadAccount()'s single
    // consistent synchronous snapshot (before any background polling/
    // reconciliation starts), then subtracted from the all-time figure
    // so the UI shows "gain since this session started" instead of
    // "gain since starting_cash was first recorded" (which could be
    // weeks of history, not what a user glancing at the number right
    // now wants to know).
    double session_baseline_realized_pnl_ = 0.0;

    // Guards accounts_/current_ against concurrent access: the main
    // thread calls acct()/position()/etc. for display and new order
    // placement, while background threads (spawned by submitLimit(),
    // cancel()) write back real order ids/statuses once Alpaca
    // responds. Every public method takes this lock.
    mutable std::mutex mu_;

    // A timer-based debounce (checking "did we just sell this symbol
    // N seconds ago") was tried here first and wasn't a hard guarantee
    // -- confirmed live: DIS was oversold again 21 seconds after its
    // first sell, past the original 10s window, because the position-
    // reconciliation poll still hadn't caught up. Replaced with
    // fetchRealHeldShares(), which asks Alpaca directly instead of
    // trusting any local timer or mirror.
    //
    // BUY side still uses a timer debounce below -- confirmed live:
    // IBM bought 35 shares
    // twice 12 seconds apart (70 total) moments after an app restart,
    // then immediately sold all 70 as a single profit-lock/panic exit.
    // A filled BUY frees up cash and opens/grows a position just as
    // asynchronously as a SELL frees up shares, and every caller's own
    // "do I already have a standing buy order" check has the exact
    // same blind spot once that order flips from OPEN/SUBMITTING to
    // FILLED before the local mirror's cash/position fields catch up.
    std::map<std::string, double> last_buy_ts_;
    static constexpr double kBuyDebounceSec = 10.0;

    std::string authedRequest(const std::string& method, const std::string& url,
                              const std::string& body = "");

    // Queries Alpaca's real per-symbol position directly (one
    // synchronous HTTP call) rather than trusting the local mirror,
    // which can lag a real fill by a full background-poll cycle (5s)
    // or more if that cycle is itself running slow/backed up (many
    // open tickers queue many sequential per-symbol order-status
    // requests on the same background thread). A timer-based debounce
    // alone wasn't a hard guarantee -- confirmed live: DIS was
    // oversold again 21 seconds after its first sell, well past the
    // original 10s debounce window, because the position poll still
    // hadn't caught up by then. Returns 0 (not an error) if the symbol
    // has no position or the position endpoint 404s. Called from
    // submitLimit()/submitMarket() for every SELL, so it adds one
    // extra network round-trip (~100-300ms) to every sell order --
    // worth it since getting this wrong opens a real, unmanaged short.
    int fetchRealHeldShares(const std::string& symbol);

    // Fire-and-forget: POSTs the order and, on success, updates the
    // existing placeholder Order (matched by its temporary id) in
    // place with the real Alpaca id and OPEN status; on failure marks
    // it REJECTED. Runs entirely on a detached background thread.
    void placeOrderInBackground(std::string placeholderId, std::string symbol,
                                std::string side, int shares, double limit_price);
    void cancelInBackground(std::string order_id);
};
