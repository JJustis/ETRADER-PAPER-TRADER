#pragma once
#include "../models.h"
#include <vector>
#include <cmath>
#include <algorithm>
#include <limits>

// Phase 6: standard backtest performance metrics, computed from a
// BacktestEngine::Result's fills (or any Order list where only SELL
// fills carry a non-zero realized pnl — the PaperBroker/BacktestBroker
// convention, see PaperBroker.cpp/BacktestBroker.cpp).
struct PerformanceMetrics {
    int closed_trades = 0;
    int wins = 0;
    int losses = 0;
    double win_rate = 0.0;        // 0-100
    double gross_profit = 0.0;    // sum of winning trade pnl
    double gross_loss = 0.0;      // sum of losing trade pnl, as a positive number
    double profit_factor = 0.0;   // gross_profit / gross_loss, 0 if no losses and no wins
    double total_pnl = 0.0;
    double max_drawdown = 0.0;    // largest peak-to-trough drop in cumulative pnl, positive number
    double sharpe = 0.0;          // per-trade return Sharpe (mean/stddev of each closed trade's pnl), unannualized

    // Walks fills in order, treating any order with side == "SELL" as a
    // closed round-trip trade (BUY fills contribute no standalone pnl
    // under this engine's convention).
    static PerformanceMetrics compute(const std::vector<Order>& fills) {
        PerformanceMetrics m;
        std::vector<double> trade_pnls;
        for (auto& o : fills) {
            if (o.side != "SELL" || o.status != "FILLED") continue;
            trade_pnls.push_back(o.pnl);
        }
        m.closed_trades = static_cast<int>(trade_pnls.size());
        if (m.closed_trades == 0) return m;

        double cum = 0.0, peak = 0.0, maxDd = 0.0;
        for (double pnl : trade_pnls) {
            m.total_pnl += pnl;
            if (pnl > 0) { m.wins++; m.gross_profit += pnl; }
            else if (pnl < 0) { m.losses++; m.gross_loss += -pnl; }

            cum += pnl;
            peak = std::max(peak, cum);
            maxDd = std::max(maxDd, peak - cum);
        }
        m.max_drawdown = maxDd;
        m.win_rate = 100.0 * m.wins / m.closed_trades;
        m.profit_factor = m.gross_loss > 0.0
            ? m.gross_profit / m.gross_loss
            : (m.gross_profit > 0.0 ? std::numeric_limits<double>::infinity() : 0.0);

        double mean = m.total_pnl / m.closed_trades;
        double variance = 0.0;
        for (double pnl : trade_pnls) variance += (pnl - mean) * (pnl - mean);
        variance /= m.closed_trades;
        double stddev = std::sqrt(variance);
        m.sharpe = stddev > 0.0 ? mean / stddev : 0.0;

        return m;
    }
};
