#include "test_framework.h"
#include "../src/core/PersistenceStore.h"
#include "../src/market/MarketCache.h"
#include "../src/core/DecisionManager.h"
#include <cstdio>
#include <fstream>
#include <unistd.h>

namespace {
std::string tempPath() {
    return "/tmp/cpptrader_test_state_" + std::to_string(::getpid()) + ".json";
}
} // namespace

TEST(load_on_missing_file_returns_false_without_throwing) {
    PersistenceStore store("/tmp/cpptrader_definitely_does_not_exist_12345.json");
    PaperBroker broker(10000.0);
    MarketData market;
    MarketCache cache;
    DecisionManager decisions(50.0);
    AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);
    bool loaded = store.load(broker, bot);
    ASSERT_FALSE(loaded);
}

TEST(save_then_load_round_trips_manual_overrides) {
    std::string path = tempPath();
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);

        ManualOverride overrides;
        ManualOverride::Entry e;
        e.buy_price = 100.0;
        e.sell_price = 110.0;
        e.dollars = 500.0;
        overrides.set("AAPL", e);
        ManualOverride::Entry e2;
        e2.sell_price = 50.0; // buy_price intentionally unset
        overrides.set("MSFT", e2);

        store.save(broker, bot, {}, &overrides);
    }
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);

        ManualOverride loadedOverrides;
        bool loaded = store.load(broker, bot, nullptr, &loadedOverrides);
        ASSERT_TRUE(loaded);

        ASSERT_TRUE(loadedOverrides.has("AAPL"));
        auto aapl = loadedOverrides.get("AAPL");
        ASSERT_NEAR(*aapl->buy_price, 100.0, 0.001);
        ASSERT_NEAR(*aapl->sell_price, 110.0, 0.001);
        ASSERT_NEAR(aapl->dollars, 500.0, 0.001);

        ASSERT_TRUE(loadedOverrides.has("MSFT"));
        auto msft = loadedOverrides.get("MSFT");
        ASSERT_FALSE(msft->buy_price.has_value());
        ASSERT_TRUE(msft->sell_price.has_value());
    }
    std::remove(path.c_str());
}

TEST(load_without_overrides_pointer_does_not_crash_on_saved_overrides) {
    std::string path = tempPath();
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);
        ManualOverride overrides;
        ManualOverride::Entry e;
        e.buy_price = 10.0;
        overrides.set("AAPL", e);
        store.save(broker, bot, {}, &overrides);
    }
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);
        bool loaded = store.load(broker, bot); // no overrides pointer -- backward compatible call
        ASSERT_TRUE(loaded);
    }
    std::remove(path.c_str());
}

TEST(save_then_load_round_trips_open_symbol_tabs) {
    std::string path = tempPath();
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);
        store.save(broker, bot, {"AAPL", "MSFT", "TSLL"});
    }
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);
        std::vector<std::string> openSymbols;
        bool loaded = store.load(broker, bot, &openSymbols);
        ASSERT_TRUE(loaded);
        ASSERT_EQ(openSymbols.size(), 3u);
        ASSERT_EQ(openSymbols[0], std::string("AAPL"));
        ASSERT_EQ(openSymbols[1], std::string("MSFT"));
        ASSERT_EQ(openSymbols[2], std::string("TSLL"));
    }
    std::remove(path.c_str());
}

TEST(load_without_out_param_does_not_crash_on_saved_open_symbols) {
    std::string path = tempPath();
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);
        store.save(broker, bot, {"AAPL"});
    }
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);
        bool loaded = store.load(broker, bot); // no out_open_symbols -- backward compatible call
        ASSERT_TRUE(loaded);
    }
    std::remove(path.c_str());
}

TEST(save_then_load_round_trips_account_cash_and_positions) {
    std::string path = tempPath();
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);

        broker.submitLimit("AAPL", "BUY", 10, 100.0);
        broker.process("AAPL", 100.0);
        store.save(broker, bot);
    }
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0); // fresh default -- load() should overwrite
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);

        bool loaded = store.load(broker, bot);
        ASSERT_TRUE(loaded);
        ASSERT_NEAR(broker.acct().cash, 10000.0 - 1000.0, 0.001);
        ASSERT_EQ(broker.position("AAPL").shares, 10);
    }
    std::remove(path.c_str());
}

TEST(save_then_load_round_trips_bot_settings) {
    std::string path = tempPath();
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);
        bot.trade_dollars = 2500.0;
        bot.panic_loss_pct = -12.5;
        bot.max_positions = 7;
        store.save(broker, bot);
    }
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);
        store.load(broker, bot);
        ASSERT_NEAR(bot.trade_dollars, 2500.0, 0.001);
        ASSERT_NEAR(bot.panic_loss_pct, -12.5, 0.001);
        ASSERT_EQ(bot.max_positions, 7);
    }
    std::remove(path.c_str());
}

TEST(save_then_load_round_trips_ga_generation_count) {
    std::string path = tempPath();
    {
        PersistenceStore store(path);
        PaperBroker broker(10000.0);
        MarketData market;
        MarketCache cache;
        DecisionManager decisions(50.0);
        AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);
        for (int i = 0; i < 30; ++i) bot.tuner.recordTrade(i % 2 == 0 ? 5.0 : -2.0);
        int gen = bot.tuner.generation();
        ASSERT_TRUE(gen > 0); // sanity: evolution actually ran in this test
        store.save(broker, bot);

        PaperBroker broker2(10000.0);
        AccountRiskManager risk2; AutoTraderBot bot2(broker2, market, cache, decisions, risk2);
        store.load(broker2, bot2);
        ASSERT_EQ(bot2.tuner.generation(), gen);
    }
    std::remove(path.c_str());
}

TEST(malformed_save_file_throws_instead_of_silently_corrupting_state) {
    std::string path = tempPath();
    {
        std::ofstream out(path);
        out << "{not valid json";
    }
    PersistenceStore store(path);
    PaperBroker broker(10000.0);
    MarketData market;
    MarketCache cache;
    DecisionManager decisions(50.0);
    AccountRiskManager risk; AutoTraderBot bot(broker, market, cache, decisions, risk);
    ASSERT_THROWS(store.load(broker, bot));
    std::remove(path.c_str());
}
