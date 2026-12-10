#include "test_framework.h"
#include "../src/market/MarketCache.h"

namespace {
double nowTs() {
    return std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
Quote liveQuoteAt(const std::string& sym, double price, double fetched_at) {
    Quote q;
    q.symbol = sym;
    q.price = price;
    q.fetched_at = fetched_at;
    q.source = DataSource::Live;
    return q;
}
} // namespace

TEST(empty_cache_has_nothing_and_is_stale) {
    MarketCache cache(90.0);
    ASSERT_FALSE(cache.has("AAPL"));
    ASSERT_TRUE(cache.isStale("AAPL"));
    ASSERT_FALSE(cache.isTradable("AAPL"));
}

TEST(fresh_anchor_is_tradable) {
    MarketCache cache(90.0);
    cache.updateAnchor("AAPL", liveQuoteAt("AAPL", 100.0, nowTs()));
    ASSERT_TRUE(cache.has("AAPL"));
    ASSERT_FALSE(cache.isStale("AAPL"));
    ASSERT_TRUE(cache.isTradable("AAPL"));
}

TEST(anchor_price_returns_real_quote_not_simulated_display_price) {
    MarketCache cache(90.0);
    cache.updateAnchor("RBLX", liveQuoteAt("RBLX", 64.53, nowTs()));
    cache.updateCurrentPrice("RBLX", 64.4967, DataSource::Simulated);

    double price = 0.0;
    ASSERT_TRUE(cache.anchorPrice("RBLX", price));
    ASSERT_NEAR(price, 64.53, 0.0001);
}

TEST(old_anchor_is_stale_and_not_tradable) {
    MarketCache cache(5.0); // 5s max anchor age
    cache.updateAnchor("AAPL", liveQuoteAt("AAPL", 100.0, nowTs() - 60.0));
    ASSERT_TRUE(cache.isStale("AAPL"));
    ASSERT_FALSE(cache.isTradable("AAPL"));
}

TEST(simulated_ticks_dont_reset_or_fake_anchor_freshness) {
    MarketCache cache(5.0); // 5s max anchor age
    // Anchor is old...
    cache.updateAnchor("AAPL", liveQuoteAt("AAPL", 100.0, nowTs() - 60.0));
    // ...but simulated ticks keep updating the displayed price.
    cache.updateCurrentPrice("AAPL", 101.0, DataSource::Simulated);
    cache.updateCurrentPrice("AAPL", 102.0, DataSource::Simulated);
    // Anchor staleness is unaffected by simulated tick activity —
    // this is the core Phase 3 safety property.
    ASSERT_TRUE(cache.isStale("AAPL"));
    ASSERT_FALSE(cache.isTradable("AAPL"));
}

TEST(simulated_ticks_update_current_price_independent_of_anchor) {
    MarketCache cache(90.0);
    cache.updateAnchor("AAPL", liveQuoteAt("AAPL", 100.0, nowTs()));
    cache.updateCurrentPrice("AAPL", 100.5, DataSource::Simulated);
    double price;
    DataSource src;
    ASSERT_TRUE(cache.currentPrice("AAPL", price, src));
    ASSERT_NEAR(price, 100.5, 0.001);
    ASSERT_TRUE(src == DataSource::Simulated);
    // Still tradable: anchor is fresh even though current tick is simulated.
    ASSERT_TRUE(cache.isTradable("AAPL"));
}

TEST(current_price_returns_false_for_unknown_symbol) {
    MarketCache cache(90.0);
    double price;
    DataSource src;
    ASSERT_FALSE(cache.currentPrice("NOPE", price, src));
}

TEST(anchor_age_reports_minus_one_for_unknown_symbol) {
    MarketCache cache(90.0);
    ASSERT_NEAR(cache.anchorAgeSec("NOPE"), -1.0, 0.001);
}

TEST(anchor_age_reports_elapsed_time_for_known_symbol) {
    MarketCache cache(90.0);
    cache.updateAnchor("AAPL", liveQuoteAt("AAPL", 100.0, nowTs() - 10.0));
    ASSERT_NEAR(cache.anchorAgeSec("AAPL"), 10.0, 1.0);
}

TEST(re_anchoring_resets_staleness) {
    MarketCache cache(5.0);
    cache.updateAnchor("AAPL", liveQuoteAt("AAPL", 100.0, nowTs() - 60.0));
    ASSERT_TRUE(cache.isStale("AAPL"));
    cache.updateAnchor("AAPL", liveQuoteAt("AAPL", 101.0, nowTs()));
    ASSERT_FALSE(cache.isStale("AAPL"));
}

TEST(executable_bid_ask_is_not_replaced_by_derived_history_estimate) {
    MarketCache cache(90.0);
    Quote q = liveQuoteAt("RBLX", 64.53, nowTs());
    q.bid = 64.50;
    q.ask = 64.55;
    q.has_bid_ask = true;
    q.bid_ask_estimated = false;
    cache.updateAnchor("RBLX", q);

    cache.updateBidAsk("RBLX", 64.20, 64.80, true);
    Quote out;
    ASSERT_TRUE(cache.anchorQuote("RBLX", out));
    ASSERT_NEAR(out.bid, 64.50, 0.001);
    ASSERT_NEAR(out.ask, 64.55, 0.001);
    ASSERT_TRUE(out.has_bid_ask);
    ASSERT_FALSE(out.bid_ask_estimated);
}
