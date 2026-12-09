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

TEST(load_account_seeds_existing_positions_from_alpaca) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string& url,
                                const std::string&, const std::string&, const std::string&) {
        ++call;
        if (url.find("/account") != std::string::npos) {
            return json({{"account_number", "PA1"}, {"cash", "6000.0"}}).dump();
        }
        if (url.find("/positions") != std::string::npos) {
            json arr = json::array({
                {{"symbol", "AAPL"}, {"qty", "15"}, {"avg_entry_price", "182.30"}}
            });
            return arr.dump();
        }
        return json::array().dump(); // /orders?status=open
    });
    b->loadAccount();
    ASSERT_EQ(b->position("AAPL").shares, 15);
    ASSERT_NEAR(b->position("AAPL").avg_price, 182.30, 0.001);
}

TEST(load_account_seeds_existing_open_orders_from_alpaca) {
    auto b = makeBroker([](const std::string&, const std::string& url,
                           const std::string&, const std::string&, const std::string&) {
        if (url.find("/account") != std::string::npos) {
            return json({{"account_number", "PA1"}, {"cash", "8000.0"}}).dump();
        }
        if (url.find("/positions") != std::string::npos) {
            return json::array().dump();
        }
        json arr = json::array({
            {{"id", "existing-order-1"}, {"symbol", "MSFT"}, {"side", "buy"},
             {"qty", "10"}, {"limit_price", "300.00"}}
        });
        return arr.dump();
    });
    b->loadAccount();
    auto open = b->openOrders();
    ASSERT_EQ(open.size(), 1u);
    ASSERT_EQ(open[0]->symbol, std::string("MSFT"));
    ASSERT_EQ(open[0]->id, std::string("existing-order-1"));
    ASSERT_TRUE(open[0]->note.rfind("autobot", 0) == 0); // standingAutobotOrder() must recognize it
}

