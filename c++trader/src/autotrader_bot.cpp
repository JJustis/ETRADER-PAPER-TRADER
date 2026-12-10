#include "autotrader_bot.h"
#include "brokers/AlpacaBroker.h"
#include "brokers/AlpacaV2Broker.h"
#include "risk/RiskManager.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <thread>
#include <cctype>

namespace {
double nowTs() {
    return std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
std::string hhmmss() {
    auto t = std::time(nullptr);
    struct tm tmResult;
    localtime_r(&t, &tmResult);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", &tmResult);
    return buf;
}
std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return s;
}

const char* POS_WORDS[] = {"beat", "beats", "surge", "soar", "jump", "rally",
    "upgrade", "record", "growth", "strong", "profit", "win", "gain",
    "bullish", "outperform", "raises"};
const char* NEG_WORDS[] = {"miss", "misses", "plunge", "slump", "fall", "falls",
    "downgrade", "lawsuit", "probe", "cut", "layoff", "weak", "loss",
    "bearish", "underperform", "fraud", "recall", "crash", "slash"};

int scoreTitle(const std::string& titleLower) {
    int s = 0;
    for (auto w : POS_WORDS) if (titleLower.find(w) != std::string::npos) ++s;
    for (auto w : NEG_WORDS) if (titleLower.find(w) != std::string::npos) --s;
    return s;
}
} // namespace

AutoTraderBot::AutoTraderBot(BrokerInterface& broker, MarketData& market,
                            MarketCache& market_cache, DecisionManager& decisions,
                            AccountRiskManager& risk)
    : broker_(&broker), market_(market), market_cache_(market_cache),
      decisions_(decisions), risk_(risk), process_start_ts_(nowTs()) {}

void AutoTraderBot::setBroker(BrokerInterface& broker) {
    std::lock_guard<std::mutex> lk(mu_);
    broker_ = &broker;
    // Cooldowns and open-trade tracking reference order IDs/timestamps
    // from the OLD broker's account -- meaningless (and potentially
    // misleading, e.g. a stale cooldown blocking a symbol that has no
    // actual position on the new broker) once the active broker
    // changes. price_history_/sentiment_score_/weekly_trend_ are left
    // alone: those are market-data observations, not broker-account
    // state, and still apply regardless of which broker executes
    // trades.
    last_trade_ts_.clear();
    open_trade_ts_.clear();
    open_trade_peak_.clear();
}

void AutoTraderBot::note(const std::string& msg) {
    std::string stamped = hhmmss() + "  " + msg;
    {
        std::lock_guard<std::mutex> lk(mu_);
        log.push_front(stamped);
        if (log.size() > 200) log.pop_back();
    }
    if (on_update) on_update();
}

bool AutoTraderBot::onCooldown(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = last_trade_ts_.find(symbol);
    double last = it == last_trade_ts_.end() ? 0.0 : it->second;
    return (nowTs() - last) < effectiveCooldown();
}

void AutoTraderBot::markTraded(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    last_trade_ts_[symbol] = nowTs();
}

int AutoTraderBot::openPositionCount() {
    int n = 0;
    for (auto& [sym, pos] : broker_->acct().positions) if (pos.shares > 0) ++n;
    return n;
}

double AutoTraderBot::effectiveCooldown() const {
    return tuner.current().cooldown_sec * (1.0 - 0.8 * aggressiveness);
}
double AutoTraderBot::swingBufferPct() const {
    return tuner.current().buffer_pct * (1.0 - 0.5 * aggressiveness);
}
double AutoTraderBot::effectiveMomentumGuard() const {
    return tuner.current().momentum_guard_pct;
}
int AutoTraderBot::minBuySentiment() const {
    return aggressiveness < 0.6 ? 0 : -3;
}

bool AutoTraderBot::needsResearch(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = last_research_ts_.find(symbol);
    double last = it == last_research_ts_.end() ? 0.0 : it->second;
    return (nowTs() - last) >= research_sec;
}

void AutoTraderBot::research(const std::string& symbol) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        last_research_ts_[symbol] = nowTs();
    }
    std::thread([this, symbol]() {
        std::vector<NewsItem> items;
        try {
            items = market_.news(symbol, 10);
        } catch (const std::exception& e) {
            note("RESEARCH " + symbol + ": news lookup failed (" +
                 e.what() + ")");
            return;
        }
        scoreHeadlines(symbol, items);
    }).detach();
}

void AutoTraderBot::scoreHeadlines(const std::string& symbol,
                                   const std::vector<NewsItem>& items) {
    int delta = 0;
    std::string hitHeadline;
    int newCount = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto& seen = seen_headlines_[symbol];
        for (auto& it : items) {
            if (seen.count(it.title)) continue;
            seen.insert(it.title);
            ++newCount;
            int s = scoreTitle(toLower(it.title));
            if (s != 0 && hitHeadline.empty()) hitHeadline = it.title;
            delta += s;
        }
        if (seen.size() > 300) {
            std::set<std::string> trimmed;
            int skip = static_cast<int>(seen.size()) - 200;
            int i = 0;
            for (auto& t : seen) { if (i++ >= skip) trimmed.insert(t); }
            seen = trimmed;
        }
    }

    if (newCount == 0) {
        int score;
        { std::lock_guard<std::mutex> lk(mu_); score = sentiment_score_[symbol]; }
        note("RESEARCH " + symbol + ": no new headlines (cached " +
             std::to_string(items.size()) + "), sentiment unchanged (" +
             (score >= 0 ? "+" : "") + std::to_string(score) + ")");
        return;
    }

    int score;
    {
        std::lock_guard<std::mutex> lk(mu_);
        score = sentiment_score_[symbol] + delta;
        sentiment_score_[symbol] = score;
        if (!hitHeadline.empty()) sentiment_headline_[symbol] = hitHeadline;
    }
    std::string verdict = score > 0 ? "bullish" : score < 0 ? "bearish" : "neutral";
    std::string msg = "RESEARCH " + symbol + ": " + std::to_string(newCount) +
        " new headline(s), sentiment " + verdict + " (" +
        (score >= 0 ? "+" : "") + std::to_string(score) + ")";
    if (!hitHeadline.empty()) msg += " \xE2\x80\x94 \"" + hitHeadline + "\"";
    note(msg);
}

void AutoTraderBot::recordPrice(const std::string& symbol, double price,
                                double source_ts) {
    std::lock_guard<std::mutex> lk(mu_);
    if (source_ts > 0.0) {
        auto it = last_recorded_source_ts_.find(symbol);
        if (it != last_recorded_source_ts_.end() && source_ts <= it->second) return;
        last_recorded_source_ts_[symbol] = source_ts;
    }
    auto& hist = price_history_[symbol];
    double now = nowTs();
    hist.emplace_back(now, price);
    double cutoff = now - swing_window_sec - 30;
    while (!hist.empty() && hist.front().first < cutoff) hist.pop_front();
}

std::vector<double> AutoTraderBot::windowedPrices(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<double> out;
    auto it = price_history_.find(symbol);
    if (it == price_history_.end()) return out;
    double cutoff = nowTs() - swing_window_sec;
    for (auto& [ts, p] : it->second) if (ts >= cutoff) out.push_back(p);
    return out;
}

// Minimum distinct samples required before swing/120s stats are trusted.
// Remote Alpaca evaluation runs every 0.5s, but the provider anchor only
// changes roughly every 15s; counting duplicate anchors made three samples
// arrive in 1.5s and treated the current price as a valid low. Five distinct
// quotes gives the low/high/average a real warm-up window before an entry.
constexpr size_t kMinSwingSamples = 5;

bool AutoTraderBot::swingRange(const std::string& symbol, double& low, double& high) {
    auto window = windowedPrices(symbol);
    if (window.size() < kMinSwingSamples) return false;
    auto mm = std::minmax_element(window.begin(), window.end());
    low = *mm.first;
    high = *mm.second;
    return true;
}

bool AutoTraderBot::swingAverage(const std::string& symbol, double& avg) {
    auto window = windowedPrices(symbol);
    if (window.size() < kMinSwingSamples) return false;
    double sum = 0;
    for (double p : window) sum += p;
    avg = sum / window.size();
    return true;
}

const AutoTraderBot::SwingSnapshot& AutoTraderBot::cachedSwingSnapshot(const std::string& symbol) {
    double now = nowTs();
    SwingSnapshot& snap = swing_snapshot_[symbol]; // default-constructed (computed_ts=0) on first use -- always stale
    if (now - snap.computed_ts < kSwingRefreshSec) return snap;

    double low = 0, high = 0, avg = 0;
    snap.has_range = swingRange(symbol, low, high);
    if (snap.has_range) { snap.low = low; snap.high = high; }
    snap.has_avg = swingAverage(symbol, avg);
    if (snap.has_avg) snap.avg = avg;
    snap.computed_ts = now;
    return snap;
}

AutoTraderBot::FlatTrendInfo AutoTraderBot::flatTrendSnapshot(const std::string& symbol) {
    double now = nowTs();
    FlatTrendInfo info;
    bool needsFetch = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        info = flat_trend_cache_[symbol]; // default-constructed (computed=false) on first use
        if (!info.computed || (now - info.computed_ts) >= kFlatTrendRefreshSec) {
            needsFetch = true;
            // Mark computed_ts now (even though the real fetch is
            // async) so a stale/in-flight symbol doesn't spawn a new
            // fetch thread every single tick while the first one is
            // still running.
            flat_trend_cache_[symbol].computed_ts = now;
        }
    }
    if (!needsFetch) return info;

    std::thread([this, symbol]() {
        std::vector<Bar> bars;
        try {
            bars = market_.history_bars(symbol, "5d", "1d");
        } catch (...) {
            return; // leave the cache as-is, retry on the next refresh window
        }
        if (bars.size() < 3) return; // not enough real days to judge a 5-day trend

        double firstOpen = bars.front().o;
        double lastClose = bars.back().c;
        double netPct = firstOpen != 0 ? (lastClose - firstOpen) / firstOpen * 100.0 : 0.0;
        bool isFlat = std::abs(netPct) <= kFlatTrendMaxNetPct;

        // A "recurring" high is a price level (rounded to the cent)
        // that appears as the day's high on more than one of the last
        // 5 days -- a level the stock has demonstrably revisited, not
        // just today's single best print, which is the whole point of
        // waiting up to 28h for it to come back around again.
        double recurringHigh = 0.0;
        if (isFlat) {
            std::map<double, int> highCounts;
            for (auto& b : bars) {
                double rounded = std::round(b.h * 100.0) / 100.0;
                highCounts[rounded]++;
            }
            for (auto& [price, count] : highCounts) {
                if (count >= 2 && price > recurringHigh) recurringHigh = price;
            }
        }

        std::lock_guard<std::mutex> lk(mu_);
        FlatTrendInfo& cached = flat_trend_cache_[symbol];
        cached.computed = true;
        cached.is_flat = isFlat;
        cached.recurring_high = recurringHigh;
        cached.computed_ts = nowTs();
    }).detach();

    return info;
}

