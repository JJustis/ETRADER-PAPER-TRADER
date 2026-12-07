#include "test_framework.h"
#include "../src/brokers/AlpacaBroker.h"
#include <nlohmann/json.hpp>
#include <memory>
#include <chrono>
#include <thread>

using json = nlohmann::json;

namespace {
// Fakes Alpaca's REST responses by matching on URL substring, same
// approach as test_etrade_broker.cpp -- no network access, no real
// API keys needed to exercise the adapter's logic. Returns a
// unique_ptr since AlpacaBroker holds a std::mutex (needed for the
// async submitLimit()/cancel() background threads) and is therefore
// non-movable/non-copyable.
std::unique_ptr<AlpacaBroker> makeBroker(
    std::function<std::string(const std::string&, const std::string&,
                              const std::string&, const std::string&,
                              const std::string&)> fake) {
    AlpacaConfig cfg;
    cfg.api_key = "PKFAKE";
    cfg.api_secret = "fakesecret";
    cfg.paper = true;
    auto b = std::make_unique<AlpacaBroker>(cfg, 0.0);
    b->http_request = fake;
    return b;
}

// submitLimit()/cancel() now dispatch to a detached background
// thread -- tests that check the post-placement/post-cancel result
// need a brief wait for that thread to apply its update under the
// broker's mutex before asserting on it.
void waitForAsync() { std::this_thread::sleep_for(std::chrono::milliseconds(50)); }
} // namespace

TEST(paper_config_uses_paper_host) {
    AlpacaConfig cfg;
    cfg.api_key = "k"; cfg.api_secret = "s"; cfg.paper = true;
    AlpacaBroker b(cfg, 0.0);
    ASSERT_TRUE(b.isPaper());
}

TEST(live_config_uses_live_host) {
    AlpacaConfig cfg;
    cfg.api_key = "k"; cfg.api_secret = "s"; cfg.paper = false;
    AlpacaBroker b(cfg, 0.0);
    ASSERT_FALSE(b.isPaper());
}

TEST(load_account_seeds_mirror_from_account_response) {
    auto b = makeBroker([](const std::string&, const std::string&,
                           const std::string&, const std::string&, const std::string&) {
        json j = {{"account_number", "PA123"}, {"cash", "15000.50"}};
        return j.dump();
    });
    ASSERT_FALSE(b->isReady());
    b->loadAccount();
    ASSERT_TRUE(b->isReady());
    ASSERT_EQ(b->current(), std::string("PA123"));
    ASSERT_NEAR(b->acct().cash, 15000.50, 0.001);
}

TEST(submit_limit_throws_when_account_not_loaded) {
    auto b = makeBroker([](const std::string&, const std::string&,
                           const std::string&, const std::string&, const std::string&) {
        return std::string("{}");
    });
    ASSERT_THROWS(b->submitLimit("AAPL", "BUY", 10, 100.0));
}

TEST(submit_limit_records_order_with_alpaca_id) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string&,
                                const std::string&, const std::string&, const std::string&) {
        ++call;
        if (call == 1) return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        return json({{"id", "alpaca-order-1"}, {"status", "new"}}).dump();
    });
    b->loadAccount();
    Order& o = b->submitLimit("AAPL", "BUY", 10, 100.0);
    ASSERT_EQ(o.status, std::string("SUBMITTING")); // placeholder, before the background thread responds
    waitForAsync();
    ASSERT_EQ(o.id, std::string("alpaca-order-1")); // same Order object, updated in place
    ASSERT_EQ(o.status, std::string("OPEN"));
}

TEST(submit_bracket_places_parent_then_reports_unsupported) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string&,
                                const std::string&, const std::string&, const std::string&) {
        ++call;
        if (call == 1) return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        return json({{"id", "order-xyz"}, {"status", "new"}}).dump();
    });
    b->loadAccount();
    ASSERT_THROWS(b->submitBracket("AAPL", 10, 100.0, 110.0));
    ASSERT_EQ(b->acct().orders.size(), 1u); // parent leg still recorded
    waitForAsync(); // let the parent leg's background placement finish before b is destroyed
}

TEST(process_updates_mirror_on_filled_status) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string& url,
                                const std::string&, const std::string&, const std::string&) {
        ++call;
        if (call == 1) return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        if (call == 2) return json({{"id", "ord1"}, {"status", "new"}}).dump();
        // process() GET /orders
        json arr = json::array({
            {{"id", "ord1"}, {"status", "filled"},
             {"filled_avg_price", "101.50"}, {"filled_qty", "10"}}
        });
        return arr.dump();
    });
    b->loadAccount();
    b->submitLimit("AAPL", "BUY", 10, 100.0);
    waitForAsync(); // placeholder id must be swapped for "ord1" before process() can match it
    bool changed = b->process("AAPL", 0.0);
    ASSERT_TRUE(changed);
    ASSERT_EQ(b->position("AAPL").shares, 10);
    ASSERT_NEAR(b->position("AAPL").avg_price, 101.50, 0.001);
    ASSERT_EQ(b->fills().size(), 1u);
}

TEST(process_ignores_orders_this_mirror_never_placed) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string&,
                                const std::string&, const std::string&, const std::string&) {
        ++call;
        if (call == 1) return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        json arr = json::array({
            {{"id", "not-ours"}, {"status", "filled"},
             {"filled_avg_price", "50.0"}, {"filled_qty", "5"}}
        });
        return arr.dump();
    });
    b->loadAccount();
    bool changed = b->process("AAPL", 0.0);
    ASSERT_FALSE(changed);
}

TEST(cancel_marks_order_cancelled_on_success) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string&,
                                const std::string&, const std::string&, const std::string&) {
        ++call;
        if (call == 1) return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        if (call == 2) return json({{"id", "ord1"}, {"status", "new"}}).dump();
        return std::string(""); // DELETE response body unused
    });
    b->loadAccount();
    b->submitLimit("AAPL", "BUY", 10, 100.0);
    waitForAsync(); // placeholder id must be swapped for "ord1" before cancel("ord1") can match it
    ASSERT_TRUE(b->cancel("ord1"));
    ASSERT_EQ(b->acct().orders[0].status, std::string("CANCELLED"));
    waitForAsync(); // let cancelInBackground's fire-and-forget DELETE finish before the broker is destroyed
}

TEST(fetch_quote_parses_latest_trade_price) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string&,
                                const std::string&, const std::string&, const std::string&) {
        ++call;
        if (call == 1) return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        json j = {{"trade", {{"p", 182.5}}}};
        return j.dump();
    });
    b->loadAccount();
    double px = b->fetchQuote("AAPL");
    ASSERT_NEAR(px, 182.5, 0.001);
}
