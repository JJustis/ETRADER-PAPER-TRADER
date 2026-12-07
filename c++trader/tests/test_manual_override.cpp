#include "test_framework.h"
#include "../src/core/ManualOverride.h"

TEST(no_override_by_default) {
    ManualOverride ov;
    ASSERT_FALSE(ov.has("AAPL"));
    ASSERT_FALSE(ov.get("AAPL").has_value());
}

TEST(set_then_get_round_trips_buy_and_sell_price) {
    ManualOverride ov;
    ManualOverride::Entry e;
    e.buy_price = 100.0;
    e.sell_price = 110.0;
    e.dollars = 500.0;
    ov.set("AAPL", e);

    ASSERT_TRUE(ov.has("AAPL"));
    auto got = ov.get("AAPL");
    ASSERT_TRUE(got.has_value());
    ASSERT_NEAR(*got->buy_price, 100.0, 0.001);
    ASSERT_NEAR(*got->sell_price, 110.0, 0.001);
    ASSERT_NEAR(got->dollars, 500.0, 0.001);
}

TEST(entry_can_have_only_buy_price_set) {
    ManualOverride ov;
    ManualOverride::Entry e;
    e.buy_price = 50.0;
    e.dollars = 200.0;
    ov.set("MSFT", e);

    auto got = ov.get("MSFT");
    ASSERT_TRUE(got->buy_price.has_value());
    ASSERT_FALSE(got->sell_price.has_value());
}

TEST(clear_removes_the_override) {
    ManualOverride ov;
    ManualOverride::Entry e;
    e.buy_price = 50.0;
    ov.set("AAPL", e);
    ASSERT_TRUE(ov.has("AAPL"));
    ov.clear("AAPL");
    ASSERT_FALSE(ov.has("AAPL"));
}

TEST(overrides_are_independent_per_symbol) {
    ManualOverride ov;
    ManualOverride::Entry e1;
    e1.buy_price = 10.0;
    ov.set("AAPL", e1);
    ASSERT_FALSE(ov.has("MSFT"));
    ASSERT_TRUE(ov.has("AAPL"));
}

TEST(setting_again_replaces_the_previous_entry) {
    ManualOverride ov;
    ManualOverride::Entry e1;
    e1.buy_price = 10.0;
    ov.set("AAPL", e1);

    ManualOverride::Entry e2;
    e2.sell_price = 20.0;
    ov.set("AAPL", e2);

    auto got = ov.get("AAPL");
    ASSERT_FALSE(got->buy_price.has_value()); // e1's buy_price is gone, not merged
    ASSERT_TRUE(got->sell_price.has_value());
}
