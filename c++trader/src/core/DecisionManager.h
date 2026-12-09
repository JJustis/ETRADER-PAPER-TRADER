#pragma once
#include "../strategies/StrategySignal.h"
#include <algorithm>
#include <map>
#include <string>
#include <vector>

// Phase 5 coordinator: takes every registered strategy's opinion on a
// symbol (as StrategySignals) and decides what to actually do.
// Strategies no longer call the broker directly — they emit signals,
// and DecisionManager is the one place that turns "what the
// strategies think" into "what we actually act on."
//
// With a single strategy in the system today (AutoTraderBot /
// SwingRangeStrategy), the "compare multiple opinions" logic has
// nothing to disagree with yet — but the decision rule is written for
// N>=1 so adding Phase 4's other strategies later is additive, not a
// rewrite of this class.
class DecisionManager {
public:
    explicit DecisionManager(double min_confidence = 50.0)
        : min_confidence_(min_confidence) {}

    // Call once per tick with that tick's signals (one per strategy
    // that had an opinion on this symbol — strategies with nothing to
    // say should simply not emit a Hold signal for it).
    void submit(const StrategySignal& signal) {
        pending_[signal.symbol].push_back(signal);
        auto& history = last_signals_[signal.symbol];
        history.push_back(signal);
        if (history.size() > 20) history.erase(history.begin());
    }

    // Decide the symbol's action from everything submitted for it
    // since the last decide() call, then clear that symbol's pending
    // signals. Returns Hold (confidence 0) if there's nothing to act
    // on, the signals disagree without a clear majority, or nothing
    // clears the confidence floor — "the system should be able to
    // reject all trades" is the point of this method existing at all,
    // not an edge case to special-case around.
    StrategySignal decide(const std::string& symbol) {
        auto it = pending_.find(symbol);
        if (it == pending_.end() || it->second.empty()) {
            return holdSignal(symbol);
        }
        std::vector<StrategySignal> signals = std::move(it->second);
        pending_.erase(it);

        double buyWeight = 0, sellWeight = 0;
        const StrategySignal* bestBuy = nullptr;
        const StrategySignal* bestSell = nullptr;

        for (auto& s : signals) {
            if (s.confidence < min_confidence_) continue;
            if (s.action == SignalAction::Buy) {
                buyWeight += s.confidence;
                if (!bestBuy || s.confidence > bestBuy->confidence) bestBuy = &s;
            } else if (s.action == SignalAction::Sell) {
                sellWeight += s.confidence;
                if (!bestSell || s.confidence > bestSell->confidence) bestSell = &s;
            }
        }

        // A clean majority is required — equal weight on both sides
        // is exactly the "strategies disagree" case the roadmap
        // calls out, and the safe default is to do nothing.
        if (buyWeight > sellWeight && bestBuy) {
            StrategySignal out = *bestBuy;
            out.confidence = combinedConfidence(buyWeight, sellWeight, signals.size());
            out.reason = "coordinator: BUY consensus (" +
                        std::to_string(static_cast<int>(buyWeight)) + " vs " +
                        std::to_string(static_cast<int>(sellWeight)) +
                        ") \xE2\x80\x94 " + out.reason;
            return out;
        }
        if (sellWeight > buyWeight && bestSell) {
            StrategySignal out = *bestSell;
            out.confidence = combinedConfidence(sellWeight, buyWeight, signals.size());
            out.reason = "coordinator: SELL consensus (" +
                        std::to_string(static_cast<int>(sellWeight)) + " vs " +
                        std::to_string(static_cast<int>(buyWeight)) +
                        ") \xE2\x80\x94 " + out.reason;
            return out;
        }
        return holdSignal(symbol);
    }

    // Records a Hold signal purely for the signal-table display,
    // deliberately bypassing pending_/decide() entirely -- submit()'s
    // own comment says strategies with nothing to say shouldn't emit a
    // Hold there (decide() would otherwise run risk-gate/duplicate
    // checks for a no-op action every tick for every idle symbol). This
    // is for the opposite case: showing the user WHY a symbol is
    // currently idle (e.g. "too far from swing low", "cooldown
    // active") on every open ticker's tab, not just the ones with an
    // active buy/sell candidate.
    void submitHoldForDisplay(const std::string& symbol, const std::string& strategy_name,
                              const std::string& reason) {
        StrategySignal s;
        s.strategy_name = strategy_name;
        s.symbol = symbol;
        s.action = SignalAction::Hold;
        s.confidence = 0.0;
        s.reason = reason;
        auto& history = last_signals_[symbol];
        history.push_back(s);
        if (history.size() > 20) history.erase(history.begin());
    }

    // The raw signals last submitted for a symbol (pre-decision) —
    // what the UI's signal table displays, so the user can see every
    // strategy's opinion, not just the final decision.
    std::vector<StrategySignal> lastSignalsFor(const std::string& symbol) const {
        auto it = last_signals_.find(symbol);
        return it == last_signals_.end() ? std::vector<StrategySignal>{} : it->second;
    }

    void setMinConfidence(double c) { min_confidence_ = c; }
    double minConfidence() const { return min_confidence_; }

private:
    double min_confidence_;
    std::map<std::string, std::vector<StrategySignal>> pending_;
    std::map<std::string, std::vector<StrategySignal>> last_signals_;

    StrategySignal holdSignal(const std::string& symbol) const {
        StrategySignal s;
        s.symbol = symbol;
        s.action = SignalAction::Hold;
        s.confidence = 0.0;
        s.reason = "no qualifying signal";
        return s;
    }

    static double combinedConfidence(double winning, double losing, size_t n) {
        // Winning share of total weight, scaled back into 0..100 —
        // unanimous agreement among several strategies should read as
        // more confident than one strategy narrowly outweighing
        // another.
        double total = winning + losing;
        if (total <= 0) return 0.0;
        double share = winning / total; // 0.5..1.0
        return std::min(100.0, (share - 0.5) * 200.0 * (0.6 + 0.4 * std::min<double>(n, 3) / 3.0));
    }
};
