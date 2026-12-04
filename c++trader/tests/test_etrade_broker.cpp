#include "test_framework.h"
#include "../src/brokers/EtradeBroker.h"
#include <nlohmann/json.hpp>

using json = nlohmann::json;

namespace {
// Fakes E*TRADE's three-legged OAuth + trading endpoints by matching
// on URL substring, so EtradeBroker's logic is exercised without any
// network access — this is the only way to test it before real
// sandbox keys exist (see Phase 7 chat discussion: full adapter
// written now, untested against a live server, but unit-testable
// against a scripted fake transport).
EtradeBroker makeBroker(std::function<std::string(const std::string&, const std::string&,
                                                   const std::string&, const std::string&)> fake) {
    EtradeConfig cfg;
    cfg.consumer_key = "ckey";
    cfg.consumer_secret = "csecret";
    cfg.sandbox = true;
    EtradeBroker b(cfg, 0.0);
    b.http_request = fake;
    return b;
}
} // namespace

TEST(request_token_parses_oauth_token_from_querystring_body) {
    auto b = makeBroker([](const std::string&, const std::string&,
                           const std::string&, const std::string&) {
        return std::string("oauth_token=REQ123&oauth_token_secret=SECR&oauth_callback_confirmed=true");
    });
    std::string url = b.requestToken();
    ASSERT_TRUE(url.find("token=REQ123") != std::string::npos);
}

TEST(authorize_url_throws_before_request_token_called) {
    auto b = makeBroker([](const std::string&, const std::string&,
                           const std::string&, const std::string&) { return std::string(); });
    ASSERT_THROWS(b.authorizeUrl());
}

TEST(exchange_verifier_sets_authorized_state) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string&,
                                const std::string&, const std::string&) {
        ++call;
        if (call == 1) return std::string("oauth_token=REQ&oauth_token_secret=REQS");
        return std::string("oauth_token=ACC123&oauth_token_secret=ACCS");
    });
    ASSERT_FALSE(b.isAuthorized());
    b.requestToken();
    b.exchangeVerifier("999999");
    ASSERT_TRUE(b.isAuthorized());
}

TEST(load_accounts_seeds_mirror_from_sandbox_account_list) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string& url,
                                const std::string&, const std::string&) {
        ++call;
        if (call == 1) return std::string("oauth_token=REQ&oauth_token_secret=REQS");
        if (call == 2) return std::string("oauth_token=ACC&oauth_token_secret=ACCS");
        if (url.find("accounts/list") != std::string::npos) {
            json j = {{"AccountListResponse", {{"Accounts", {{"Account", json::array({
                {{"accountId", "12345678"}, {"accountIdKey", "abcKey"}}
            })}}}}}};
            return j.dump();
        }
        // balance call
        json j = {{"BalanceResponse", {{"Computed", {{"cashAvailableForInvestment", 25000.0}}}}}};
        return j.dump();
    });
    b.requestToken();
    b.exchangeVerifier("999999");
    b.loadAccounts();
    ASSERT_EQ(b.current(), std::string("12345678"));
    ASSERT_NEAR(b.acct().cash, 25000.0, 0.001);
}

TEST(submit_limit_throws_when_not_authorized) {
    auto b = makeBroker([](const std::string&, const std::string&,
                           const std::string&, const std::string&) { return std::string("{}"); });
    ASSERT_THROWS(b.submitLimit("AAPL", "BUY", 10, 100.0));
}

TEST(submit_bracket_places_parent_then_reports_unsupported) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string& url,
                                const std::string&, const std::string&) {
        ++call;
        if (call == 1) return std::string("oauth_token=REQ&oauth_token_secret=REQS");
        if (call == 2) return std::string("oauth_token=ACC&oauth_token_secret=ACCS");
        if (url.find("preview") != std::string::npos) {
            json j = {{"PreviewOrderResponse", {{"PreviewIds", json::array({{{"previewId", 111}}})}}}};
            return j.dump();
        }
        if (url.find("place") != std::string::npos) {
            json j = {{"PlaceOrderResponse", {{"OrderIds", json::array({{{"orderId", 222}}})}}}};
            return j.dump();
        }
        return std::string("{}");
    });
    b.requestToken();
    b.exchangeVerifier("999999");
    ASSERT_THROWS(b.submitBracket("AAPL", 10, 100.0, 110.0));
    // parent leg should still have been recorded despite the thrown error
    ASSERT_EQ(b.acct().orders.size(), 1u);
}

TEST(process_updates_local_mirror_on_executed_status) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string& url,
                                const std::string&, const std::string& body) {
        ++call;
        if (call == 1) return std::string("oauth_token=REQ&oauth_token_secret=REQS");
        if (call == 2) return std::string("oauth_token=ACC&oauth_token_secret=ACCS");
        if (url.find("preview") != std::string::npos) {
            json j = {{"PreviewOrderResponse", {{"PreviewIds", json::array({{{"previewId", 111}}})}}}};
            return j.dump();
        }
        if (url.find("place") != std::string::npos) {
            json j = {{"PlaceOrderResponse", {{"OrderIds", json::array({{{"orderId", 222}}})}}}};
            return j.dump();
        }
        if (url.find("orders.json") != std::string::npos) {
            json j = {{"OrdersResponse", {{"Order", json::array({
                {{"orderId", 222}, {"OrderDetail", json::array({
                    {{"status", "EXECUTED"}, {"Instrument", json::array({
                        {{"averageExecutionPrice", 101.5}, {"filledQuantity", 10}}
                    })}}
                })}}
            })}}}};
            return j.dump();
        }
        return std::string("{}");
    });
    b.requestToken();
    b.exchangeVerifier("999999");
    b.submitLimit("AAPL", "BUY", 10, 100.0);
    bool changed = b.process("AAPL", 0.0);
    ASSERT_TRUE(changed);
    ASSERT_EQ(b.position("AAPL").shares, 10);
    ASSERT_NEAR(b.position("AAPL").avg_price, 101.5, 0.001);
    ASSERT_EQ(b.fills().size(), 1u);
}

TEST(process_ignores_orders_this_mirror_never_placed) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string& url,
                                const std::string&, const std::string&) {
        ++call;
        if (call == 1) return std::string("oauth_token=REQ&oauth_token_secret=REQS");
        if (call == 2) return std::string("oauth_token=ACC&oauth_token_secret=ACCS");
        json j = {{"OrdersResponse", {{"Order", json::array({
            {{"orderId", 999}, {"OrderDetail", json::array({
                {{"status", "EXECUTED"}, {"Instrument", json::array({
                    {{"averageExecutionPrice", 50.0}, {"filledQuantity", 5}}
                })}}
            })}}
        })}}}};
        return j.dump();
    });
    b.requestToken();
    b.exchangeVerifier("999999");
    bool changed = b.process("AAPL", 0.0);
    ASSERT_FALSE(changed); // no local order with id "999" -> nothing to update
}
