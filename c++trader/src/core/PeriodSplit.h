#pragma once
#include <cstdint>
#include <vector>

// Phase 6: splits a [start_ts, end_ts] backtest window into
// train/validation/out-of-sample sub-windows by wall-clock fraction,
// in chronological order (train earliest, oos latest) — the standard
// walk-forward layout, so a strategy/GA is tuned only on train+
// validation data and the oos window is never touched until final
// evaluation.
struct PeriodSplit {
    int64_t train_start = 0, train_end = 0;
    int64_t validation_start = 0, validation_end = 0;
    int64_t oos_start = 0, oos_end = 0;

    // train_frac + validation_frac must be < 1.0; the remainder is oos.
    static PeriodSplit split(int64_t start_ts, int64_t end_ts,
                            double train_frac = 0.6, double validation_frac = 0.2) {
        PeriodSplit p;
        int64_t total = end_ts - start_ts;
        int64_t trainLen = static_cast<int64_t>(total * train_frac);
        int64_t validLen = static_cast<int64_t>(total * validation_frac);

        p.train_start = start_ts;
        p.train_end = start_ts + trainLen;
        p.validation_start = p.train_end;
        p.validation_end = p.validation_start + validLen;
        p.oos_start = p.validation_end;
        p.oos_end = end_ts;
        return p;
    }
};
