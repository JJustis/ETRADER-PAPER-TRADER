#include "PersistenceStore.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <cstdlib>
#include <stdexcept>

using json = nlohmann::json;

namespace {
json orderToJson(const Order& o) {
    return {
        {"id", o.id}, {"symbol", o.symbol}, {"side", o.side}, {"shares", o.shares},
        {"limit_price", o.limit_price}, {"created", o.created}, {"created_ts", o.created_ts},
        {"status", o.status}, {"filled_price", o.filled_price}, {"filled_at", o.filled_at},
        {"filled_ts", o.filled_ts}, {"pnl", o.pnl}, {"account", o.account},
        {"parent_id", o.parent_id}, {"child_id", o.child_id}, {"note", o.note},
    };
}

Order orderFromJson(const json& j) {
    Order o;
    o.id = j.value("id", "");
    o.symbol = j.value("symbol", "");
    o.side = j.value("side", "");
    o.shares = j.value("shares", 0);
    o.limit_price = j.value("limit_price", 0.0);
    o.created = j.value("created", "");
    o.created_ts = j.value("created_ts", 0.0);
    o.status = j.value("status", "OPEN");
    o.filled_price = j.value("filled_price", 0.0);
    o.filled_at = j.value("filled_at", "");
    o.filled_ts = j.value("filled_ts", 0.0);
    o.pnl = j.value("pnl", 0.0);
    o.account = j.value("account", "default");
    o.parent_id = j.value("parent_id", "");
    o.child_id = j.value("child_id", "");
    o.note = j.value("note", "");
    return o;
}

json accountToJson(const Account& a) {
    json positions = json::object();
    for (auto& [sym, pos] : a.positions) {
        positions[sym] = {{"shares", pos.shares}, {"avg_price", pos.avg_price}};
    }
    json orders = json::array();
    for (auto& o : a.orders) orders.push_back(orderToJson(o));

    return {
        {"name", a.name}, {"cash", a.cash}, {"starting_cash", a.starting_cash},
        {"positions", positions}, {"orders", orders},
        {"realized_pnl", a.realized_pnl}, {"total_bought", a.total_bought},
        {"total_sold", a.total_sold}, {"total_fills", a.total_fills},
    };
}

Account accountFromJson(const json& j) {
    Account a;
    a.name = j.value("name", "default");
    a.cash = j.value("cash", 10000.0);
    a.starting_cash = j.value("starting_cash", 10000.0);
    if (j.contains("positions")) {
        for (auto& [sym, pj] : j["positions"].items()) {
            Position p;
            p.shares = pj.value("shares", 0);
            p.avg_price = pj.value("avg_price", 0.0);
            a.positions[sym] = p;
        }
    }
    if (j.contains("orders")) {
        for (auto& oj : j["orders"]) a.orders.push_back(orderFromJson(oj));
    }
    a.realized_pnl = j.value("realized_pnl", 0.0);
    a.total_bought = j.value("total_bought", 0.0);
    a.total_sold = j.value("total_sold", 0.0);
    a.total_fills = j.value("total_fills", 0);
    return a;
}

json genomeToJson(const Genome& g) {
    return {{"buffer_pct", g.buffer_pct}, {"cooldown_sec", g.cooldown_sec},
            {"momentum_guard_pct", g.momentum_guard_pct}};
}

Genome genomeFromJson(const json& j) {
    Genome g;
    g.buffer_pct = j.value("buffer_pct", 0.001);
    g.cooldown_sec = j.value("cooldown_sec", 20.0);
    g.momentum_guard_pct = j.value("momentum_guard_pct", 0.15);
    return g;
}
} // namespace

std::string PersistenceStore::defaultPath() {
    const char* home = std::getenv("HOME");
    return (home ? std::string(home) : std::string(".")) + "/.cpptrader_state.json";
}

PersistenceStore::PersistenceStore(std::string path) : path_(std::move(path)) {}