double AutoTraderBot::recentMomentumPct(const std::string& symbol, double lookback_sec) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = price_history_.find(symbol);
    if (it == price_history_.end() || it->second.size() < 2) return 0.0;
    double cutoff = nowTs() - lookback_sec;
    std::vector<double> recent;
    for (auto& [ts, p] : it->second) if (ts >= cutoff) recent.push_back(p);
    if (recent.size() < 2 || recent.front() <= 0) return 0.0;
    return (recent.back() - recent.front()) / recent.front() * 100.0;
}

bool AutoTraderBot::recentRangeWindow(const std::string& symbol, double window_sec,
                                      double& low, double& high) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = price_history_.find(symbol);
    if (it == price_history_.end()) return false;
    double cutoff = nowTs() - window_sec;
    std::vector<double> recent;
    for (auto& [ts, p] : it->second) if (ts >= cutoff) recent.push_back(p);
    if (recent.size() < kMinSwingSamples) return false;
    auto mm = std::minmax_element(recent.begin(), recent.end());
    low = *mm.first;
    high = *mm.second;
    return true;
}

bool AutoTraderBot::recentRange120s(const std::string& symbol, double& low, double& high) {
    return recentRangeWindow(symbol, 120.0, low, high);
}

void AutoTraderBot::maybeInstantBuyOnDip(const std::string& symbol, double live_price) {
    Order* existing = nullptr;
    if (!standingAutobotOrder(symbol, "BUY", existing)) return; // scoped to symbols with an open buy order only

    // Already converted -- standingAutobotOrder() matches ANY open
    // autobot BUY order, including the very order this function
    // places, so without this check it kept re-matching its own
    // replacement every tick and cancel-replacing it again (and again,
    // forever), producing a stream of duplicate "trades" at
    // effectively the same price instead of a single one-time
    // conversion. A real order placed by this function stays tagged
    // this way permanently (nothing re-tags it to "lowball" later),
    // so once converted it's simply left alone for good.
    if (existing->note.find("instant buy on dip") != std::string::npos) return;

    if (live_price > existing->limit_price) return; // dip hasn't actually reached the standing order's limit yet

    double low30 = existing->limit_price, high30 = 0.0;
    if (recentRangeWindow(symbol, 30.0, low30, high30)) {
        // A price that was seen earlier in the window cannot be filled
        // retroactively. Keep that low as the target, but make the new
        // limit marketable against the CURRENT ask, never above the
        // original cap. This preserves the cap while avoiding a new
        // order that is immediately placed below the ask and waits again.
    }
    double fillPrice = std::min(existing->limit_price,
                                std::max(low30, live_price));
    fillPrice = std::min(existing->limit_price,
                         std::round(fillPrice * 100.0) / 100.0);
    int shares = existing->shares;
    // Captured BEFORE cancel()/submitLimit() below -- submitLimit()
    // does a.orders.push_back(), which can reallocate the vector and
    // invalidate every Order* any caller is still holding into it,
    // including this one. Reading existing->limit_price in the log
    // message AFTER that call was a real use-after-free (confirmed
    // live: a segfault at a suspiciously small address, the classic
    // signature of a dangling-pointer-plus-member-offset dereference).
    double originalCap = existing->limit_price;

    try {
        broker_->cancel(existing->id);
        broker_->submitLimit(symbol, "BUY", shares, fillPrice, "",
                            "autobot (instant buy on dip)");
        markTraded(symbol);
        char buf[200];
        std::snprintf(buf, sizeof(buf),
            "INSTANT BUY %d %s @ $%.2f (30s low $%.2f, current ask $%.2f, cap $%.2f)",
            shares, symbol.c_str(), fillPrice, low30, live_price, originalCap);
        note(buf);
    } catch (const std::exception& e) {
        note("INSTANT BUY failed " + symbol + ": " + e.what());
    }
}

void AutoTraderBot::maybeInstantSellOnRise(const std::string& symbol, double live_price) {
    Order* existing = nullptr;
    if (!standingAutobotOrder(symbol, "SELL", existing)) return; // scoped to symbols with an open SELL order only, not held positions

    // Already converted -- same reasoning as maybeInstantBuyOnDip:
    // standingAutobotOrder() matches ANY open autobot SELL order,
    // including this function's own replacement, so without this
    // check it would re-trigger on itself every tick.
    if (existing->note.find("instant sell on rise") != std::string::npos) return;

    if (live_price < existing->limit_price) return; // rise hasn't actually reached the standing order's limit yet

    double low30 = 0.0, high30 = existing->limit_price;
    if (recentRangeWindow(symbol, 30.0, low30, high30)) {
        // As on the buy side, a prior high is not executable now. Use the
        // current bid when it is below that high, while never accepting
        // less than the original sell limit.
    }
    double fillPrice = std::max(existing->limit_price,
                                std::min(high30, live_price));
    fillPrice = std::max(existing->limit_price,
                         std::round(fillPrice * 100.0) / 100.0);
    int shares = existing->shares;
    // Same use-after-free fix as maybeInstantBuyOnDip -- captured
    // before cancel()/submitLimit() can reallocate a.orders and
    // invalidate this pointer.
    double originalLimit = existing->limit_price;

    try {
        broker_->cancel(existing->id);
        broker_->submitLimit(symbol, "SELL", shares, fillPrice, "",
                            "autobot (instant sell on rise)");
        markTraded(symbol);
        char buf[200];
        std::snprintf(buf, sizeof(buf),
            "INSTANT SELL %d %s @ $%.2f (highest in last 30s, live $%.2f reached limit $%.2f)",
            shares, symbol.c_str(), fillPrice, live_price, originalLimit);
        note(buf);
    } catch (const std::exception& e) {
        note("INSTANT SELL failed " + symbol + ": " + e.what());
    }
}

bool AutoTraderBot::fastDropDetected(const std::string& symbol, double live_price,
                                     int shares, double& dropDollars) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = price_history_.find(symbol);
    if (it == price_history_.end()) return false;
    double cutoff = nowTs() - fast_drop_window_sec;
    double worstPriceInWindow = live_price;
    for (auto& [ts, p] : it->second) {
        if (ts < cutoff) continue;
        worstPriceInWindow = std::max(worstPriceInWindow, p);
    }
    dropDollars = (worstPriceInWindow - live_price) * shares;
    return dropDollars >= fast_drop_dollars;
}

bool AutoTraderBot::needsWeeklyRefresh(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = weekly_trend_ts_.find(symbol);
    double ts = it == weekly_trend_ts_.end() ? 0.0 : it->second;
    return (nowTs() - ts) >= 6 * 3600.0;
}

void AutoTraderBot::maybeRefreshWeeklyTrend(const std::string& symbol) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (weekly_fetching_.count(symbol)) return;
    }
    if (!needsWeeklyRefresh(symbol)) return;
    { std::lock_guard<std::mutex> lk(mu_); weekly_fetching_.insert(symbol); }

    std::thread([this, symbol]() {
        std::vector<double> closes;
        try {
            closes = market_.weekly_bars(symbol, 20);
        } catch (const std::exception& e) {
            note("WEEKLY " + symbol + ": lookup failed (" + e.what() + ")");
            std::lock_guard<std::mutex> lk(mu_);
            weekly_fetching_.erase(symbol);
            return;
        }
        if (closes.size() < 4) {
            std::lock_guard<std::mutex> lk(mu_);
            weekly_fetching_.erase(symbol);
            return;
        }
        double first = closes.front(), last = closes.back();
        double overall_pct = first != 0 ? (last - first) / first * 100.0 : 0.0;
        size_t half = closes.size() / 2;
        double firstHalfAvg = 0, secondHalfAvg = 0;
        for (size_t i = 0; i < half; ++i) firstHalfAvg += closes[i];
        firstHalfAvg /= half;
        for (size_t i = half; i < closes.size(); ++i) secondHalfAvg += closes[i];
        secondHalfAvg /= (closes.size() - half);
        double drift_pct = firstHalfAvg != 0
            ? (secondHalfAvg - firstHalfAvg) / firstHalfAvg * 100.0 : 0.0;

        std::string trend;
        if (overall_pct > 3 && drift_pct > 0) trend = "up";
        else if (overall_pct < -3 && drift_pct < 0) trend = "down";
        else trend = "flat";

        {
            std::lock_guard<std::mutex> lk(mu_);
            weekly_trend_[symbol] = trend;
            weekly_trend_ts_[symbol] = nowTs();
            weekly_fetching_.erase(symbol);
        }
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%+.1f", overall_pct);
        note("WEEKLY " + symbol + ": " + std::to_string(closes.size()) +
             "wk trend " + trend + " (" + buf + "% over the period)");
    }).detach();
}

std::string AutoTraderBot::weeklyTrendFor(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = weekly_trend_.find(symbol);
    return it == weekly_trend_.end() ? "" : it->second; // "" = unknown yet
}

bool AutoTraderBot::needsYearlyRefresh(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = yearly_trend_ts_.find(symbol);
    double ts = it == yearly_trend_ts_.end() ? 0.0 : it->second;
    return (nowTs() - ts) >= 6 * 3600.0; // same 6h cadence as the weekly refresh
}

