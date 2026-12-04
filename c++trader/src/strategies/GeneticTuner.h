#pragma once
#include <vector>
#include <string>
#include <map>

// Evolves the bot's timing parameters from real trade outcomes.
// Mirrors GeneticTuner in paperyahootraderfinal.py.
struct Genome {
    double buffer_pct = 0.001;
    double cooldown_sec = 20.0;
    double momentum_guard_pct = 0.15;
};

class GeneticTuner {
public:
    explicit GeneticTuner(int population_size = 6, int evolve_every = 5,
                         int validation_every_nth = 3);

    const Genome& current() const { return population_[best_idx_]; }
    void recordTrade(double pnl);
    std::string summary() const;
    int generation() const { return generation_; }

    // Validation-set fitness of the genome currently trading — the
    // number evolve() actually ranks on. Training fitness alone isn't
    // exposed since acting on it would be exactly the "optimizing
    // against the same data used to evaluate" mistake the roadmap
    // calls out.
    double currentValidationFitness() const { return avgValidationFitness(best_idx_); }

    // Reinitializes to a fresh random population and zeroes
    // generation/trade counters — same end-state as a brand-new
    // GeneticTuner, without needing to replace the instance (which
    // would lose the std::function wiring other code may hold onto).
    // For when evolution has drifted into a bad local optimum and the
    // user wants to start the GA over rather than wait it out.
    void reset();

    // Bulk accessors for persistence (save/load across app restarts) —
    // intentionally plain data getters/setters rather than a
    // serialize()/deserialize() pair on this class, so GeneticTuner
    // itself stays free of any knowledge of JSON/file format; that
    // lives in PersistenceStore instead.
    const std::vector<Genome>& population() const { return population_; }
    const std::vector<std::vector<double>>& trainFitness() const { return train_fitness_; }
    const std::vector<std::vector<double>>& validationFitness() const { return validation_fitness_; }
    int tradeCount() const { return trade_count_; }
    int bestIndex() const { return best_idx_; }
    int tradesSinceEvolve() const { return trades_since_evolve_; }

    // Restores exactly the state the above getters describe —
    // population size must match population_size_ (the constructor's
    // argument), since changing population size mid-run would orphan
    // indices in a loaded fitness history.
    void restore(const std::vector<Genome>& population,
                const std::vector<std::vector<double>>& train_fitness,
                const std::vector<std::vector<double>>& validation_fitness,
                int trade_count, int best_idx, int trades_since_evolve, int generation);

private:
    int population_size_;
    int evolve_every_;
    int validation_every_nth_; // every Nth recorded trade is held out for validation
    std::vector<Genome> population_;
    std::vector<std::vector<double>> train_fitness_;
    std::vector<std::vector<double>> validation_fitness_;
    int trade_count_ = 0;
    int best_idx_ = 0;
    int trades_since_evolve_ = 0;
    int generation_ = 0;

    Genome randomGenome() const;
    double avgTrainFitness(int i) const;
    double avgValidationFitness(int i) const;
    void evolve();
    Genome crossover(const Genome& a, const Genome& b) const;
    Genome mutate(Genome g, double rate = 0.3, double strength = 0.25) const;
};
