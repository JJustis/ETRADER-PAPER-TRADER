#include "VolAdaptiveBot.h"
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
constexpr size_t kMinVolSamples = 5;
} // namespace

VolAdaptiveBot::VolAdaptiveBot(BrokerInterface& broker, MarketData& market,
                              MarketCache& market_cache)
    : broker_(broker), market_(market), market_cache_(market_cache) {}

void VolAdaptiveBot::note(const std::string& msg) {
    std::string stamped = hhmmss() + "  " + msg;
    {
        std::lock_guard<std::mutex> lk(mu_);
        log.push_front(stamped);
        if (log.size() > 200) log.pop_back();
    }
    if (on_update) on_update();
}

bool VolAdaptiveBot::onCooldown(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = last_trade_ts_.find(symbol);
    double last = it == last_trade_ts_.end() ? 0.0 : it->second;
    return (nowTs() - last) < cooldown_sec;
}

void VolAdaptiveBot::markTraded(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    last_trade_ts_[symbol] = nowTs();
}

int VolAdaptiveBot::openPositionCount() {
    int n = 0;
    for (auto& [sym, pos] : broker_.acct().positions) if (pos.shares > 0) ++n;
    return n;
}

bool VolAdaptiveBot::needsResearch(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = last_research_ts_.find(symbol);
    double last = it == last_research_ts_.end() ? 0.0 : it->second;
    return (nowTs() - last) >= research_sec;
}

void VolAdaptiveBot::research(const std::string& symbol) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        last_research_ts_[symbol] = nowTs();
    }
    std::thread([this, symbol]() {
        std::vector<NewsItem> items;
        try {
            items = market_.news(symbol, 10);
        } catch (const std::exception& e) {
            note("RESEARCH " + symbol + ": news lookup failed (" + e.what() + ")");
            return;
        }
        scoreHeadlines(symbol, items);
    }).detach();
}

void VolAdaptiveBot::scoreHeadlines(const std::string& symbol,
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
    if (newCount == 0) return;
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

void VolAdaptiveBot::recordPrice(const std::string& symbol, double price) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& hist = price_history_[symbol];
    double now = nowTs();
    hist.emplace_back(now, price);
    double cutoff = now - vol_window_sec - 30;
    while (!hist.empty() && hist.front().first < cutoff) hist.pop_front();
}

std::vector<double> VolAdaptiveBot::windowedPrices(const std::string& symbol) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<double> out;
    auto it = price_history_.find(symbol);
    if (it == price_history_.end()) return out;
    double cutoff = nowTs() - vol_window_sec;
    for (auto& [ts, p] : it->second) if (ts >= cutoff) out.push_back(p);
    return out;
}

bool VolAdaptiveBot::windowAverage(const std::string& symbol, double& avg) {
    auto window = windowedPrices(symbol);
    if (window.size() < kMinVolSamples) return false;
    double sum = 0;
    for (double p : window) sum += p;
    avg = sum / window.size();
    return true;
}

bool VolAdaptiveBot::realizedVolatilityPct(const std::string& symbol, double& vol_pct) {
    auto window = windowedPrices(symbol);
    if (window.size() < kMinVolSamples) return false;
    double sumAbsPct = 0;
    int n = 0;
    for (size_t i = 1; i < window.size(); ++i) {
        if (window[i - 1] <= 0) continue;
        sumAbsPct += std::fabs(window[i] - window[i - 1]) / window[i - 1] * 100.0;
        ++n;
    }
    if (n == 0) return false;
    vol_pct = sumAbsPct / n;
    return true;
}

void VolAdaptiveBot::maybeLogStatus(const std::string& symbol, const std::string& msg) {
    double last;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = last_status_ts_.find(symbol);
        last = it == last_status_ts_.end() ? 0.0 : it->second;
        if ((nowTs() - last) < status_interval_sec_) return;
        last_status_ts_[symbol] = nowTs();
    }
    note("STATUS " + symbol + ": " + msg);
}