void AutoTraderBot::maybeRefreshYearlyTrend(const std::string& symbol) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (yearly_fetching_.count(symbol)) return;
    }
    if (!needsYearlyRefresh(symbol)) return;
    { std::lock_guard<std::mutex> lk(mu_); yearly_fetching_.insert(symbol); }

    std::thread([this, symbol]() {
        std::vector<Bar> bars;
        try {
            bars = market_.history_bars(symbol, "1y", "1wk");
        } catch (const std::exception& e) {
            note("YEARLY " + symbol + ": lookup failed (" + e.what() + ")");
            std::lock_guard<std::mutex> lk(mu_);
            yearly_fetching_.erase(symbol);
            return;
        }
        if (bars.size() < 8) {
            std::lock_guard<std::mutex> lk(mu_);
            yearly_fetching_.erase(symbol);
            return;
        }

        std::vector<double> closes;
        closes.reserve(bars.size());
        for (auto& b : bars) closes.push_back(b.c);

        double first = closes.front(), last = closes.back();
        double overall_pct = first != 0 ? (last - first) / first * 100.0 : 0.0;
        size_t half = closes.size() / 2;
        double firstHalfAvg = 0, secondHalfAvg = 0;
        for (size_t i = 0; i < half; ++i) firstHalfAvg += closes[i];
        firstHalfAvg /= half;
        for (size_t i = half; i < closes.size(); ++i) secondHalfAvg += closes[i];
        secondHalfAvg /= (closes.size() - half);
        double drift_pct = firstHalfAvg != 0
            ? (secondHalfAvg - firstHalfAvg) / firstHalfAvg * 100.0 : 0.0;

        std::string trend;
        if (overall_pct > 3 && drift_pct > 0) trend = "up";
        else if (overall_pct < -3 && drift_pct < 0) trend = "down";
        else trend = "flat";

        // "Hiked up then crashed at the end" check: a running peak that
        // later gave back 10%+ isn't a clean sustained climb, even if
        // the overall first-to-last move still reads "up" -- this is
        // what disqualifies an uptrend from confirmedUptrend() despite
        // trend == "up" above.
        bool hadBigDip = false;
        double peak = closes.front();
        for (double c : closes) {
            peak = std::max(peak, c);
            if (peak > 0 && (peak - c) / peak * 100.0 >= 10.0) { hadBigDip = true; break; }
        }

        {
            std::lock_guard<std::mutex> lk(mu_);
            yearly_trend_[symbol] = trend;
            yearly_trend_ts_[symbol] = nowTs();
            yearly_had_big_dip_[symbol] = hadBigDip;
            yearly_fetching_.erase(symbol);
        }
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%+.1f", overall_pct);
        note("YEARLY " + symbol + ": 1yr trend " + trend + " (" + buf + "% over the period)" +
             (hadBigDip ? ", dipped 10%+ off its peak somewhere in that history" : ""));
    }).detach();
}

std::string AutoTraderBot::yearlyTrendFor(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = yearly_trend_.find(symbol);
    return it == yearly_trend_.end() ? "" : it->second; // "" = unknown yet
}

bool AutoTraderBot::confirmedUptrend(const std::string& symbol) {
    std::string weekly = weeklyTrendFor(symbol);
    std::string yearly = yearlyTrendFor(symbol);
    if (weekly != "up" || yearly != "up") return false;
    std::lock_guard<std::mutex> lk(mu_);
    auto it = yearly_had_big_dip_.find(symbol);
    return it == yearly_had_big_dip_.end() || !it->second;
}

bool AutoTraderBot::confirmedDowntrend(const std::string& symbol) {
    // Originally required 20wk AND 1yr to both agree before allowing a
    // buy at all -- loosened per direct feedback (AMZN: a plain 20wk-
    // down reading was blocking a buy on what otherwise looked like a
    // healthy, tradeable swing-range dip). A 20wk downtrend alone is
    // now enough on its own to use the lowball-buy + 1%-sell-target
    // behavior; 1yr agreeing is no longer required.
    return weeklyTrendFor(symbol) == "down";
}

void AutoTraderBot::maybeLogStatus(const std::string& symbol, const std::string& msg) {
    double last;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = last_status_ts_.find(symbol);
        last = it == last_status_ts_.end() ? 0.0 : it->second;
        if ((nowTs() - last) < status_interval_sec_) return;
        last_status_ts_[symbol] = nowTs();
    }
    note("STATUS " + symbol + ": " + msg);
    // Every evaluate()-reached early-return already calls this with the
    // reason it's not acting -- doubling it as a display-only Hold
    // signal means every open symbol's tab shows the bot's current read
    // (why it's idle), not just "No signals submitted yet" for symbols
    // with no active buy/sell candidate. See DecisionManager::
    // submitHoldForDisplay()'s comment for why this bypasses decide().
    decisions_.submitHoldForDisplay(symbol, name(), msg);
}

bool AutoTraderBot::standingAutobotOrder(const std::string& symbol,
                                         const std::string& side, Order*& out) {
    for (auto& o : broker_->acct().orders) {
        // SUBMITTING included alongside OPEN: AlpacaBroker places
        // orders asynchronously (see AlpacaBroker.h) -- a freshly
        // submitted order sits at SUBMITTING for however long the
        // background thread takes to hear back from Alpaca, which can
        // be several bot ticks (every 0.5s). Matching only OPEN meant
        // every tick during that window saw "no standing order" and
        // placed ANOTHER one, duplicating trades for any remote
        // broker (PaperBroker never showed this since its orders go
        // OPEN synchronously/instantly).
        if (o.symbol == symbol && o.side == side && o.limit_price > 0.0 &&
            (o.status == "OPEN" || o.status == "SUBMITTING") &&
            o.note.rfind("autobot", 0) == 0) {
            out = &o;
            return true;
        }
    }
    return false;
}

void AutoTraderBot::trackFills(const std::string& symbol) {
    Position pos = broker_->position(symbol);
    bool wasOpen;
    {
        std::lock_guard<std::mutex> lk(mu_);
        wasOpen = open_trade_ts_.count(symbol) > 0;
    }

    if (pos.shares > 0 && !wasOpen) {
        std::lock_guard<std::mutex> lk(mu_);
        open_trade_ts_[symbol] = nowTs();
        open_trade_peak_[symbol] = pos.avg_price;
    } else if (pos.shares == 0 && wasOpen) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            open_trade_ts_.erase(symbol);
            open_trade_peak_.erase(symbol);
        }
        Order* lastSell = nullptr;
        for (auto& o : broker_->acct().orders) {
            if (o.symbol == symbol && o.side == "SELL" && o.status == "FILLED" &&
                o.note.rfind("autobot", 0) == 0) {
                lastSell = &o; // orders vector is append-only -> last match is latest
            }
        }
        if (lastSell) {
            tuner.recordTrade(lastSell->pnl);
            risk_.recordRealizedPnl(lastSell->pnl);
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%+.2f", lastSell->pnl);
            note(std::string("GA: credited ") + buf + " to genome (" +
                 tuner.summary() + ")");
            if (risk_.killSwitchActive()) {
                char kbuf[160];
                std::snprintf(kbuf, sizeof(kbuf),
                    "RISK: daily loss limit crossed (today's P/L $%.2f) \xE2\x80\x94 "
                    "no new entries until reset", risk_.todayRealizedPnl());
                note(kbuf);
            }
        }
    }
}

