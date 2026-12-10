#include "AccountRiskManager.h"
#include <chrono>
#include <ctime>
#include <cmath>

namespace {
double nowTs() {
    return std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

long daysSinceEpochLocal() {
    std::time_t t = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    // Days since epoch for the LOCAL calendar date (not UTC) — "today"
    // for a daily loss limit should match the trader's own day, not
    // reset at an arbitrary UTC midnight that might fall mid-session.
    // timegm() is POSIX-only (MinGW lacks it); _mkgmtime is its MSVCRT
    // equivalent, same semantics (interprets the tm as UTC, no DST).
    std::tm epoch{};
    epoch.tm_year = 70; epoch.tm_mon = 0; epoch.tm_mday = 1;
#ifdef _WIN32
    std::time_t epochT = _mkgmtime(&epoch);
#else
    std::time_t epochT = timegm(&epoch);
#endif
    std::tm localMidnight = tmv;
    localMidnight.tm_hour = 0; localMidnight.tm_min = 0; localMidnight.tm_sec = 0;
    std::time_t localMidnightT = mktime(&localMidnight);
    return static_cast<long>((localMidnightT - epochT) / 86400);
}
} // namespace

void AccountRiskManager::rollDailyWindowIfNeeded() {
    long today = daysSinceEpochLocal();
    if (today_day_marker_ != today) {
        today_day_marker_ = today;
        today_pnl_ = 0.0;
        kill_switch_active_ = false;
    }
}

void AccountRiskManager::recordRealizedPnl(double pnl) {
    rollDailyWindowIfNeeded();
    today_pnl_ += pnl;
    if (today_pnl_ <= config_.max_daily_loss_dollars) {
        kill_switch_active_ = true;
    }
}

bool AccountRiskManager::exceedsSymbolExposure(double existing_position_value,
                                               double additional_cost,
                                               double total_equity) const {
    if (total_equity <= 0) return true; // no equity to measure against -- refuse rather than divide by zero
    double postTradeValue = existing_position_value + additional_cost;
    double pct = postTradeValue / total_equity * 100.0;
    return pct > config_.max_symbol_exposure_pct;
}

bool AccountRiskManager::allowTrade() {
    double now = nowTs();
    double cutoff = now - config_.trade_rate_window_sec;
    while (!trade_timestamps_.empty() && trade_timestamps_.front() < cutoff) {
        trade_timestamps_.pop_front();
    }
    if (static_cast<int>(trade_timestamps_.size()) >= config_.max_trades_per_window) {
        return false;
    }
    trade_timestamps_.push_back(now);
    return true;
}

bool AccountRiskManager::isDuplicateOrder(const std::string& symbol, const std::string& side,
                                          double price) {
    std::string key = symbol + "|" + side;
    auto it = last_order_by_symbol_side_.find(key);
    if (it == last_order_by_symbol_side_.end()) return false;
    double now = nowTs();
    bool withinWindow = (now - it->second.ts) < config_.duplicate_order_window_sec;
    bool samePrice = std::abs(it->second.price - price) < 0.001;
    return withinWindow && samePrice;
}

void AccountRiskManager::recordOrderPlacement(const std::string& symbol, const std::string& side,
                                              double price) {
    std::string key = symbol + "|" + side;
    last_order_by_symbol_side_[key] = {symbol, side, price, nowTs()};
}