void VolAdaptiveBot::trackFills(const std::string& symbol) {
    Position pos = broker_.position(symbol);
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
        for (auto& o : broker_.acct().orders) {
            if (o.symbol == symbol && o.side == "SELL" && o.status == "FILLED" &&
                o.note.rfind("voladaptive", 0) == 0) {
                lastSell = &o;
            }
        }
        if (lastSell) {
            tuner.recordTrade(lastSell->pnl);
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%+.2f", lastSell->pnl);
            note(std::string("GA: credited ") + buf + " to genome (" + tuner.summary() + ")");
        }
    }
}

bool VolAdaptiveBot::standingAutobotOrder(const std::string& symbol,
                                          const std::string& side, Order*& out) {
    for (auto& o : broker_.acct().orders) {
        if (o.symbol == symbol && o.side == side &&
            (o.status == "OPEN" || o.status == "SUBMITTING") &&
            o.note.rfind("voladaptive", 0) == 0) {
            out = &o;
            return true;
        }
    }
    return false;
}

void VolAdaptiveBot::buyLow(const std::string& symbol, double live_price, double avg,
                           double vol_pct, int sentiment) {
    double cap = std::round(avg * (1.0 - vol_pct * k_buy / 100.0) * 100.0) / 100.0;
    double sellTarget = avg * (1.0 + vol_pct * k_sell / 100.0);
    double impliedProfitPct = (sellTarget - cap) / cap * 100.0;

    if (impliedProfitPct < min_profit_pct) {
        char buf[200];
        std::snprintf(buf, sizeof(buf),
            "skipping buy: implied spread %.2f%% (vol %.2f%%) is below the %.2f%% "
            "minimum \xE2\x80\x94 too calm right now to trade profitably",
            impliedProfitPct, vol_pct, min_profit_pct);
        maybeLogStatus(symbol, buf);
        return;
    }
    if (cap <= 0) return;

    int shares = static_cast<int>(trade_dollars / cap);
    if (shares <= 0) return;
    double cost = shares * cap;

    double committed = 0;
    for (auto& o : broker_.acct().orders) {
        if ((o.status == "OPEN" || o.status == "SUBMITTING") && o.side == "BUY") {
            committed += o.limit_price * o.shares;
        }
    }
    if (cost + committed > broker_.acct().cash) {
        maybeLogStatus(symbol, "skipping buy: insufficient cash");
        return;
    }

    Order* existing = nullptr;
    if (standingAutobotOrder(symbol, "BUY", existing)) {
        double drift = std::abs(cap - existing->limit_price) / existing->limit_price;
        if (drift < 0.005) return;
        if (live_price <= existing->limit_price) return; // already fillable, don't reprice out from under it
        broker_.cancel(existing->id);
    }

    try {
        broker_.submitLimit(symbol, "BUY", shares, cap, "", "voladaptive (entry)");
        markTraded(symbol);
        char buf[220];
        std::snprintf(buf, sizeof(buf),
            "BUY %d %s limit @ $%.2f (vol %.2f%%, implied spread %.2f%%, sentiment %+d)",
            shares, symbol.c_str(), cap, vol_pct, impliedProfitPct, sentiment);
        note(buf);
    } catch (const std::exception& e) {
        markTraded(symbol);
        maybeLogStatus(symbol, std::string("BUY failed: ") + e.what());
    }
}

void VolAdaptiveBot::sellHigh(const std::string& symbol, Position pos, double avg, double vol_pct) {
    double target = std::round(avg * (1.0 + vol_pct * k_sell / 100.0) * 100.0) / 100.0;
    if (target <= pos.avg_price) target = std::round(pos.avg_price * (1.0 + min_profit_pct / 100.0) * 100.0) / 100.0;

    Order* existing = nullptr;
    if (standingAutobotOrder(symbol, "SELL", existing)) {
        double drift = std::abs(target - existing->limit_price) / existing->limit_price;
        if (drift < 0.005) return;
        broker_.cancel(existing->id);
    }
    try {
        broker_.submitLimit(symbol, "SELL", pos.shares, target, "", "voladaptive (exit)");
        markTraded(symbol);
        char buf[160];
        std::snprintf(buf, sizeof(buf), "SELL %d %s limit @ $%.2f (vol-scaled target)",
                     pos.shares, symbol.c_str(), target);
        note(buf);
    } catch (const std::exception& e) {
        note("SELL failed " + symbol + ": " + e.what());
    }
}

