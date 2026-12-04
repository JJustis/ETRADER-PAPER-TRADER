#pragma once
#include "BrokerInterface.h"
#include "OAuth1.h"
#include <string>
#include <vector>
#include <functional>

// Phase 7: E*TRADE API adapter, sandbox-only for now (see
// EtradeConfig::sandbox — this is intentionally not optional in the
// current build; a hard switch to production is a deliberate Phase 10
// decision, not a config flag flipped in passing).
//
// Unlike PaperBroker/BacktestBroker, EtradeBroker does NOT run a local
// matching loop — E*TRADE's own servers decide when/if an order fills.
// submitLimit()/cancel() place/cancel real (sandbox) orders via REST
// calls; process() polls E*TRADE's order-list endpoint and updates the
// local Account/Position mirror to reflect whatever E*TRADE reports,
// rather than simulating a fill from the pushed `price` argument (that
// argument is accepted only to satisfy BrokerInterface's signature and
// is otherwise unused here).
//
// OAuth1 flow (manual, three steps — there is no embedded browser in
// this app, so step 2 requires the user to visit a URL and paste back
// a verifier code):
//   1. requestToken()   -> gets an unauthorized request token
//   2. authorizeUrl()   -> URL for the user to open & approve in a browser
//   3. exchangeVerifier(code) -> trades the verifier for an access token
// Until step 3 completes, every other method throws std::runtime_error.
struct EtradeConfig {
    std::string consumer_key;
    std::string consumer_secret;
    bool sandbox = true; // no production path wired yet (Phase 10 gate)
};

class EtradeBroker : public BrokerInterface {
public:
    explicit EtradeBroker(EtradeConfig config, double mirror_starting_cash = 10000.0);

    // --- OAuth1 three-legged flow -----------------------------------
    // Returns the URL the user must open in a browser to approve this
    // app's access to their (sandbox) account.
    std::string requestToken();           // step 1
    std::string authorizeUrl() const;     // step 2 (call after requestToken())
    void exchangeVerifier(const std::string& verifier); // step 3
    bool isAuthorized() const { return !access_token_.empty(); }

    // Pulls the sandbox account list and picks the first account as
    // current_ — must be called once after exchangeVerifier() before
    // any trading call.
    void loadAccounts();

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

    // Polls E*TRADE's order-list endpoint for `symbol` and updates the
    // local mirror; `price` is unused (kept for interface parity).
    bool process(const std::string& symbol, double price) override;

    int panicClose(const std::map<std::string, double>& prices,
                   bool cancel_first = true) override;

    double marketValue(const std::map<std::string, double>& prices) const override;
    double equity(const std::map<std::string, double>& prices) const override;
    double unrealized(const std::string& symbol, double price) const override;
    double totalUnrealized(const std::map<std::string, double>& prices) const override;

    std::vector<Order*> fills() override;
    std::vector<Order*> openOrders() override;

    // Fetches a live (sandbox) quote for diagnostics/UI — not part of
    // BrokerInterface since quotes are MarketData's job elsewhere in
    // the app; exposed here only because it reuses this class's OAuth
    // plumbing and is useful for confirming sandbox connectivity.
    double fetchSandboxQuote(const std::string& symbol);

    // Swappable for tests — defaults to a real libcurl HTTP call.
    // Returns the response body; throws std::runtime_error on a
    // non-2xx HTTP status or transport failure.
    std::function<std::string(const std::string& method, const std::string& url,
                              const std::string& auth_header, const std::string& body)>
        http_request;

private:
    EtradeConfig config_;
    std::string base_url_;       // sandbox vs production host
    std::string request_token_, request_token_secret_;
    std::string access_token_, access_token_secret_;
    std::string etrade_account_id_key_; // E*TRADE's opaque per-account key, needed on every order call

    std::map<std::string, Account> accounts_;
    std::string current_;
    int order_seq_ = 0;

    std::string nextOrderId();
    std::string authedRequest(const std::string& method, const std::string& url,
                              const std::map<std::string, std::string>& params,
                              const std::string& body = "");
};