void PersistenceStore::save(const PaperBroker& broker, const AutoTraderBot& bot,
                            const std::vector<std::string>& open_symbols,
                            const ManualOverride* overrides,
                            const std::deque<EquitySamplePoint>* equity_history,
                            const std::map<std::string, AutoTraderBot::SentimentCacheEntry>* sentiment_cache) const {
    json j;
    j["version"] = 1;

    json accountsJson = json::object();
    for (auto& [name, acct] : const_cast<PaperBroker&>(broker).accounts()) {
        accountsJson[name] = accountToJson(acct);
    }
    j["accounts"] = accountsJson;
    j["open_symbols"] = open_symbols;
    j["current_account"] = broker.current();

    if (overrides) {
        json overridesJson = json::object();
        for (auto& [symbol, entry] : overrides->all()) {
            json e;
            if (entry.buy_price) e["buy_price"] = *entry.buy_price;
            if (entry.sell_price) e["sell_price"] = *entry.sell_price;
            e["dollars"] = entry.dollars;
            overridesJson[symbol] = e;
        }
        j["manual_overrides"] = overridesJson;
    }

    if (equity_history) {
        json pointsJson = json::array();
        for (auto& p : *equity_history) {
            pointsJson.push_back({{"ts", p.ts}, {"equity", p.equity}, {"realized_pnl", p.realized_pnl}});
        }
        j["equity_history"] = pointsJson;
    }

    if (sentiment_cache) {
        json cacheJson = json::object();
        for (auto& [symbol, entry] : *sentiment_cache) {
            json e;
            e["score"] = entry.score;
            e["headline"] = entry.headline;
            json seen = json::array();
            for (auto& h : entry.seen_headlines) seen.push_back(h);
            e["seen_headlines"] = seen;
            cacheJson[symbol] = e;
        }
        j["sentiment_cache"] = cacheJson;
    }

    j["bot"] = {
        {"enabled", bot.enabled},
        {"trade_dollars", bot.trade_dollars},
        {"take_profit_pct", bot.take_profit_pct},
        {"max_positions", bot.max_positions},
        {"cooldown_sec", bot.cooldown_sec},
        {"research_sec", bot.research_sec},
        {"auto_discover", bot.auto_discover},
        {"discover_sec", bot.discover_sec},
        {"discover_min_sentiment", bot.discover_min_sentiment},
        {"swing_window_sec", bot.swing_window_sec},
        {"aggressiveness", bot.aggressiveness},
        {"profit_lock_dollars", bot.profit_lock_dollars},
        {"min_loss_exit_age_sec", bot.min_loss_exit_age_sec},
        {"panic_loss_pct", bot.panic_loss_pct},
        {"panic_loss_dollars", bot.panic_loss_dollars},
        {"trend_reversal_dollars", bot.trend_reversal_dollars},
        {"trend_reversal_pct", bot.trend_reversal_pct},
        {"trend_reversal_arm_dollars", bot.trend_reversal_arm_dollars},
        {"fast_drop_dollars", bot.fast_drop_dollars},
        {"fast_drop_window_sec", bot.fast_drop_window_sec},
    };

    json population = json::array();
    for (auto& g : bot.tuner.population()) population.push_back(genomeToJson(g));
    j["ga"] = {
        {"population", population},
        {"train_fitness", bot.tuner.trainFitness()},
        {"validation_fitness", bot.tuner.validationFitness()},
        {"trade_count", bot.tuner.tradeCount()},
        {"best_idx", bot.tuner.bestIndex()},
        {"trades_since_evolve", bot.tuner.tradesSinceEvolve()},
        {"generation", bot.tuner.generation()},
    };
    std::ofstream out(path_);
    if (!out) throw std::runtime_error("PersistenceStore::save: cannot open " + path_);
    out << j.dump(2);
}