void VolAdaptiveBot::sellAll(const std::string& symbol, double price, Position pos,
                            const std::string& reason) {
    Order* existing = nullptr;
    if (standingAutobotOrder(symbol, "SELL", existing)) {
        if (price >= existing->limit_price) return; // already fillable, let it sit
        double drift = std::abs(price - existing->limit_price) / existing->limit_price;
        if (drift < 0.005) return;
    }
    for (auto& o : broker_.acct().orders) {
        if (o.symbol == symbol && o.side == "SELL" && o.status == "OPEN" &&
            o.note.rfind("voladaptive", 0) == 0) {
            broker_.cancel(o.id);
        }
    }
    try {
        broker_.submitLimit(symbol, "SELL", pos.shares, price, "", "voladaptive (" + reason + ")");
        markTraded(symbol);
        char buf[160];
        std::snprintf(buf, sizeof(buf), "SELL %d %s @ $%.2f [%s]",
                     pos.shares, symbol.c_str(), price, reason.c_str());
        note(buf);
    } catch (const std::exception& e) {
        note("SELL failed " + symbol + ": " + e.what());
    }
}

void VolAdaptiveBot::handleManualOverride(const std::string& symbol, double live_price, Position pos) {
    auto ov = overrides_->get(symbol);
    if (!ov) return;

    if (pos.shares > 0) {
        if (!ov->sell_price) return;
        double target = std::round(*ov->sell_price * 100.0) / 100.0;
        Order* existing = nullptr;
        if (standingAutobotOrder(symbol, "SELL", existing)) {
            if (live_price >= existing->limit_price) return;
            if (std::abs(target - existing->limit_price) < 0.005) return;
            broker_.cancel(existing->id);
        }
        try {
            broker_.submitLimit(symbol, "SELL", pos.shares, target, "", "voladaptive (manual override)");
            char buf[160];
            std::snprintf(buf, sizeof(buf), "MANUAL OVERRIDE: SELL %d %s @ $%.2f (fixed)",
                         pos.shares, symbol.c_str(), target);
            note(buf);
        } catch (const std::exception& e) {
            note("MANUAL OVERRIDE SELL failed " + symbol + ": " + e.what());
        }
        return;
    }

    if (!ov->buy_price || ov->dollars <= 0) return;
    double cap = std::round(*ov->buy_price * 100.0) / 100.0;
    int shares = static_cast<int>(ov->dollars / cap);
    if (shares <= 0) return;

    Order* existing = nullptr;
    if (standingAutobotOrder(symbol, "BUY", existing)) {
        if (live_price <= existing->limit_price) return;
        if (std::abs(cap - existing->limit_price) < 0.005) return;
        broker_.cancel(existing->id);
    }
    double cost = shares * cap;
    if (cost > broker_.acct().cash) return;
    try {
        broker_.submitLimit(symbol, "BUY", shares, cap, "", "voladaptive (manual override)");
        char buf[180];
        std::snprintf(buf, sizeof(buf), "MANUAL OVERRIDE: BUY %d %s @ $%.2f (fixed, $%.2f alloted)",
                     shares, symbol.c_str(), cap, ov->dollars);
        note(buf);
    } catch (const std::exception& e) {
        note("MANUAL OVERRIDE BUY failed " + symbol + ": " + e.what());
    }
}

