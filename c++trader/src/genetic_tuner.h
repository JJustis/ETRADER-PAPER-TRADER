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
    explicit GeneticTuner(int population_size = 6, int evolve_every = 5);

    const Genome& current() const { return population_[best_idx_]; }
    void recordTrade(double pnl);
    std::string summary() const;
    int generation() const { return generation_; }

private:
    int population_size_;
    int evolve_every_;
    std::vector<Genome> population_;
    std::vector<std::vector<double>> fitness_;
    int best_idx_ = 0;
    int trades_since_evolve_ = 0;
    int generation_ = 0;

    Genome randomGenome() const;
    double avgFitness(int i) const;
    void evolve();
    Genome crossover(const Genome& a, const Genome& b) const;
    Genome mutate(Genome g, double rate = 0.3, double strength = 0.25) const;
};
