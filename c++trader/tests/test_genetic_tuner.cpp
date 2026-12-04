#include "test_framework.h"
#include "../src/strategies/GeneticTuner.h"

TEST(genome_starts_within_configured_ranges) {
    GeneticTuner t;
    const Genome& g = t.current();
    ASSERT_TRUE(g.buffer_pct >= 0.0005 && g.buffer_pct <= 0.0025);
    ASSERT_TRUE(g.cooldown_sec >= 3.0 && g.cooldown_sec <= 45.0);
    ASSERT_TRUE(g.momentum_guard_pct >= 0.03 && g.momentum_guard_pct <= 0.40);
}

TEST(generation_increments_after_evolve_every_trades) {
    GeneticTuner t(6, 5); // population 6, evolve every 5 trades
    ASSERT_EQ(t.generation(), 0);
    for (int i = 0; i < 5; ++i) t.recordTrade(1.0);
    ASSERT_EQ(t.generation(), 1);
}

TEST(does_not_evolve_before_threshold_reached) {
    GeneticTuner t(6, 5);
    for (int i = 0; i < 4; ++i) t.recordTrade(1.0);
    ASSERT_EQ(t.generation(), 0);
}

TEST(evolved_genome_stays_within_ranges) {
    GeneticTuner t(6, 3);
    // Feed a mix of positive/negative P/L across several generations
    // and confirm mutation never pushes values outside GENE_RANGES.
    for (int gen = 0; gen < 10; ++gen) {
        for (int i = 0; i < 3; ++i) {
            t.recordTrade((gen % 2 == 0) ? 5.0 : -5.0);
        }
    }
    const Genome& g = t.current();
    ASSERT_TRUE(g.buffer_pct >= 0.0005 && g.buffer_pct <= 0.0025);
    ASSERT_TRUE(g.cooldown_sec >= 3.0 && g.cooldown_sec <= 45.0);
    ASSERT_TRUE(g.momentum_guard_pct >= 0.03 && g.momentum_guard_pct <= 0.40);
}

TEST(summary_is_nonempty_and_mentions_generation) {
    GeneticTuner t;
    std::string s = t.summary();
    ASSERT_TRUE(!s.empty());
    ASSERT_TRUE(s.find("gen") != std::string::npos);
}