void VolAdaptiveBot::evaluate(const std::string& symbol, double live_price) {
    if (!enabled || live_price <= 0) return;

    if (overrides_) {
        auto ov = overrides_->get(symbol);
        if (ov) {
            handleManualOverride(symbol, live_price, broker_.position(symbol));
            return;
        }
    }

    recordPrice(symbol, live_price);
    trackFills(symbol);
    if (needsResearch(symbol)) research(symbol);

    Position pos = broker_.position(symbol);
    int sentiment;
    { std::lock_guard<std::mutex> lk(mu_); sentiment = sentiment_score_[symbol]; }

    double avg = 0, volPct = 0;
    bool haveAvg = windowAverage(symbol, avg);
    bool haveVol = realizedVolatilityPct(symbol, volPct);

    if (pos.shares > 0) {
        double unrealized = (live_price - pos.avg_price) * pos.shares;
        double tradeOpenedTs, peak;
        {
            std::lock_guard<std::mutex> lk(mu_);
            tradeOpenedTs = open_trade_ts_.count(symbol) ? open_trade_ts_[symbol] : nowTs();
            peak = std::max(open_trade_peak_[symbol], live_price);
            open_trade_peak_[symbol] = peak;
        }
        double tradeAge = nowTs() - tradeOpenedTs;

        if (unrealized >= profit_lock_dollars) {
            char buf[32]; std::snprintf(buf, sizeof(buf), "profit lock +$%.2f", unrealized);
            sellAll(symbol, live_price, pos, buf);
            return;
        }

        double pct = (live_price - pos.avg_price) / pos.avg_price * 100.0;
        if (pct <= panic_loss_pct || unrealized <= panic_loss_dollars) {
            char buf[48];
            std::snprintf(buf, sizeof(buf), "panic sell %+.2f%% (%+.2f)", pct, unrealized);
            sellAll(symbol, live_price, pos, buf);
            return;
        }

        // Volatility-scaled trailing stop, armed at half the entry
        // edge (min_profit_pct/2) rather than a fixed dollar amount --
        // a choppy stock's "normal" pullback shouldn't trip a stop
        // sized for a calm one.
        if (haveVol) {
            double peakGainPct = (peak - pos.avg_price) / pos.avg_price * 100.0;
            if (peakGainPct >= min_profit_pct / 2.0) {
                double retracePct = (peak - live_price) / peak * 100.0;
                if (live_price > pos.avg_price && retracePct >= volPct * trailing_stop_k) {
                    char buf[160];
                    std::snprintf(buf, sizeof(buf),
                        "trailing stop \xE2\x80\x94 retraced %.2f%% off peak $%.2f (vol-scaled "
                        "threshold %.2f%%)", retracePct, peak, volPct * trailing_stop_k);
                    sellAll(symbol, live_price, pos, buf);
                    return;
                }
            }
        }

        if (tradeAge >= max_hold_sec) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "max hold time reached (%.0fs) at %+.2f%%", tradeAge, pct);
            sellAll(symbol, live_price, pos, buf);
            return;
        }

        if (haveAvg && haveVol) {
            sellHigh(symbol, pos, avg, volPct);
        } else {
            maybeLogStatus(symbol, "holding, not enough price history for a sell target yet");
        }
        return;
    }

    if (onCooldown(symbol)) return;

    if (sentiment >= 0 && openPositionCount() < max_positions && haveAvg && haveVol) {
        buyLow(symbol, live_price, avg, volPct, sentiment);
    } else {
        std::ostringstream reasons;
        bool first = true;
        auto add = [&](const std::string& r) {
            if (!first) reasons << ", ";
            reasons << r; first = false;
        };
        if (sentiment < 0) add("sentiment " + std::to_string(sentiment));
        if (openPositionCount() >= max_positions) add("max positions reached");
        if (!haveAvg || !haveVol) add("not enough price history");
        maybeLogStatus(symbol, "no buy: " + reasons.str());
    }
}

void VolAdaptiveBot::maybeDiscover() {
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
        std::vector<std::string> unseen;
        for (auto& s : candidates) {
            if (static_cast<int>(unseen.size()) >= 8) break;
            unseen.push_back(s);
        }
        for (auto& symbol : unseen) {
            if (openPositionCount() >= max_positions) break;
            std::vector<NewsItem> items;
            try { items = market_.news(symbol, 10); } catch (...) { continue; }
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
            if (score >= discover_min_sentiment) {
                note("DISCOVER: " + symbol + " looks bullish (" +
                    (score >= 0 ? "+" : "") + std::to_string(score) + ") \xE2\x80\x94 opening & watching.");
                if (open_symbol_cb) open_symbol_cb(symbol, false);
            }
        }
        std::lock_guard<std::mutex> lk(mu_);
        discovering_ = false;
    }).detach();
}