bool PersistenceStore::load(PaperBroker& broker, AutoTraderBot& bot,
                            std::vector<std::string>* out_open_symbols,
                            ManualOverride* out_overrides,
                            std::deque<EquitySamplePoint>* out_equity_history,
                            std::map<std::string, AutoTraderBot::SentimentCacheEntry>* out_sentiment_cache) const {
    std::ifstream in(path_);
    if (!in) return false; // no save file yet -- not an error

    json j;
    try {
        in >> j;
    } catch (const std::exception& e) {
        throw std::runtime_error("PersistenceStore::load: malformed save file " + path_ + ": " + e.what());
    }

    if (j.contains("accounts")) {
        for (auto& [name, aj] : j["accounts"].items()) {
            broker.accounts()[name] = accountFromJson(aj);
        }
    }
    if (j.contains("current_account")) {
        broker.setCurrent(j["current_account"].get<std::string>());
    }
    if (out_open_symbols && j.contains("open_symbols")) {
        *out_open_symbols = j["open_symbols"].get<std::vector<std::string>>();
    }
    if (out_overrides && j.contains("manual_overrides")) {
        for (auto& [symbol, ej] : j["manual_overrides"].items()) {
            ManualOverride::Entry entry;
            if (ej.contains("buy_price")) entry.buy_price = ej["buy_price"].get<double>();
            if (ej.contains("sell_price")) entry.sell_price = ej["sell_price"].get<double>();
            entry.dollars = ej.value("dollars", 0.0);
            out_overrides->set(symbol, entry);
        }
    }
    if (out_equity_history && j.contains("equity_history")) {
        for (auto& pj : j["equity_history"]) {
            EquitySamplePoint p;
            p.ts = pj.value("ts", 0.0);
            p.equity = pj.value("equity", 0.0);
            p.realized_pnl = pj.value("realized_pnl", 0.0);
            out_equity_history->push_back(p);
        }
    }

    if (out_sentiment_cache && j.contains("sentiment_cache")) {
        for (auto& [symbol, ej] : j["sentiment_cache"].items()) {
            AutoTraderBot::SentimentCacheEntry entry;
            entry.score = ej.value("score", 0);
            entry.headline = ej.value("headline", "");
            if (ej.contains("seen_headlines")) {
                for (auto& h : ej["seen_headlines"]) entry.seen_headlines.insert(h.get<std::string>());
            }
            (*out_sentiment_cache)[symbol] = entry;
        }
    }

    if (j.contains("bot")) {
        auto& bj = j["bot"];
        bot.enabled = bj.value("enabled", bot.enabled);
        bot.trade_dollars = bj.value("trade_dollars", bot.trade_dollars);
        bot.take_profit_pct = bj.value("take_profit_pct", bot.take_profit_pct);
        bot.max_positions = bj.value("max_positions", bot.max_positions);
        bot.cooldown_sec = bj.value("cooldown_sec", bot.cooldown_sec);
        bot.research_sec = bj.value("research_sec", bot.research_sec);
        bot.auto_discover = bj.value("auto_discover", bot.auto_discover);
        bot.discover_sec = bj.value("discover_sec", bot.discover_sec);
        bot.discover_min_sentiment = bj.value("discover_min_sentiment", bot.discover_min_sentiment);
        bot.swing_window_sec = bj.value("swing_window_sec", bot.swing_window_sec);
        bot.aggressiveness = bj.value("aggressiveness", bot.aggressiveness);
        bot.profit_lock_dollars = bj.value("profit_lock_dollars", bot.profit_lock_dollars);
        bot.min_loss_exit_age_sec = bj.value("min_loss_exit_age_sec", bot.min_loss_exit_age_sec);
        bot.panic_loss_pct = bj.value("panic_loss_pct", bot.panic_loss_pct);
        bot.panic_loss_dollars = bj.value("panic_loss_dollars", bot.panic_loss_dollars);
        bot.trend_reversal_dollars = bj.value("trend_reversal_dollars", bot.trend_reversal_dollars);
        bot.trend_reversal_pct = bj.value("trend_reversal_pct", bot.trend_reversal_pct);
        bot.trend_reversal_arm_dollars = bj.value("trend_reversal_arm_dollars", bot.trend_reversal_arm_dollars);
        bot.fast_drop_dollars = bj.value("fast_drop_dollars", bot.fast_drop_dollars);
        bot.fast_drop_window_sec = bj.value("fast_drop_window_sec", bot.fast_drop_window_sec);
    }

    if (j.contains("ga")) {
        auto& gj = j["ga"];
        std::vector<Genome> population;
        if (gj.contains("population")) {
            for (auto& pj : gj["population"]) population.push_back(genomeFromJson(pj));
        }
        auto trainFit = gj.value("train_fitness", std::vector<std::vector<double>>{});
        auto valFit = gj.value("validation_fitness", std::vector<std::vector<double>>{});
        bot.tuner.restore(population, trainFit, valFit,
                          gj.value("trade_count", 0), gj.value("best_idx", 0),
                          gj.value("trades_since_evolve", 0), gj.value("generation", 0));
    }

    return true;
}
