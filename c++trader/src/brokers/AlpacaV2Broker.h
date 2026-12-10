#pragma once
#include "BrokerInterface.h"
#include "AlpacaBroker.h" // reuses AlpacaConfig
#include <string>
#include <vector>
#include <set>
#include <functional>
#include <mutex>
#include <thread>

// Alpaca paper/live adapter #2 -- built directly from PaperBroker as a
// template, NOT from AlpacaBroker. AlpacaBroker spent an entire
// session accumulating real, confirmed bugs (phantom P&L, a
// starting_cash baseline that reset every restart, a session-relative-
// realized-pnl baseline captured at an inconsistent moment, even two
// real crashes) because it tried to be "smart" and re-derive cash/
// equity/realized_pnl from Alpaca's own /account endpoint on every
// poll. This class deliberately does NOT do that: cash/positions/
// realized_pnl live ONLY in the local Account mirror and are updated
// ONLY via this class's own order-fill bookkeeping, using the exact
// same formulas PaperBroker has always used (which has never had any
// of these bugs). Alpaca is consulted only to decide WHETHER and AT
// WHAT PRICE a real order filled -- never to recompute aggregate
// account totals.
class AlpacaV2Broker : public BrokerInterface {
public:
    explicit AlpacaV2Broker(AlpacaConfig config, double mirror_starting_cash = 10000.0);

    // Synchronous, called once after construction. Seeds the local
    // mirror's starting cash (persisted baseline, same pattern as
    // AlpacaBroker, but a SEPARATE file so the two brokers never
    // collide), positions, and open orders from Alpaca's real books --
    // without this a restart would start with blank positions/orders
    // while cash reflected every fill ever recorded against the
    // account, a permanent, confusing mismatch (same reasoning as
    // AlpacaBroker::loadAccount()). After this call, cash/realized_pnl/
    // position avg_price are this class's own bookkeeping from here on
    // -- Alpaca's /account is never read again.
    void loadAccount();
    bool isReady() const { return account_loaded_; }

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

    // Polls Alpaca's order-list endpoint for `symbol` (or a comma-
    // separated list) and applies PaperBroker-style bookkeeping for any
    // newly-FILLED order. `price` is unused (kept for interface
    // parity -- Alpaca, not local code, decides fills).
    bool process(const std::string& symbol, double price) override;

    // Network-only half of process() -- safe to call from a
    // background thread.
    std::string fetchOrdersJson(const std::string& symbol);

    // Mutation-only half of process() -- must be called on whichever
    // thread owns this object's state (the main/UI thread in UiApp's
    // usage, same discipline as AlpacaBroker).
    bool applyOrderUpdates(const std::string& symbol, const std::string& ordersJsonBody);

    // Reconciles the local Position mirror against Alpaca's real
    // /positions endpoint, same role/reasoning as AlpacaBroker's
    // version (catches a missed/partial fill during a cancel-race).
    std::string fetchPositionsJson();
    bool applyPositionUpdates(const std::string& positionsJsonBody);

    int panicClose(const std::map<std::string, double>& prices,
                   bool cancel_first = true) override;

    double marketValue(const std::map<std::string, double>& prices) const override;
    double equity(const std::map<std::string, double>& prices) const override;
    double unrealized(const std::string& symbol, double price) const override;
    double totalUnrealized(const std::map<std::string, double>& prices) const override;

    std::vector<Order*> fills() override;
    std::vector<Order*> openOrders() override;

    // Diagnostics/UI helper -- mirrors AlpacaBroker::fetchQuote.
    double fetchQuote(const std::string& symbol);
    Quote fetchMarketQuote(const std::string& symbol);

    // Real market order -- mirrors AlpacaBroker::submitMarket/
    // submitMarketSell, same async placeholder-then-update pattern.
    Order& submitMarket(const std::string& symbol, const std::string& side,
                       int shares, const std::string& note = "");
    Order& submitMarketSell(const std::string& symbol, int shares, const std::string& note = "") {
        return submitMarket(symbol, "SELL", shares, note);
    }

