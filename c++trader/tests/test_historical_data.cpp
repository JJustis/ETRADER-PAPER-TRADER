#include "test_framework.h"
#include "../src/market/HistoricalData.h"

namespace {
Bar bar(int64_t t, double c) {
    Bar b;
    b.t = t;
    b.o = b.h = b.l = b.c = c;
    return b;
}
} // namespace

TEST(load_filters_to_requested_window) {
    MarketData market;
    HistoricalData hist(market);
    hist.seed("AAPL", "1d", {
        bar(100, 10.0), bar(200, 11.0), bar(300, 12.0), bar(400, 13.0)
    });
    auto bars = hist.load("AAPL", 150, 350, "1d");
    ASSERT_EQ(bars.size(), 2u); // t=200, t=300
    ASSERT_NEAR(bars[0].c, 11.0, 0.001);
    ASSERT_NEAR(bars[1].c, 12.0, 0.001);
}

TEST(load_includes_boundary_timestamps) {
    MarketData market;
    HistoricalData hist(market);
    hist.seed("AAPL", "1d", {bar(100, 10.0), bar(200, 11.0)});
    auto bars = hist.load("AAPL", 100, 200, "1d");
    ASSERT_EQ(bars.size(), 2u);
}

TEST(load_returns_empty_for_window_outside_data) {
    MarketData market;
    HistoricalData hist(market);
    hist.seed("AAPL", "1d", {bar(100, 10.0), bar(200, 11.0)});
    auto bars = hist.load("AAPL", 1000, 2000, "1d");
    ASSERT_TRUE(bars.empty());
}

TEST(is_cached_reflects_seeded_data) {
    MarketData market;
    HistoricalData hist(market);
    ASSERT_FALSE(hist.isCached("AAPL", "1d"));
    hist.seed("AAPL", "1d", {bar(100, 10.0)});
    ASSERT_TRUE(hist.isCached("AAPL", "1d"));
}

TEST(clear_cache_removes_seeded_data) {
    MarketData market;
    HistoricalData hist(market);
    hist.seed("AAPL", "1d", {bar(100, 10.0)});
    hist.clearCache();
    ASSERT_FALSE(hist.isCached("AAPL", "1d"));
}

TEST(different_symbols_cached_independently) {
    MarketData market;
    HistoricalData hist(market);
    hist.seed("AAPL", "1d", {bar(100, 10.0)});
    ASSERT_FALSE(hist.isCached("MSFT", "1d"));
}

TEST(different_intervals_cached_independently) {
    MarketData market;
    HistoricalData hist(market);
    hist.seed("AAPL", "1d", {bar(100, 10.0)});
    ASSERT_FALSE(hist.isCached("AAPL", "1wk"));
}