TEST(load_account_tolerates_positions_or_orders_fetch_failure) {
    auto b = makeBroker([](const std::string&, const std::string& url,
                           const std::string&, const std::string&, const std::string&) {
        if (url.find("/account") != std::string::npos) {
            return json({{"account_number", "PA1"}, {"cash", "5000.0"}}).dump();
        }
        throw std::runtime_error("simulated network failure");
    });
    b->loadAccount(); // must not throw despite positions/orders fetch failing
    ASSERT_TRUE(b->isReady());
    ASSERT_NEAR(b->acct().cash, 5000.0, 0.001);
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

TEST(submit_market_sell_places_order_with_no_limit_price) {
    std::string capturedBody;
    auto b = makeBroker([&capturedBody](const std::string& method, const std::string& url,
                                        const std::string&, const std::string&,
                                        const std::string& body) {
        if (url.find("/account") != std::string::npos && method == "GET") {
            return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        }
        if (url.find("/positions/AAPL") != std::string::npos) {
            // submitMarket()'s fetchRealHeldShares() check -- must report
            // the 10 shares this test is about to sell.
            return json({{"symbol", "AAPL"}, {"qty", "10"}}).dump();
        }
        if (url.find("/positions") != std::string::npos) {
            return json::array().dump(); // loadAccount()'s positions fetch -- none yet
        }
        if (url.find("/orders") != std::string::npos && method == "GET") {
            return json::array().dump(); // loadAccount()'s open-orders fetch
        }
        capturedBody = body;
        return json({{"id", "market-order-1"}, {"status", "new"}}).dump();
    });
    b->loadAccount();
    Order& o = b->submitMarketSell("AAPL", 10, "manual sell now");
    ASSERT_NEAR(o.limit_price, 0.0, 0.001);
    waitForAsync();
    ASSERT_EQ(o.id, std::string("market-order-1"));
    ASSERT_EQ(o.status, std::string("OPEN"));
    json sentBody = json::parse(capturedBody);
    ASSERT_EQ(sentBody.value("type", ""), std::string("market"));
    ASSERT_FALSE(sentBody.contains("limit_price"));
}

TEST(submit_market_sell_throws_when_account_not_loaded) {
    auto b = makeBroker([](const std::string&, const std::string&,
                           const std::string&, const std::string&, const std::string&) {
        return std::string("{}");
    });
    ASSERT_THROWS(b->submitMarketSell("AAPL", 10));
}

TEST(submit_market_buy_places_order_with_no_limit_price) {
    int call = 0;
    auto b = makeBroker([&call](const std::string&, const std::string&,
                                const std::string&, const std::string&, const std::string&) {
        ++call;
        if (call == 1) return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        return json({{"id", "market-buy-1"}, {"status", "new"}}).dump();
    });
    b->loadAccount();
    Order& o = b->submitMarket("AAPL", "BUY", 5, "instant buy on dip");
    ASSERT_NEAR(o.limit_price, 0.0, 0.001);
    waitForAsync();
    ASSERT_EQ(o.id, std::string("market-buy-1"));
    ASSERT_EQ(o.status, std::string("OPEN"));
    ASSERT_EQ(o.side, std::string("BUY"));
}

TEST(submit_market_rejects_invalid_side) {
    auto b = makeBroker([](const std::string&, const std::string&,
                           const std::string&, const std::string&, const std::string&) {
        return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
    });
    b->loadAccount();
    ASSERT_THROWS(b->submitMarket("AAPL", "HOLD", 5));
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
    auto b = makeBroker([](const std::string& method, const std::string& url,
                           const std::string&, const std::string&, const std::string&) {
        if (url.find("/account") != std::string::npos) {
            return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        }
        if (url.find("/positions") != std::string::npos) return json::array().dump();
        if (url.find("status=open") != std::string::npos) return json::array().dump();
        if (method == "POST" && url.find("/orders") != std::string::npos) {
            return json({{"id", "ord1"}, {"status", "new"}}).dump();
        }
        // process() GET /orders?symbols=...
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
    auto b = makeBroker([](const std::string&, const std::string& url,
                           const std::string&, const std::string&, const std::string&) {
        if (url.find("/account") != std::string::npos) {
            return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        }
        if (url.find("/positions") != std::string::npos) return json::array().dump();
        if (url.find("status=open") != std::string::npos) return json::array().dump();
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
    auto b = makeBroker([](const std::string& method, const std::string& url,
                           const std::string&, const std::string&, const std::string&) {
        if (url.find("/account") != std::string::npos) {
            return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        }
        if (url.find("/positions") != std::string::npos) return json::array().dump();
        if (url.find("status=open") != std::string::npos) return json::array().dump();
        if (method == "POST" && url.find("/orders") != std::string::npos) {
            return json({{"id", "ord1"}, {"status", "new"}}).dump();
        }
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

TEST(fetch_market_quote_parses_bid_and_ask) {
    auto b = makeBroker([](const std::string&, const std::string& url,
                           const std::string&, const std::string&, const std::string&) {
        if (url.find("/account") != std::string::npos) {
            return json({{"account_number", "PA1"}, {"cash", "10000"}}).dump();
        }
        if (url.find("/trades/latest") != std::string::npos) {
            return json({{"trade", {{"p", 64.53}}}}).dump();
        }
        if (url.find("/quotes/latest") != std::string::npos) {
            return json({{"quote", {{"bp", 64.50}, {"bs", 100},
                                      {"ap", 64.55}, {"as", 200}}}}).dump();
        }
        return json::array().dump();
    });
    b->loadAccount();
    Quote q = b->fetchMarketQuote("RBLX");
    ASSERT_NEAR(q.price, 64.53, 0.001);
    ASSERT_NEAR(q.bid, 64.50, 0.001);
    ASSERT_NEAR(q.ask, 64.55, 0.001);
    ASSERT_TRUE(q.has_bid_ask);
}