void AutoTraderBot::buyLow(const std::string& symbol, double live_price,
                           double swing_avg, int sentiment, double swing_low_5min,
                           double swing_high, bool have_high) {
    double low120, high120;
    bool have120 = recentRange120s(symbol, low120, high120);

    // Lowball target: aim directly at the actual lowest real print
    // seen in the last 5 minutes (never below it -- that would be
    // resting an order against a price that was never reached). This
    // replaces an earlier version that only used the swing-average-
    // derived cap (swing_avg * (1 - buffer)) as the target and treated
    // the 5min low purely as a floor that cap rarely needed, which in
    // practice left the buy price sitting near the average/high end
    // of the range instead of near the real low -- "highballing" the
    // lowball. If a standing buy order for this symbol has gone
    // unfilled for 300s at the 5min-low target, relax to the
    // (necessarily higher, more reachable) 120s low instead, so a
    // stale order isn't left resting forever against a price the
    // market has since moved away from.
    bool useRelaxedFloor = false;
    {
        Order* standing = nullptr;
        if (standingAutobotOrder(symbol, "BUY", standing) &&
            nowTs() - standing->created_ts >= 300.0) {
            useRelaxedFloor = true;
        }
    }
    double target = 0.0;
    if (useRelaxedFloor && have120) {
        target = low120;
    } else if (swing_low_5min > 0) {
        target = swing_low_5min;
    } else {
        // No 5min low available yet (still warming up) -- fall back
        // to the swing-average-derived cap, the only statistic on
        // hand.
        target = swing_avg * (1.0 - swingBufferPct());
    }
    double cap = std::round(target * 100.0) / 100.0;

    // Penny-chase: a resting BUY that hasn't filled gets nudged up a
    // cent at a time every kBuyNudgeIntervalSec, instead of sitting
    // unreachable for a full 300s before the much-bigger jump to the
    // 120s low above. Capped at the current 5-min high (or 120s high
    // if that's the only range known) so repeated nudges can never
    // compound into an overpay -- "adjust the order to buy for a penny
    // more each time" without ever chasing past the real recent range.
    if (!useRelaxedFloor) {
        Order* standing = nullptr;
        if (standingAutobotOrder(symbol, "BUY", standing)) {
            double lastNudge;
            {
                std::lock_guard<std::mutex> lk(mu_);
                auto it = last_buy_nudge_ts_.find(symbol);
                lastNudge = it != last_buy_nudge_ts_.end() ? it->second : standing->created_ts;
            }
            double now = nowTs();
            if (now - lastNudge >= kBuyNudgeIntervalSec &&
                standing->limit_price >= cap - 0.001) {
                double nudged = standing->limit_price + kBuyNudgeStepDollars;
                double ceiling = have_high ? swing_high : (have120 ? high120 : nudged);
                if (nudged <= ceiling) {
                    cap = std::round(nudged * 100.0) / 100.0;
                    std::lock_guard<std::mutex> lk(mu_);
                    last_buy_nudge_ts_[symbol] = now;
                }
            }
        }
    }

    // Reachability guard: cap should land at or just above the 120s
    // low (the GA buffer/relaxation above already keeps it there in
    // normal operation) -- this only catches a cap resting
    // meaningfully below the 120s low, which would mean the 5min-low
    // target is stale/unreachable rather than a real current dip. The
    // 0.1% tolerance absorbs ordinary averaging-lag noise between the
    // two statistics.
    if (have120 && cap < low120 * (1.0 - 0.001)) {
        char buf[200];
        std::snprintf(buf, sizeof(buf),
            "skipping buy: computed cap $%.2f is well below the last 120s "
            "low $%.2f \xE2\x80\x94 unreachable, not a real dip", cap, low120);
        maybeLogStatus(symbol, buf);
        return;
    }

    // Loss-guaranteed guard: sellHigh() will eventually rest its exit
    // at swing_high (see its own comment -- the real high itself, no
    // discount). If that's already at or below this buy's cap, the
    // position would open with literally nowhere to sell for a gain --
    // buying now would mean immediately needing a NEW high to form
    // first, which is a bet on a future move rather than "this is a
    // real swing-range entry." Only requires swing_high > cap (any
    // real positive spread), not a margin on top of that -- an earlier
    // version additionally required clearing swingBufferPct() of
    // headroom, but that's a GA-evolved ENTRY AGGRESSIVENESS knob
    // (tuned by past trade P/L), not a gate on whether a trade should
    // be allowed to happen at all; folding it into this guard meant a
    // conservative genome (small buffer_pct) could make this guard
    // reject almost every setup even when a perfectly real, if
    // narrow, profit opportunity existed.
    if (have_high) {
        // A low that is effectively equal to the recent average is not a
        // dip. Waiting for at least a modest discount prevents a cold or
        // flat quote window from buying the current market just because it
        // has accumulated the minimum sample count.
        constexpr double kMinEntryDiscountPct = 0.25;
        if (swing_avg > 0.0 && cap >= swing_avg * (1.0 - kMinEntryDiscountPct / 100.0)) {
            char buf[200];
            std::snprintf(buf, sizeof(buf),
                "skipping buy: low $%.2f is less than %.2f%% below average $%.2f",
                cap, kMinEntryDiscountPct, swing_avg);
            maybeLogStatus(symbol, buf);
            return;
        }
        if (swing_high <= cap) {
            char buf[200];
            std::snprintf(buf, sizeof(buf),
                "skipping buy: swing high $%.2f is at or below cap $%.2f "
                "\xE2\x80\x94 no room to sell for a gain", swing_high, cap);
            maybeLogStatus(symbol, buf);
            return;
        }
    }

    int shares = static_cast<int>(trade_dollars / cap);
    if (shares <= 0) return;
    double cost = shares * cap;

    double committed = 0;
    for (auto& o : broker_->acct().orders) {
        // SUBMITTING included alongside OPEN -- see
        // standingAutobotOrder's comment: an async broker's
        // just-placed order reserves cash before Alpaca has
        // confirmed it, so excluding SUBMITTING here would let a
        // second order double-commit cash the first one already
        // claimed.
        if ((o.status == "OPEN" || o.status == "SUBMITTING") && o.side == "BUY") {
            committed += o.limit_price * o.shares;
        }
    }
    if (!RiskManager::hasSufficientCash(cost, committed, broker_->acct().cash)) {
        char buf[220];
        std::snprintf(buf, sizeof(buf),
            "skipping buy: would need $%.2f ($%.2f already reserved), have $%.2f",
            cost, committed, broker_->acct().cash);
        maybeLogStatus(symbol, buf);
        return;
    }

    // Drift tolerance widened 0.5% -> 2% (here and the three other
    // standing-order drift checks below in sellHigh/consumeDecision/
    // sellAll) -- confirmed live against DIS's real order history: the
    // resting buy kept getting cancelled and replaced over ~1-cent
    // moves every ~60s swing refresh, never surviving long enough to
    // actually fill even though the dip was real. 2% is still tight
    // enough to reprice on a genuinely meaningful move, loose enough
    // to stop interrupting fills over routine noise.
    Order* existing = nullptr;
    if (standingAutobotOrder(symbol, "BUY", existing)) {
        double drift = std::abs(cap - existing->limit_price) / existing->limit_price;
        if (drift < 0.02) return;
    }

    // Strategy-level checks passed — emit the signal for the
    // DecisionManager to weigh (today: the only strategy registered,
    // so it passes through, but the seam is real) rather than placing
    // the order directly.
    double distance_pct = (swing_avg - cap) / swing_avg * 100.0;
    double momentum = recentMomentumPct(symbol);
    std::string weekly = weeklyTrendFor(symbol);

    StrategySignal sig;
    sig.strategy_name = name();
    sig.symbol = symbol;
    sig.action = SignalAction::Buy;
    sig.target_price = cap;
    sig.shares = shares;
    sig.confidence = StrategySignal::confidenceFromInputs(
        distance_pct, sentiment, momentum, weekly == "up");
    char reasonBuf[200];
    std::snprintf(reasonBuf, sizeof(reasonBuf),
        "lowball @ $%.2f (5min avg $%.2f, sentiment %+d)",
        cap, swing_avg, sentiment);
    sig.reason = reasonBuf;
    decisions_.submit(sig);
}

void AutoTraderBot::sellHigh(const std::string& symbol, Position pos, double swing_high) {
    // Sell target is the real high itself, not a discount off it --
    // the buffer approach rested the order slightly below the actual
    // high, which meant the price could "touch" the displayed swing
    // high on the chart while the resting order (priced a hair lower)
    // should have filled, yet reports of "the sell price is often met
    // but doesn't fill" suggest something is still off even above
    // that price; using the high verbatim removes one source of
    // ambiguity between "what the UI shows as the target" and "what
    // price Alpaca is actually matching against." Once a position has
    // just crossed 300s old, switch to the shorter 120s high instead
    // of the 5-min high -- a fresher, more reachable target for a
    // trade that's been open a while, mirroring the buy side's 120s
    // fallback after its own patience window.
    double target = swing_high;
    double tradeAge = 0.0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = open_trade_ts_.find(symbol);
        if (it != open_trade_ts_.end()) tradeAge = nowTs() - it->second;
    }
    if (tradeAge >= min_loss_exit_age_sec) {
        double low120, high120;
        if (recentRange120s(symbol, low120, high120)) target = high120;
    }
    target = std::round(target * 100.0) / 100.0;
    if (target <= pos.avg_price) return; // profit-lock/300s-rule handle losses

    Order* existing = nullptr;
    if (standingAutobotOrder(symbol, "SELL", existing)) {
        double drift = std::abs(target - existing->limit_price) / existing->limit_price;
        if (drift < 0.02) return;
    }

    double distance_pct = (target - pos.avg_price) / pos.avg_price * 100.0;
    int sentiment;
    { std::lock_guard<std::mutex> lk(mu_); sentiment = sentiment_score_[symbol]; }
    double momentum = recentMomentumPct(symbol);
    std::string weekly = weeklyTrendFor(symbol);

    StrategySignal sig;
    sig.strategy_name = name();
    sig.symbol = symbol;
    sig.action = SignalAction::Sell;
    sig.target_price = target;
    sig.shares = pos.shares;
    sig.confidence = StrategySignal::confidenceFromInputs(
        distance_pct, sentiment, momentum, weekly == "down");
    char reasonBuf[160];
    std::snprintf(reasonBuf, sizeof(reasonBuf),
        "highball @ $%.2f (swing high $%.2f)", target, swing_high);
    sig.reason = reasonBuf;
    decisions_.submit(sig);
}

void AutoTraderBot::consumeDecision(const std::string& symbol, double live_price) {
    StrategySignal decision = decisions_.decide(symbol);
    if (decision.action == SignalAction::Hold) return;

    const char* side = decision.action == SignalAction::Buy ? "BUY" : "SELL";
    const char* noteTag = decision.action == SignalAction::Buy
        ? "autobot (lowball)" : "autobot (highball)";

    // Phase 8 account-wide risk gates. Exits (SELL) still go through
    // the kill switch and rate limiter -- a halted account shouldn't
    // place NEW entries, but a position already open should still be
    // closeable -- except the kill switch itself, which the roadmap's
    // "kill switch" framing implies should stop ALL new order
    // placement, buy or sell, until manually reset; getting stuck
    // holding a position is still safer than a runaway order loop
    // during whatever triggered the daily loss limit.
    if (risk_.killSwitchActive()) {
        maybeLogStatus(symbol, "RISK: kill switch active, no orders placed");
        return;
    }
    if (decision.action == SignalAction::Buy) {
        double existingValue = 0;
        {
            Position pos = broker_->position(symbol);
            existingValue = pos.shares * pos.avg_price;
        }
        double cost = decision.shares * decision.target_price;
        double equity = broker_->equity(std::map<std::string, double>{{symbol, decision.target_price}});
        if (risk_.exceedsSymbolExposure(existingValue, cost, equity)) {
            maybeLogStatus(symbol, "RISK: would exceed max per-symbol exposure, skipping buy");
            return;
        }
    }
    if (risk_.isDuplicateOrder(symbol, side, decision.target_price)) {
        return; // identical order already placed moments ago -- no log spam
    }
    if (!risk_.allowTrade()) {
        maybeLogStatus(symbol, "RISK: trade rate limit reached, skipping this order");
        return;
    }

    Order* existing = nullptr;
    if (standingAutobotOrder(symbol, side, existing)) {
        double drift = std::abs(decision.target_price - existing->limit_price) /
                      existing->limit_price;
        if (drift < 0.02) return; // close enough, don't re-place

        // Don't cancel-and-reprice an order that's already fillable
        // against the current live price -- repricing races the
        // broker's own matching/fill (Alpaca is async and polled
        // every 5s; see AlpacaBroker/UiApp::pollRemoteBrokerInBackground),
        // and cancellation requests tend to land faster than a brief
        // price touch turns into a confirmed fill, so the order gets
        // pulled out from under a fill that was already happening.
        // Let a standing order that's live-matched sit through at
        // least one more tick before considering it worth repricing.
        bool alreadyFillable = side == std::string("BUY")
            ? live_price <= existing->limit_price
            : live_price >= existing->limit_price;
        if (alreadyFillable) return;

        broker_->cancel(existing->id);
    }

    try {
        broker_->submitLimit(symbol, side, decision.shares, decision.target_price,
                           "", noteTag);
        risk_.recordOrderPlacement(symbol, side, decision.target_price);
        markTraded(symbol);
        char buf[256];
        std::snprintf(buf, sizeof(buf),
            "%s %d %s limit @ $%.2f (confidence %.0f) \xE2\x80\x94 %s",
            side, decision.shares, symbol.c_str(), decision.target_price,
            decision.confidence, decision.reason.c_str());
        note(buf);
    } catch (const std::exception& e) {
        note(std::string(side) + " failed " + symbol + ": " + e.what());
    }
}

