#include "test_framework.h"
#include "../src/core/PeriodSplit.h"

TEST(default_split_is_60_20_20_in_chronological_order) {
    auto p = PeriodSplit::split(0, 1000);
    ASSERT_EQ(p.train_start, 0);
    ASSERT_EQ(p.train_end, 600);
    ASSERT_EQ(p.validation_start, 600);
    ASSERT_EQ(p.validation_end, 800);
    ASSERT_EQ(p.oos_start, 800);
    ASSERT_EQ(p.oos_end, 1000);
}

TEST(custom_fractions_are_respected) {
    auto p = PeriodSplit::split(0, 1000, 0.5, 0.3);
    ASSERT_EQ(p.train_end, 500);
    ASSERT_EQ(p.validation_end, 800);
    ASSERT_EQ(p.oos_end, 1000);
}

TEST(windows_are_contiguous_with_no_gaps_or_overlaps) {
    auto p = PeriodSplit::split(1700000000, 1700864000); // arbitrary 10-day-ish window
    ASSERT_EQ(p.train_end, p.validation_start);
    ASSERT_EQ(p.validation_end, p.oos_start);
}

TEST(nonzero_start_offset_is_preserved) {
    auto p = PeriodSplit::split(500, 1500, 0.6, 0.2);
    ASSERT_EQ(p.train_start, 500);
    ASSERT_EQ(p.train_end, 1100);
    ASSERT_EQ(p.validation_end, 1300);
    ASSERT_EQ(p.oos_end, 1500);
}
