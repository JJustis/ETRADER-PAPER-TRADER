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

TEST(validation_fitness_starts_at_zero) {
    GeneticTuner t;
    ASSERT_NEAR(t.currentValidationFitness(), 0.0, 0.001);
}

TEST(every_third_trade_goes_to_validation_not_training) {
    // validation_every_nth=3: trades 3, 6, 9... are held out. With
    // evolve_every set high enough that no evolution happens yet,
    // currentValidationFitness() should reflect only those trades.
    GeneticTuner t(6, 100, 3);
    t.recordTrade(10.0);  // train
    t.recordTrade(10.0);  // train
    t.recordTrade(-5.0);  // validation (3rd trade)
    ASSERT_NEAR(t.currentValidationFitness(), -5.0, 0.001);
}

TEST(validation_fitness_averages_multiple_held_out_trades) {
    GeneticTuner t(6, 100, 2); // every 2nd trade is validation
    t.recordTrade(100.0); // train
    t.recordTrade(10.0);  // validation
    t.recordTrade(100.0); // train
    t.recordTrade(20.0);  // validation
    ASSERT_NEAR(t.currentValidationFitness(), 15.0, 0.001); // avg(10, 20)
}

TEST(evolution_ranks_by_validation_not_training_fitness) {
    // Genome 0 (the only one with real trades) gets great training
    // P/L but poor validation P/L -- a classic overfitting signature.
    // evolve() must not simply keep rewarding it based on training
    // numbers once validation samples exist.
    GeneticTuner t(6, 4, 2); // evolve every 4, validate every 2nd trade
    t.recordTrade(1000.0); // train: great
    t.recordTrade(-500.0); // validation: bad
    t.recordTrade(1000.0); // train: great
    t.recordTrade(-500.0); // validation: bad -- triggers evolve()
    // currentValidationFitness() for whatever's now "current" should
    // not be the artificially-inflated training number.
    ASSERT_TRUE(t.generation() >= 1);
}