void AutoTraderBot::sellAll(const std::string& symbol, double price, Position pos,
                            const std::string& reason) {
    // Every profit-lock/trend-reversal/TP/panic check re-triggers
    // this every tick (0.5s) while its condition stays true -- which
    // it will, since the position hasn't actually sold yet. Without
    // this guard, a standing order already resting at essentially the
    // current price got cancelled and replaced on every single tick
    // (confirmed against Alpaca's real order history: SELL orders
    // cancelled 400-500ms after being placed, far faster than any
    // genuine market-driven reprice), so it never survived long
    // enough to actually fill -- the exact reported symptom of "big
    // unrealized profit, bot logs a SELL every tick, nothing closes."
    // Mirrors consumeDecision()'s already-fillable check.
    // A forced exit must actually get out of the position on a remote
    // broker. A limit at the last trade can sit forever when the real bid
    // is lower (especially for a thin name such as VEEA). Alpaca already
    // exposes a true market-sell path for this exact safety case.
    if (auto* alpaca = dynamic_cast<AlpacaBroker*>(broker_)) {
        // Market orders have limit_price == 0 and are intentionally not
        // returned by standingAutobotOrder(). Find an active forced market
        // order explicitly so the next 0.5s tick does not submit another
        // one while the previous async request is pending.
        for (auto& o : broker_->acct().orders) {
            if (o.symbol == symbol && o.side == "SELL" &&
                (o.status == "OPEN" || o.status == "SUBMITTING") &&
                o.note.find("forced market sell") != std::string::npos) {
                return;
            }
        }

        // AlpacaBroker::submitMarket() itself now queries Alpaca's real
        // position directly before every SELL (see its
        // fetchRealHeldShares() comment) rather than trusting any local
        // mirror or timer, which supersedes the timer-based cooldown
        // this function used to keep here as its own backstop -- that
        // cooldown could silently block a legitimate retry for up to 8s
        // with zero log trace if the first attempt had failed for any
        // reason, which is exactly the kind of "it should have sold but
        // nothing happened" report that's undiagnosable after the fact.
        Order* existing = nullptr;
        if (standingAutobotOrder(symbol, "SELL", existing)) {
            broker_->cancel(existing->id);
        }
        broker_->cancelAutobotOrders(symbol);
        try {
            alpaca->submitMarketSell(
                symbol, pos.shares, "autobot (forced market sell: " + reason + ")");
            markTraded(symbol);
            char buf[180];
            std::snprintf(buf, sizeof(buf),
                         "MARKET SELL %d %s [forced: %s]",
                         pos.shares, symbol.c_str(), reason.c_str());
            note(buf);
            if (request_immediate_poll) request_immediate_poll();
        } catch (const std::exception& e) {
            note("MARKET SELL failed " + symbol + ": " + e.what());
        }
        return;
    }
    if (auto* alpacaV2 = dynamic_cast<AlpacaV2Broker*>(broker_)) {
        for (auto& o : broker_->acct().orders) {
            if (o.symbol == symbol && o.side == "SELL" &&
                (o.status == "OPEN" || o.status == "SUBMITTING") &&
                o.note.find("forced market sell") != std::string::npos) {
                return;
            }
        }
        Order* existing = nullptr;
        if (standingAutobotOrder(symbol, "SELL", existing)) {
            broker_->cancel(existing->id);
        }
        broker_->cancelAutobotOrders(symbol);
        try {
            alpacaV2->submitMarketSell(
                symbol, pos.shares, "autobot (forced market sell: " + reason + ")");
            markTraded(symbol);
            char buf[180];
            std::snprintf(buf, sizeof(buf),
                         "MARKET SELL %d %s [forced: %s]",
                         pos.shares, symbol.c_str(), reason.c_str());
            note(buf);
            if (request_immediate_poll) request_immediate_poll();
        } catch (const std::exception& e) {
            note("MARKET SELL failed " + symbol + ": " + e.what());
        }
        return;
    }

    // This is a FORCED exit (profit-lock, panic, aged-profit-take,
    // confirmed-downtrend, trend-reversal, etc.) -- it must actually
    // replace whatever sellHigh() already has resting, not defer to it.
    // The old drift-check here ("don't replace if the existing order is
    // already close to this price") was built for the non-forced
    // highball-repricing path and was silently swallowing every forced
    // exit on PaperBroker/BacktestBroker: a position often already has
    // a highball SELL resting within 2% of the current price (ordinary
    // swing-range noise), so profit-lock would enter this function,
    // find that guard satisfied, and do nothing -- "profit lock fired"
    // in the log but the position never actually closed. Confirmed
    // live: profit_lock_dollars lowered to $3, never triggered a real
    // exit on any of 6 open PaperBroker positions despite repeated
    // firing. Only the Alpaca branch above had its own true-market-sell
    // path that bypassed this; this mirrors that for every other
    // broker by unconditionally cancelling and replacing.
    Order* existing = nullptr;
    if (standingAutobotOrder(symbol, "SELL", existing)) {
        broker_->cancel(existing->id);
    }

    broker_->cancelAutobotOrders(symbol);
    try {
        broker_->submitLimit(symbol, "SELL", pos.shares, price, "",
                           "autobot (" + reason + ")");
        markTraded(symbol);
        char buf[160];
        std::snprintf(buf, sizeof(buf), "SELL %d %s @ $%.2f [%s]",
                     pos.shares, symbol.c_str(), price, reason.c_str());
        note(buf);
    } catch (const std::exception& e) {
        note("SELL failed " + symbol + ": " + e.what());
    }
}

AutoTraderBot::Snapshot AutoTraderBot::snapshot(const std::string& symbol) {
    Snapshot snap;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto sIt = sentiment_score_.find(symbol);
        if (sIt != sentiment_score_.end()) snap.sentiment = sIt->second;
        auto hIt = sentiment_headline_.find(symbol);
        if (hIt != sentiment_headline_.end()) snap.sentiment_headline = hIt->second;
        auto wIt = weekly_trend_.find(symbol);
        if (wIt != weekly_trend_.end()) snap.weekly_trend = wIt->second;
        auto tIt = open_trade_ts_.find(symbol);
        if (tIt != open_trade_ts_.end()) {
            snap.holding = true;
            snap.trade_age_sec = nowTs() - tIt->second;
        }
        auto pIt = open_trade_peak_.find(symbol);
        if (pIt != open_trade_peak_.end()) snap.trade_peak = pIt->second;
    }
    snap.has_swing = swingRange(symbol, snap.swing_low, snap.swing_high);
    double avg;
    if (swingAverage(symbol, avg)) snap.swing_avg = avg;
    snap.on_cooldown = onCooldown(symbol);
    return snap;
}

std::map<std::string, AutoTraderBot::SentimentCacheEntry> AutoTraderBot::sentimentCacheSnapshot() {
    std::lock_guard<std::mutex> lk(mu_);
    std::map<std::string, SentimentCacheEntry> out;
    for (auto& [symbol, score] : sentiment_score_) {
        SentimentCacheEntry& e = out[symbol];
        e.score = score;
        auto hIt = sentiment_headline_.find(symbol);
        if (hIt != sentiment_headline_.end()) e.headline = hIt->second;
        auto sIt = seen_headlines_.find(symbol);
        if (sIt != seen_headlines_.end()) e.seen_headlines = sIt->second;
    }
    // A symbol could have seen_headlines_ without ever actually scoring
    // (every headline scored 0/neutral) -- still worth persisting so
    // those articles aren't re-scored as "new" next run.
    for (auto& [symbol, seen] : seen_headlines_) {
        if (!out.count(symbol)) out[symbol].seen_headlines = seen;
    }
    return out;
}

void AutoTraderBot::restoreSentimentCache(const std::map<std::string, SentimentCacheEntry>& cache) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& [symbol, entry] : cache) {
        sentiment_score_[symbol] = entry.score;
        if (!entry.headline.empty()) sentiment_headline_[symbol] = entry.headline;
        seen_headlines_[symbol] = entry.seen_headlines;
    }
}

void AutoTraderBot::handleManualOverride(const std::string& symbol, double live_price, Position pos) {
    auto ov = overrides_->get(symbol);
    if (!ov) return; // caller already checked, but stay safe if it changed between the two calls

    if (pos.shares > 0) {
        // Holding -- maintain a resting SELL at the override price for
        // the full position, if one was set. No profit-lock/panic/TP
        // logic applies while an override is active: the user's fixed
        // price IS the exit plan.
        if (!ov->sell_price) return;
        double target = std::round(*ov->sell_price * 100.0) / 100.0;
        Order* existing = nullptr;
        if (standingAutobotOrder(symbol, "SELL", existing)) {
            if (live_price >= existing->limit_price) return; // already fillable -- let it sit
            if (std::abs(target - existing->limit_price) < 0.005) return;
            broker_->cancel(existing->id);
        }
        try {
            broker_->submitLimit(symbol, "SELL", pos.shares, target, "", "autobot (manual override)");
            char buf[160];
            std::snprintf(buf, sizeof(buf), "MANUAL OVERRIDE: SELL %d %s @ $%.2f (fixed)",
                         pos.shares, symbol.c_str(), target);
            note(buf);
        } catch (const std::exception& e) {
            note("MANUAL OVERRIDE SELL failed " + symbol + ": " + e.what());
        }
        return;
    }

    // Flat -- maintain a resting BUY at the override price, sized to
    // the override's own dollar amount (NOT trade_dollars -- "only
    // trade for the alloted amount" was explicit).
    if (!ov->buy_price || ov->dollars <= 0) return;
    double cap = std::round(*ov->buy_price * 100.0) / 100.0;
    int shares = static_cast<int>(ov->dollars / cap);
    if (shares <= 0) return;

    Order* existing = nullptr;
    if (standingAutobotOrder(symbol, "BUY", existing)) {
        if (live_price <= existing->limit_price) return; // already fillable -- let it sit
        if (std::abs(cap - existing->limit_price) < 0.005) return;
        broker_->cancel(existing->id);
    }
    double cost = shares * cap;
    if (cost > broker_->acct().cash) return; // insufficient cash -- quietly wait, same as normal buyLow
    try {
        broker_->submitLimit(symbol, "BUY", shares, cap, "", "autobot (manual override)");
        char buf[180];
        std::snprintf(buf, sizeof(buf), "MANUAL OVERRIDE: BUY %d %s @ $%.2f (fixed, $%.2f alloted)",
                     shares, symbol.c_str(), cap, ov->dollars);
        note(buf);
    } catch (const std::exception& e) {
        note("MANUAL OVERRIDE BUY failed " + symbol + ": " + e.what());
    }
}

