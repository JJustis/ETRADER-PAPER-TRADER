#include "GeneticTuner.h"
#include <algorithm>
#include <numeric>
#include <random>
#include <sstream>
#include <iomanip>

namespace {
size_t randIndex(std::mt19937& r, size_t n) {
    std::uniform_int_distribution<size_t> d(0, n - 1);
    return d(r);
}
}

namespace {
std::mt19937& rng() {
    static std::mt19937 r{std::random_device{}()};
    return r;
}
double uniform(double lo, double hi) {
    std::uniform_real_distribution<double> d(lo, hi);
    return d(rng());
}
// Mirrors GeneticTuner.GENE_RANGES in the Python version.
constexpr double BUFFER_LO = 0.0005, BUFFER_HI = 0.0025;
constexpr double COOLDOWN_LO = 3.0, COOLDOWN_HI = 45.0;
constexpr double MOMENTUM_LO = 0.03, MOMENTUM_HI = 0.40;
}

GeneticTuner::GeneticTuner(int population_size, int evolve_every,
                          int validation_every_nth)
    : population_size_(population_size), evolve_every_(evolve_every),
      validation_every_nth_(validation_every_nth) {
    population_.reserve(population_size_);
    train_fitness_.resize(population_size_);
    validation_fitness_.resize(population_size_);
    for (int i = 0; i < population_size_; ++i) population_.push_back(randomGenome());
}

Genome GeneticTuner::randomGenome() const {
    Genome g;
    g.buffer_pct = uniform(BUFFER_LO, BUFFER_HI);
    g.cooldown_sec = uniform(COOLDOWN_LO, COOLDOWN_HI);
    g.momentum_guard_pct = uniform(MOMENTUM_LO, MOMENTUM_HI);
    return g;
}

double GeneticTuner::avgTrainFitness(int i) const {
    const auto& samples = train_fitness_[i];
    if (samples.empty()) return 0.0;
    return std::accumulate(samples.begin(), samples.end(), 0.0) / samples.size();
}

double GeneticTuner::avgValidationFitness(int i) const {
    const auto& samples = validation_fitness_[i];
    if (samples.empty()) return 0.0;
    return std::accumulate(samples.begin(), samples.end(), 0.0) / samples.size();
}

void GeneticTuner::recordTrade(double pnl) {
    // Every Nth trade is held out as validation data instead of
    // feeding the same fitness list evolve() ranks on — otherwise the
    // GA would be "optimizing against the same data used to evaluate
    // it," which is exactly what the roadmap warns against.
    ++trade_count_;
    if (trade_count_ % validation_every_nth_ == 0) {
        validation_fitness_[best_idx_].push_back(pnl);
    } else {
        train_fitness_[best_idx_].push_back(pnl);
    }
    if (++trades_since_evolve_ >= evolve_every_) {
        evolve();
        trades_since_evolve_ = 0;
    }
}

Genome GeneticTuner::crossover(const Genome& a, const Genome& b) const {
    Genome g;
    g.buffer_pct = (rng()() % 2) ? a.buffer_pct : b.buffer_pct;
    g.cooldown_sec = (rng()() % 2) ? a.cooldown_sec : b.cooldown_sec;
    g.momentum_guard_pct = (rng()() % 2) ? a.momentum_guard_pct : b.momentum_guard_pct;
    return g;
}

Genome GeneticTuner::mutate(Genome g, double rate, double strength) const {
    auto maybe = [&](double& v, double lo, double hi) {
        if (uniform(0, 1) < rate) {
            double span = hi - lo;
            v = std::clamp(v + uniform(-1, 1) * span * strength, lo, hi);
        }
    };
    maybe(g.buffer_pct, BUFFER_LO, BUFFER_HI);
    maybe(g.cooldown_sec, COOLDOWN_LO, COOLDOWN_HI);
    maybe(g.momentum_guard_pct, MOMENTUM_LO, MOMENTUM_HI);
    return g;
}

void GeneticTuner::evolve() {
    ++generation_;
    // Rank by validation fitness — the held-out trades this genome
    // was NOT directly selected on — rather than training fitness.
    // Falls back to training fitness only when a genome has no
    // validation samples yet (too new to have hit the Nth trade),
    // since ranking everyone as a 0.0 tie would make evolution
    // effectively random in early generations.
    auto rankingFitness = [&](int i) {
        return validation_fitness_[i].empty() ? avgTrainFitness(i)
                                              : avgValidationFitness(i);
    };

    std::vector<int> ranked(population_size_);
    std::iota(ranked.begin(), ranked.end(), 0);
    std::sort(ranked.begin(), ranked.end(), [&](int a, int b) {
        return rankingFitness(a) > rankingFitness(b);
    });

    int survivorCount = std::max(2, population_size_ / 2);
    std::vector<int> survivors(ranked.begin(), ranked.begin() + survivorCount);

    std::vector<Genome> newPop;
    std::vector<std::vector<double>> newTrainFit, newValFit;
    for (int i : survivors) {
        newPop.push_back(population_[i]);
        newTrainFit.push_back(train_fitness_[i]);
        newValFit.push_back(validation_fitness_[i]);
    }

    while (static_cast<int>(newPop.size()) < population_size_) {
        int ia = survivors[randIndex(rng(), survivors.size())];
        int ib = survivors[randIndex(rng(), survivors.size())];
        Genome child = mutate(crossover(population_[ia], population_[ib]));
        newPop.push_back(child);
        newTrainFit.push_back({});
        newValFit.push_back({});
    }

    population_ = newPop;
    train_fitness_ = newTrainFit;
    validation_fitness_ = newValFit;
    best_idx_ = 0; // ranked[0]'s genome is now population_[0]
}

void GeneticTuner::restore(const std::vector<Genome>& population,
                           const std::vector<std::vector<double>>& train_fitness,
                           const std::vector<std::vector<double>>& validation_fitness,
                           int trade_count, int best_idx, int trades_since_evolve, int generation) {
    if (static_cast<int>(population.size()) != population_size_) {
        return; // size mismatch (e.g. app config changed) -- ignore, keep current fresh population
    }
    population_ = population;
    train_fitness_ = train_fitness;
    validation_fitness_ = validation_fitness;
    trade_count_ = trade_count;
    best_idx_ = std::clamp(best_idx, 0, population_size_ - 1);
    trades_since_evolve_ = trades_since_evolve;
    generation_ = generation;
}

void GeneticTuner::reset() {
    population_.clear();
    population_.reserve(population_size_);
    for (int i = 0; i < population_size_; ++i) population_.push_back(randomGenome());
    train_fitness_.assign(population_size_, {});
    validation_fitness_.assign(population_size_, {});
    trade_count_ = 0;
    best_idx_ = 0;
    trades_since_evolve_ = 0;
    generation_ = 0;
}

std::string GeneticTuner::summary() const {
    const Genome& g = current();
    std::ostringstream ss;
    ss << "gen " << generation_ << ", pop " << population_size_
       << ", buffer " << std::fixed << std::setprecision(3) << g.buffer_pct * 100
       << "%, cooldown " << std::setprecision(0) << g.cooldown_sec
       << "s, momentum guard " << std::setprecision(2) << g.momentum_guard_pct << "%"
       << ", val P/L $" << std::setprecision(2) << currentValidationFitness();
    return ss.str();
}
