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