    bool isPaper() const { return config_.paper; }

    std::function<std::string(const std::string& method, const std::string& url,
                              const std::string& api_key, const std::string& api_secret,
                              const std::string& body)>
        http_request;

private:
    AlpacaConfig config_;
    std::string trading_base_url_;
    std::string data_base_url_;
    bool account_loaded_ = false;

    std::map<std::string, Account> accounts_;
    std::string current_;
    int order_seq_ = 0;

    mutable std::mutex mu_;

    std::map<std::string, double> last_buy_ts_;
    static constexpr double kBuyDebounceSec = 10.0;

    // Set permanently (never time-limited, never cleared) the first
    // time applyOrderUpdates() confirms ANY real fill for a symbol.
    // applyPositionUpdates()'s reconciliation passes treat this as "this
    // mirror's own fill-driven bookkeeping is authoritative for this
    // symbol" and will never again overwrite/zero its shares or avg_price
    // from a remote /positions snapshot, no matter how long Alpaca's own
    // eventual-consistency lag runs. Two earlier time-window attempts
    // (a 20s grace period here, then a recency check on last-fill-time)
    // both kept recurring the same bug in different forms -- Alpaca's
    // lag is unpredictable, not bounded by any fixed window, so any
    // timer eventually loses the race. See applyPositionUpdates()'s
    // comment for the full story.
    std::set<std::string> symbols_with_local_fill_history_;

    // Idempotency guard -- see applyOrderUpdates()'s comment. A real
    // Alpaca order id, once its FILLED transition has been applied to
    // position/cash bookkeeping, goes in here permanently and can never
    // be applied again, independent of whatever local->status says.
    std::set<std::string> applied_fill_order_ids_;

    // Last known non-zero avg_price for each symbol, kept around for a
    // short window AFTER a position goes flat (pos.shares hits 0) --
    // covers a real race where a forced-exit market sell and the
    // standing limit sell it was meant to replace both end up filling
    // for real (cancel() is fire-and-forget and doesn't confirm Alpaca
    // actually cancelled the original before the replacement is
    // submitted). Whichever of the two fills gets processed SECOND
    // finds pos.shares already zeroed by the first and would otherwise
    // report pnl as 0.0 for a sale that demonstrably moved real money
    // (confirmed live: cash/account value increased but the UI's
    // realized P&L/per-trade pnl never reflected it). Falling back to
    // this instead of 0.0 for a brief window after going flat means a
    // real trade's pnl is still computed against the real cost basis
    // it actually had, rather than silently discarded. CRITICAL: must be
    // cleared the instant a NEW BUY re-opens the position (see
    // applyOrderUpdates()'s BUY branch) -- confirmed live this stale
    // fallback otherwise leaked into a much later, completely unrelated
    // SELL on the same symbol once it was re-bought, fabricating a huge
    // phantom "profit" from an old closing price that had nothing to do
    // with the new trade (JLHL/OLLI/CHWY all showed this exact pattern).
    std::map<std::string, double> last_known_avg_price_;
    std::map<std::string, double> went_flat_ts_;
    static constexpr double kFlatFallbackGraceSec = 30.0;

    std::string authedRequest(const std::string& method, const std::string& url,
                              const std::string& body = "");
    std::string nextPlaceholderId();

    // Authoritative real-shares check, queried directly against
    // Alpaca's /positions/<symbol> -- used only from the background
    // thread in placeOrderInBackground() right before a SELL actually
    // posts, never synchronously from the calling thread (see that
    // function's comment for why trusting the local mirror alone at
    // submission time let a real short through once).
    int fetchRealHeldShares(const std::string& symbol);

    void placeOrderInBackground(std::string placeholderId, std::string symbol,
                                std::string side, int shares, double limit_price,
                                bool allow_short);
};