void AutoTraderBot::evaluate(const std::string& symbol, double live_price) {
    if (!enabled || live_price <= 0) return;

    const bool remoteBroker = dynamic_cast<AlpacaBroker*>(broker_) != nullptr ||
                              dynamic_cast<AlpacaV2Broker*>(broker_) != nullptr;
    bool dataStale = market_cache_.isStale(symbol);

    // A remote broker must be evaluated against Alpaca's real last trade,
    // never the UI ticker's cosmetic random walk. When a usable quote is
    // available, buys use the ask and sells/mark-to-market use the bid so a
    // profit trigger cannot fire on a price at which a SELL cannot fill.
    Quote anchor;
    bool haveExecutableQuote = market_cache_.anchorQuote(symbol, anchor) &&
                               anchor.has_bid_ask &&
                               !anchor.bid_ask_estimated &&
                               anchor.bid > 0.0 && anchor.ask > 0.0;
    if (remoteBroker && anchor.price > 0.0) live_price = anchor.price;
    double buy_trigger_price = live_price;
    double sell_trigger_price = live_price;
    if (haveExecutableQuote) {
        buy_trigger_price = anchor.ask;
        sell_trigger_price = anchor.bid;
    } else if (remoteBroker && anchor.price > 0.0) {
        // A last trade is still useful for building the swing window, but it
        // is not safe enough to trigger an immediate conversion or a market
        // profit exit without a current executable bid/ask.
        buy_trigger_price = anchor.price;
        sell_trigger_price = anchor.price;
    }

    // Manual override replaces this bot's own decision for this
    // symbol entirely -- checked before any of the normal swing/
    // staleness/sentiment logic below, since a user-set fixed price
    // doesn't depend on any of that and should never be second-guessed
    // by it.
    if (overrides_) {
        auto ov = overrides_->get(symbol);
        if (ov) {
            handleManualOverride(symbol, live_price, broker_->position(symbol));
            return;
        }
    }

    // A forced market sell (panic/TP/trend-reversal exit, placed by
    // sellAll()) is strictly more urgent than any normal sell-side
    // decision and is intentionally invisible to standingAutobotOrder()
    // (market orders have limit_price == 0). Without this check,
    // sellHigh()/consumeDecision() below saw "no standing SELL order"
    // and stacked a competing LIMIT sell on top of it every tick, and
    // each side's own cancel/replace guard kept clobbering the other's
    // order -- confirmed live against Alpaca's order history for VEEA:
    // dozens of alternating limit/market cancel-replace cycles within
    // seconds, with neither ever surviving long enough to fill.
    for (auto& o : broker_->acct().orders) {
        if (o.symbol == symbol && o.side == "SELL" &&
            (o.status == "OPEN" || o.status == "SUBMITTING") &&
            o.note.find("forced market sell") != std::string::npos) {
            return;
        }
    }

    // Instant buy on dip: scoped to symbols that already have an open
    // BUY order resting (not a new-entry trigger) -- the moment live
    // price confirms the dip has reached that order's limit, convert
    // it to an immediate fill at the lowest price actually seen in
    // the last 30s instead of waiting for the broker's own book to
    // match the resting limit naturally.
    // Stale-cap-after-a-crash guard: a standing BUY resting far ABOVE
    // the real current ask (the opposite of the earlier AZO/PANW
    // gap-UP case) means the stock has genuinely crashed since the cap
    // was set -- confirmed live for IVA, which fell from ~$3.30 to
    // $0.45 (an 86% real drop per Alpaca's own bars) while a $2.97 cap
    // sat resting, miles from a now-crashed price. Left alone, that
    // stale high cap either never fills (harmless but useless) or
    // could fill unexpectedly badly if the market briefly spikes back
    // toward it. Cancel it outright so buyLow()'s normal cycle gets a
    // chance to recompute a fresh, much-lower cap off current prices
    // instead of leaving stale money committed to an old number.
    if (!dataStale && buy_trigger_price > 0) {
        Order* staleBuy = nullptr;
        if (standingAutobotOrder(symbol, "BUY", staleBuy) &&
            buy_trigger_price < staleBuy->limit_price * 0.90) { // real ask 10%+ below the resting cap
            char buf[200];
            std::snprintf(buf, sizeof(buf),
                "cancelling stale BUY cap $%.2f \xE2\x80\x94 real ask $%.2f is 10%%+ below it (price crashed)",
                staleBuy->limit_price, buy_trigger_price);
            note(buf);
            broker_->cancel(staleBuy->id);
        }
    }
    if (!dataStale && (!remoteBroker || haveExecutableQuote)) {
        maybeInstantBuyOnDip(symbol, buy_trigger_price);
    }
    // Symmetric sell-side trigger -- scoped to symbols with an open
    // SELL order resting, not to held positions.
    if (!remoteBroker || haveExecutableQuote) {
        maybeInstantSellOnRise(symbol, sell_trigger_price);
    }
    // Phase 3 safety requirement: never treat stale/missing data as a
    // valid trading opportunity. Exits (sell/panic-sell/force-exit)
    // are still allowed on stale data below — getting out of a
    // position shouldn't be blocked by a data outage — but no NEW
    // position may be opened while the symbol's quote anchor is
    // stale. See market/MarketCache.h for why this checks anchor age
    // rather than refusing to act on simulated ticks outright.
    if (dataStale) {
        maybeLogStatus(symbol, "data stale (" +
                      std::to_string(static_cast<int>(market_cache_.anchorAgeSec(symbol))) +
                      "s since last real quote) \xE2\x80\x94 exits still allowed, no new entries");
    }
    // Only record into price_history_ while the quote anchor is fresh.
    // The displayed live_price is often LiveTicker's cosmetic
    // mean-reverting simulation between real quote polls (every 15s) —
    // normally it's pulled tightly to the last real quote so it's a
    // fine stand-in for swing/120s-low calculations, but once the
    // anchor goes stale the simulation keeps drifting unpinned from
    // any real market print, degrading the 120s-low/5-min-average
    // statistics this strategy depends on. Skipping those samples
    // keeps price_history_ grounded in reality-adjacent data instead
    // of an increasingly make-believe random walk.
    if (!dataStale) {
        if (remoteBroker && anchor.price > 0.0) {
            recordPrice(symbol, anchor.price, anchor.fetched_at);
        } else {
            recordPrice(symbol, live_price);
        }
    }
    trackFills(symbol);
    if (needsResearch(symbol)) research(symbol);

    Position pos = broker_->position(symbol);
    int sentiment;
    { std::lock_guard<std::mutex> lk(mu_); sentiment = sentiment_score_[symbol]; }

    // Refreshed on a fixed 5-minute cadence (not recalculated fresh
    // every 0.5s tick from the continuously-sliding window) so buy/
    // sell targets hold steady long enough for a resting order to
    // actually have a chance to fill instead of drifting with every
    // tick.
    const SwingSnapshot& snap = cachedSwingSnapshot(symbol);
    bool haveHigh = snap.has_range;
    bool haveAvg = snap.has_avg;
    double swingLow = snap.low, swingHigh = snap.high, swingAvg = snap.avg;

    // None of this app's strategies are designed to hold a short --
    // every exit check below is gated on pos.shares > 0, which made a
    // real short (confirmed live, from a race that let two concurrent
    // SELLs oversell the same position) completely invisible to every
    // existing exit mechanism: the bot could neither see nor close it.
    // Cover it immediately, unconditionally, regardless of price --
    // "it needs to be impossible" means an existing short must also be
    // closeable, not just prevented going forward.
    if (pos.shares < 0) {
        Order* existingCover = nullptr;
        bool alreadyCovering = standingAutobotOrder(symbol, "BUY", existingCover) &&
                               existingCover->note.find("cover short") != std::string::npos;
        if (!alreadyCovering) {
            try {
                auto* alpaca = dynamic_cast<AlpacaBroker*>(broker_);
                auto* alpacaV2 = alpaca ? nullptr : dynamic_cast<AlpacaV2Broker*>(broker_);
                if (alpaca) {
                    alpaca->submitMarket(symbol, "BUY", -pos.shares, "cover short");
                } else if (alpacaV2) {
                    alpacaV2->submitMarket(symbol, "BUY", -pos.shares, "cover short");
                } else {
                    broker_->submitLimit(symbol, "BUY", -pos.shares, sell_trigger_price * 1.01,
                                        "", "autobot (cover short)");
                }
                note("COVER SHORT: BUY " + std::to_string(-pos.shares) + " " + symbol +
                     " (should never have been short -- closing immediately)");
            } catch (const std::exception& e) {
                note("COVER SHORT failed " + symbol + ": " + e.what());
            }
        }
        return;
    }

    if (pos.shares > 0) {
        double sell_price = sell_trigger_price;
        double unrealized = (sell_price - pos.avg_price) * pos.shares;
        double tradeOpenedTs;
        double peak;
        {
            std::lock_guard<std::mutex> lk(mu_);
            tradeOpenedTs = open_trade_ts_.count(symbol) ? open_trade_ts_[symbol] : nowTs();
            peak = std::max(open_trade_peak_[symbol], sell_price);
            open_trade_peak_[symbol] = peak;
        }
        double tradeAge = nowTs() - tradeOpenedTs;
        bool tooYoung = tradeAge < min_loss_exit_age_sec;

        // haveExecutableQuote requires a clean, non-estimated bid/ask --
        // appropriate for sellHigh()'s resting LIMIT target (which must
        // be priced against a real bid to be reachable at all), but too
        // strict for profit-lock specifically: sellAll() routes a
        // remote broker through a true MARKET sell (submitMarketSell),
        // which doesn't need a known bid to execute correctly -- Alpaca
        // fills it at whatever the real bid is regardless of whether
        // this app's own (free IEX) feed could see it. Gating profit-
        // lock on haveExecutableQuote meant a thin/choppy symbol with a
        // missing or estimated bid/ask silently blocked the exit even
        // though unrealized (computed from the real last trade) was
        // genuinely crossing the threshold -- confirmed live: unrealized
        // sat above profit_lock_dollars with no sell firing. A real last
        // trade price (anchor.price > 0) is enough to trust unrealized
        // and safely fire a market exit.
        bool haveUsablePrice = !remoteBroker || haveExecutableQuote ||
                               (remoteBroker && anchor.price > 0.0);
        if (haveUsablePrice && unrealized >= profit_lock_dollars) {
            char buf[32]; std::snprintf(buf, sizeof(buf), "profit lock +$%.2f", unrealized);
            sellAll(symbol, sell_price, pos, buf);
            return;
        }
        bool safeProfitExit = !remoteBroker || haveExecutableQuote;

        // Confirmed-downtrend exit: a position opened while the 20wk
        // AND 1yr trend both read "down" doesn't get to hold out for
        // the normal swing-high/profit-lock target -- the long-term
        // direction isn't in its favor, so it sells the instant price
        // recovers downtrend_sell_rise_pct% above cost, racing
        // min_loss_exit_age_sec (whichever condition is met first
        // wins; the loss-side 300s rules below still apply if this
        // position never gets there in time).
        if (safeProfitExit && confirmedDowntrend(symbol) &&
            sell_price >= pos.avg_price * (1.0 + downtrend_sell_rise_pct / 100.0)) {
            char buf[96]; std::snprintf(buf, sizeof(buf),
                "confirmed-downtrend exit +%.1f%% rise (20wk+1yr both down)",
                downtrend_sell_rise_pct);
            sellAll(symbol, sell_price, pos, buf);
            return;
        }

        // Aged profit-take: a position that's been open 300s+ without
        // reaching the full profit_lock_dollars target settles for a
        // smaller guaranteed gain instead of continuing to hold out
        // indefinitely -- mirrors the loss-side "stop waiting after
        // 300s" rule below, applied to the profit side instead.
        if (safeProfitExit && !tooYoung && unrealized >= aged_profit_take_dollars) {
            char buf[64]; std::snprintf(buf, sizeof(buf),
                "aged profit-take +$%.2f (%.0fs old)", unrealized, tradeAge);
            sellAll(symbol, sell_price, pos, buf);
            return;
        }

        // Fast-drop panic: catches a position that just gave back a
        // lot of value quickly, independent of whether total
        // unrealized P/L is currently a loss at all -- the ordinary
        // panic_loss_dollars/pct check below only fires once the
        // WHOLE position is deep enough underwater, so a position
        // that was comfortably positive a few seconds ago and has
        // since dropped $5+ (but is still at breakeven or a small
        // gain) wouldn't trip that check, even though it just
        // underwent exactly the kind of sharp reversal a panic check
        // exists to catch.
        double dropDollars = 0.0;
        if (fastDropDetected(symbol, sell_price, pos.shares, dropDollars)) {
            char buf[120];
            std::snprintf(buf, sizeof(buf),
                "fast drop panic \xE2\x80\x94 lost $%.2f in the last %.0fs",
                dropDollars, fast_drop_window_sec);
            sellAll(symbol, sell_price, pos, buf);
            return;
        }

        // Trend-reversal trailing stop: only arms once the position
        // has actually pulled ahead by trend_reversal_arm_dollars (a
        // peak sitting right at avg_price, from a position that just
        // opened, shouldn't trigger a "reversal" exit on ordinary
        // noise before any real gain existed to give back).
        double peakGain = (peak - pos.avg_price) * pos.shares;
        if (peakGain >= trend_reversal_arm_dollars) {
            double retraceDollars = (peak - sell_price) * pos.shares;
            double retracePct = (peak - sell_price) / peak * 100.0;
            // Must still be above avg_price (a real gain, even if
            // smaller than the peak) for this to be "protecting a
            // profit that's giving itself back" rather than turning
            // into a second, looser stop-loss that can undercut the
            // "never sell at a loss" rule below and the panic-loss
            // check above it. Without this, a position that briefly
            // ticked a few cents above cost (enough to arm at the
            // default $1 threshold) then dipped back toward or below
            // avg_price would get sold here at a loss, before either
            // of the two rules actually meant to govern losses ever
            // got a chance to apply.
            if (safeProfitExit && sell_price > pos.avg_price &&
                (retraceDollars >= trend_reversal_dollars || retracePct >= trend_reversal_pct)) {
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                    "trend reversal \xE2\x80\x94 retraced $%.2f (%.2f%%) off peak $%.2f, "
                    "exiting before the gain round-trips", retraceDollars, retracePct, peak);
                sellAll(symbol, sell_price, pos, buf);
                return;
            }
        }
        double pct = (sell_price - pos.avg_price) / pos.avg_price * 100.0;

        // Hard circuit-breaker: sells immediately regardless of
        // position age, overriding the 300s patience rule below. This
        // is the fast "stop the bleeding" exit; the 300s rule is for
        // smaller losses that haven't crossed this line yet.
        if (RiskManager::isPanicLoss(pct, unrealized, panic_loss_pct,
                                    panic_loss_dollars)) {
            char buf[48];
            std::snprintf(buf, sizeof(buf), "panic sell %+.2f%% (%+.2f)",
                         pct, unrealized);
            sellAll(symbol, sell_price, pos, buf);
            return;
        }

        // Never exit at a loss until the trade has had a real chance
        // to work out. Once stale (300s rule), don't dump at whatever
        // the live price happens to be — rest a limit sell at the
        // highest price this position has actually seen since it was
        // opened, so a bad moment doesn't lock in the worst possible
        // exit. Falls back to the live price only if the peak itself
        // would still be a loss (nothing better to wait for).
        if (pct < 0) {
            if (tooYoung) {
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                    "holding a %+.2f%% loss \xE2\x80\x94 too young to exit "
                    "(%.0fs/%.0fs), waiting for profit or the 300s force-exit window",
                    pct, tradeAge, min_loss_exit_age_sec);
                maybeLogStatus(symbol, buf);
            } else if (peak > pos.avg_price) {
                // Target the peak itself (not peak minus the usual
                // sell buffer) so the order stays above avg_price —
                // sellHigh()'s buffer math could otherwise push the
                // target back under cost and silently no-op.
                double target = std::round(peak * 100.0) / 100.0;
                Order* existing = nullptr;
                bool needsNew = true;
                if (standingAutobotOrder(symbol, "SELL", existing)) {
                    double drift = std::abs(target - existing->limit_price) /
                                  existing->limit_price;
                    needsNew = drift >= 0.02;
                    if (needsNew) broker_->cancel(existing->id);
                }
                if (needsNew) {
                    try {
                        broker_->submitLimit(symbol, "SELL", pos.shares, target,
                                           "", "autobot (300s stale, peak exit)");
                        markTraded(symbol);
                    } catch (const std::exception& e) {
                        note("SELL failed " + symbol + ": " + e.what());
                    }
                }
                char buf[180];
                std::snprintf(buf, sizeof(buf),
                    "300s stale at %+.2f%% \xE2\x80\x94 resting sell at best "
                    "price seen ($%.2f) instead of dumping at live ($%.2f)",
                    pct, peak, sell_price);
                maybeLogStatus(symbol, buf);
            } else {
                // peak itself is still a loss (nothing better was ever
                // seen since open) -- rest the exit at the LEAST-bad
                // price actually observed (peak), not whatever live_price
                // happens to be right now. live_price can easily be
                // worse than an earlier point in the same stale window;
                // dumping at it instead of the best-seen price locks in
                // a worse loss than necessary for no reason.
                double target = std::round(peak * 100.0) / 100.0;
                Order* existing = nullptr;
                bool needsNew = true;
                if (standingAutobotOrder(symbol, "SELL", existing)) {
                    double drift = std::abs(target - existing->limit_price) /
                                  existing->limit_price;
                    needsNew = drift >= 0.02;
                    if (needsNew) broker_->cancel(existing->id);
                }
                if (needsNew) {
                    try {
                        broker_->submitLimit(symbol, "SELL", pos.shares, target,
                                           "", "autobot (300s force-exit, least-loss)");
                        markTraded(symbol);
                    } catch (const std::exception& e) {
                        note("SELL failed " + symbol + ": " + e.what());
                    }
                }
                char buf[180];
                std::snprintf(buf, sizeof(buf),
                    "300s force-exit at %+.2f%% \xE2\x80\x94 resting sell at least-bad "
                    "price seen ($%.2f) instead of dumping at live ($%.2f)",
                    pct, peak, sell_price);
                maybeLogStatus(symbol, buf);
            }
            return;
        }
        if (safeProfitExit && pct >= take_profit_pct) {
            char buf[32]; std::snprintf(buf, sizeof(buf), "TP %+.2f%%", pct);
            sellAll(symbol, sell_price, pos, buf);
            return;
        }
        // Minimum hold before a plain profit-take sell is allowed to
        // fire -- profit-lock/panic/downtrend/aged-profit-take above
        // are hard overrides and still fire immediately regardless.
        // Longer (10 min) during the app's own startup grace period,
        // since the 5-min rolling window itself is still warming up
        // right after launch and an even-fresher target would be based
        // on very little real data.
        double minHold = (nowTs() - process_start_ts_) < kStartupGraceSec
            ? kMinHoldStartupSec : kMinHoldSec;
        bool heldLongEnough = tradeAge >= minHold;

        // 5-day flat/near-breakeven trend override: this symbol's last
        // 5 trading days netted out flat (within 0.1%), so instead of
        // selling at the ordinary 5-min rolling high, hold out for
        // whichever high price level actually recurred across those 5
        // days -- willing to wait up to 28h for it to come back around,
        // since a flat 5-day range means today's 5-min high is likely
        // not the real opportunity here.
        FlatTrendInfo flatInfo = flatTrendSnapshot(symbol);
        if (flatInfo.computed && flatInfo.is_flat && flatInfo.recurring_high > pos.avg_price) {
            if (tradeAge < kFlatTrendMaxHoldSec) {
                if (heldLongEnough) {
                    sellHigh(symbol, pos, flatInfo.recurring_high);
                    consumeDecision(symbol, sell_price);
                } else {
                    maybeLogStatus(symbol, "flat 5-day trend -- waiting out min hold before "
                                          "targeting recurring high $" +
                                          std::to_string(flatInfo.recurring_high));
                }
            } else {
                // 28h hold exhausted without the recurring high coming
                // back -- fall through to the normal swing-high target
                // below instead of waiting forever.
                if (haveHigh && heldLongEnough) {
                    sellHigh(symbol, pos, swingHigh);
                    consumeDecision(symbol, sell_price);
                }
            }
            return;
        }

        if (!heldLongEnough) {
            maybeLogStatus(symbol, "holding -- minimum hold not reached yet (" +
                          std::to_string(static_cast<int>(tradeAge)) + "s/" +
                          std::to_string(static_cast<int>(minHold)) + "s)");
            return;
        }
        if (haveHigh) {
            sellHigh(symbol, pos, swingHigh);
            consumeDecision(symbol, sell_price);
        } else {
            maybeLogStatus(symbol, "holding, not enough swing history for a sell target yet");
        }
        return;
    }

    // Cooldown only throttles NEW entries -- it used to gate this
    // whole function (including profit-lock/trend-reversal/panic/TP
    // exits above), which meant once a SELL order was placed and
    // markTraded() armed the cooldown, an open position's exit
    // conditions stopped being re-evaluated for the entire cooldown
    // window. If that SELL didn't fill in time (a plain limit order
    // resting slightly off a moving market, or Alpaca's async
    // placement/polling latency), the position sat completely
    // unmanaged -- no retry, no reprice -- until cooldown expired,
    // which looked exactly like "big unrealized profit, bot did
    // nothing" even though the log showed a SELL had been attempted.
    if (onCooldown(symbol)) {
        maybeLogStatus(symbol, "no buy: on cooldown");
        return;
    }

    maybeRefreshWeeklyTrend(symbol);
    maybeRefreshYearlyTrend(symbol);
    std::string weekly = weeklyTrendFor(symbol);
    // A confirmed downtrend (20wk AND 1yr both down) is now allowed to
    // buy -- it exits via downtrend_sell_rise_pct instead of the usual
    // swing-high/profit-lock target (see evaluate()'s pos.shares>0
    // block). An UNCONFIRMED down reading (only one of the two agrees,
    // or 1yr data isn't in yet) falls back to the old behavior of
    // blocking the buy outright, same as before this feature existed.
    bool weeklyOk = weekly != "down" || confirmedDowntrend(symbol);

    int minSentiment = minBuySentiment();
    double momentum = recentMomentumPct(symbol);
    bool momentumOk = momentum <= effectiveMomentumGuard();

    if (!dataStale && sentiment >= minSentiment &&
        RiskManager::hasPositionCapacity(openPositionCount(), max_positions) &&
        haveAvg && momentumOk && weeklyOk) {
        buyLow(symbol, buy_trigger_price, swingAvg, sentiment, haveHigh ? swingLow : 0.0,
              swingHigh, haveHigh);
        consumeDecision(symbol, buy_trigger_price);
    } else {
        std::ostringstream reasons;
        bool first = true;
        auto add = [&](const std::string& r) {
            if (!first) reasons << ", ";
            reasons << r; first = false;
        };
        if (dataStale) add("data stale, no new entries");
        if (sentiment < minSentiment) add("sentiment " + std::to_string(sentiment));
        if (!RiskManager::hasPositionCapacity(openPositionCount(), max_positions)) add("max positions reached");
        if (!haveAvg) add("not enough swing history");
        if (!momentumOk) {
            char buf[64]; std::snprintf(buf, sizeof(buf), "already climbing (%+.2f%% last 20s)", momentum);
            add(buf);
        }
        if (!weeklyOk) add("20-week trend is down");
        maybeLogStatus(symbol, "no buy: " + reasons.str());
    }
}

void AutoTraderBot::maybeDiscover() {
    if (!enabled || !auto_discover) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (discovering_ || (nowTs() - last_discover_ts_) < discover_sec) return;
        last_discover_ts_ = nowTs();
        discovering_ = true;
    }

    std::thread([this]() {
        std::vector<std::string> candidates;
        try {
            candidates = market_.trending(20);
        } catch (const std::exception& e) {
            note(std::string("DISCOVER: trending lookup failed (") + e.what() + ")");
            std::lock_guard<std::mutex> lk(mu_);
            discovering_ = false;
            return;
        }

        std::set<std::string> already = open_symbols_cb ? open_symbols_cb() : std::set<std::string>{};
        std::vector<std::string> unseen;
        for (auto& s : candidates) {
            if (!already.count(s)) unseen.push_back(s);
            if (unseen.size() >= 8) break;
        }
        if (unseen.empty()) {
            note("DISCOVER: no new trending symbols.");
            std::lock_guard<std::mutex> lk(mu_);
            discovering_ = false;
            return;
        }
        std::ostringstream names;
        for (size_t i = 0; i < unseen.size(); ++i) { if (i) names << ", "; names << unseen[i]; }
        note("DISCOVER: scanning " + std::to_string(unseen.size()) +
             " trending symbols (" + names.str() + ")");

        for (auto& symbol : unseen) {
            if (!RiskManager::hasPositionCapacity(openPositionCount(), max_positions)) break;
            std::vector<NewsItem> items;
            try {
                items = market_.news(symbol, 10);
            } catch (...) { continue; }

            int delta = 0;
            std::string hitHeadline;
            {
                std::lock_guard<std::mutex> lk(mu_);
                auto& seen = seen_headlines_[symbol];
                for (auto& it : items) {
                    if (seen.count(it.title)) continue;
                    seen.insert(it.title);
                    int s = scoreTitle(toLower(it.title));
                    if (s != 0 && hitHeadline.empty()) hitHeadline = it.title;
                    delta += s;
                }
            }
            int score;
            {
                std::lock_guard<std::mutex> lk(mu_);
                score = sentiment_score_[symbol] + delta;
                sentiment_score_[symbol] = score;
                if (!hitHeadline.empty()) sentiment_headline_[symbol] = hitHeadline;
                last_research_ts_[symbol] = nowTs();
            }

            // A confirmed uptrend (20wk AND 1yr both up, no 10%+ dip
            // off the peak anywhere in that history -- a real
            // sustained climb) is a stronger candidate: halve the
            // sentiment bar it needs to clear instead of requiring the
            // usual threshold outright.
            maybeRefreshWeeklyTrend(symbol);
            maybeRefreshYearlyTrend(symbol);
            bool strongTrend = confirmedUptrend(symbol);
            double effectiveMin = discover_min_sentiment * (1.0 - 0.7 * aggressiveness);
            if (strongTrend) effectiveMin *= 0.5;
            if (score >= effectiveMin) {
                note("DISCOVER: " + symbol + " looks bullish (" +
                     (score >= 0 ? "+" : "") + std::to_string(score) +
                     (strongTrend ? ", confirmed 20wk+1yr uptrend" : "") +
                     ") \xE2\x80\x94 opening & watching." +
                     (hitHeadline.empty() ? "" : " \"" + hitHeadline + "\""));
                if (open_symbol_cb) open_symbol_cb(symbol, false);
            } else {
                note("DISCOVER: " + symbol + " sentiment " +
                     (score >= 0 ? "+" : "") + std::to_string(score) + ", skipping.");
            }
        }
        std::lock_guard<std::mutex> lk(mu_);
        discovering_ = false;
    }).detach();
}

void AutoTraderBot::maybeDiscoverVolatile() {
    if (!enabled || !auto_discover) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (discovering_volatile_ ||
            (nowTs() - last_discover_volatile_ts_) < discover_volatile_sec) return;
        last_discover_volatile_ts_ = nowTs();
        discovering_volatile_ = true;
    }

    std::thread([this]() {
        std::vector<std::string> candidates;
        try {
            candidates = market_.trending(20);
        } catch (const std::exception& e) {
            note(std::string("DISCOVER(volatile): trending lookup failed (") + e.what() + ")");
            std::lock_guard<std::mutex> lk(mu_);
            discovering_volatile_ = false;
            return;
        }

        std::set<std::string> already = open_symbols_cb ? open_symbols_cb() : std::set<std::string>{};
        std::vector<std::string> unseen;
        for (auto& s : candidates) {
            if (!already.count(s)) unseen.push_back(s);
            if (unseen.size() >= 8) break;
        }
        if (unseen.empty()) {
            note("DISCOVER(volatile): no new trending symbols.");
            std::lock_guard<std::mutex> lk(mu_);
            discovering_volatile_ = false;
            return;
        }

        for (auto& symbol : unseen) {
            if (!RiskManager::hasPositionCapacity(openPositionCount(), max_positions)) break;

            // Volatility/rise check against today's intraday bars --
            // requires BOTH this AND decent sentiment (below) to open,
            // catching momentum plays a sentiment-only pass could flag
            // too permissively or miss the "why now" timing on.
            Quote q;
            try {
                q = market_.quote(symbol, "1d", "5m", false);
            } catch (...) { continue; }
            if (!q.has_history || q.bars.empty()) continue;

            double hi = q.bars.front().h, lo = q.bars.front().l;
            for (auto& b : q.bars) { hi = std::max(hi, b.h); lo = std::min(lo, b.l); }
            double volatilityPct = lo > 0 ? (hi - lo) / lo * 100.0 : 0.0;
            bool onTheRise = q.pct >= discover_min_rise_pct;
            bool highVol = volatilityPct >= discover_min_volatility_pct;
            if (!highVol || !onTheRise) continue;

            std::vector<NewsItem> items;
            try {
                items = market_.news(symbol, 10);
            } catch (...) { continue; }

            int delta = 0;
            std::string hitHeadline;
            {
                std::lock_guard<std::mutex> lk(mu_);
                auto& seen = seen_headlines_[symbol];
                for (auto& it : items) {
                    if (seen.count(it.title)) continue;
                    seen.insert(it.title);
                    int s = scoreTitle(toLower(it.title));
                    if (s != 0 && hitHeadline.empty()) hitHeadline = it.title;
                    delta += s;
                }
            }
            int score;
            {
                std::lock_guard<std::mutex> lk(mu_);
                score = sentiment_score_[symbol] + delta;
                sentiment_score_[symbol] = score;
                if (!hitHeadline.empty()) sentiment_headline_[symbol] = hitHeadline;
                last_research_ts_[symbol] = nowTs();
            }

            double effectiveMin = discover_min_sentiment * (1.0 - 0.7 * aggressiveness);
            if (score >= effectiveMin) {
                char buf[220];
                std::snprintf(buf, sizeof(buf),
                    "DISCOVER(volatile): %s volatility %.1f%%, up %.1f%% today, sentiment %+d \xE2\x80\x94 opening & watching.",
                    symbol.c_str(), volatilityPct, q.pct, score);
                note(buf);
                if (open_symbol_cb) open_symbol_cb(symbol, false);
            } else {
                char buf[220];
                std::snprintf(buf, sizeof(buf),
                    "DISCOVER(volatile): %s volatility %.1f%%, up %.1f%% today, but sentiment %+d too low, skipping.",
                    symbol.c_str(), volatilityPct, q.pct, score);
                note(buf);
            }
        }
        std::lock_guard<std::mutex> lk(mu_);
        discovering_volatile_ = false;
    }).detach();
}
