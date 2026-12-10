#include "UiApp.h"
#include "imgui.h"
#include "Theme.h"
#include "brokers/AlpacaBroker.h"
#include "brokers/AlpacaV2Broker.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
#include <mutex>

namespace {
std::mutex g_pending_mutex;
std::vector<std::function<void()>> g_pending; // main-thread callbacks from bg threads

void postToMainThread(std::function<void()> fn) {
    std::lock_guard<std::mutex> lk(g_pending_mutex);
    g_pending.push_back(std::move(fn));
}

void drainMainThreadQueue() {
    std::vector<std::function<void()>> todo;
    {
        std::lock_guard<std::mutex> lk(g_pending_mutex);
        todo.swap(g_pending);
    }
    for (auto& fn : todo) fn();
}
} // namespace

void LiveTicker::setAnchor(double p, double change) {
    anchor_price = p;
    anchor_change = change;
    prev_close = p - change;
    band = std::max(anchor_price * 0.004, 0.01);
    step = std::max(band * 0.02, 0.001);
    price = price == 0 ? p : (price * 0.3 + anchor_price * 0.7);
}

double LiveTicker::tick() {
    if (paused) return price;
    std::normal_distribution<double> gauss(0, step);
    double pull = (anchor_price - price) * 0.05;
    double shock = gauss(rng);
    price += pull + shock + drift * step;
    double lo = anchor_price - band, hi = anchor_price + band;
    if (price < lo) { price = lo + std::abs(shock); drift = std::abs(drift); }
    else if (price > hi) { price = hi - std::abs(shock); drift = -std::abs(drift); }
    return price;
}

UiApp::UiApp(BrokerInterface& broker, MarketData& market, AutoTraderBot& bot,
            MarketCache& market_cache, DecisionManager& decisions)
    : broker_(&broker), market_(market), bot_(bot), market_cache_(market_cache),
      decisions_(decisions) {
    bot_.open_symbol_cb = [this](const std::string& sym, bool select) {
        postToMainThread([this, sym, select]() { openSymbol(sym, select); });
    };
    bot_.open_symbols_cb = [this]() { return openSymbols(); };
    bot_.setManualOverride(manual_overrides_);
}

void UiApp::setBroker(BrokerInterface& broker) {
    broker_ = &broker;
    bot_.setBroker(broker);
    // Keep the dropdown's displayed selection in sync -- callers like
    // main.cpp's "default to Alpaca Paper if configured" call this
    // directly rather than going through the dropdown's Selectable
    // click handler, so active_broker_idx_ needs updating here too or
    // the label would show "Paper (local)" while broker_ actually
    // points at Alpaca.
    for (int i = 0; i < static_cast<int>(registered_brokers_.size()); ++i) {
        if (registered_brokers_[i].broker == &broker) {
            active_broker_idx_ = i;
            break;
        }
    }
}

void UiApp::registerBroker(const std::string& label, BrokerInterface& broker, bool is_remote) {
    registered_brokers_.push_back({label, &broker, is_remote});
    if (active_broker_idx_ < 0) {
        active_broker_idx_ = static_cast<int>(registered_brokers_.size()) - 1;
    }
}

void UiApp::registerClassicBot(ClassicSwingBot& classic) {
    classic_bot_ = &classic;
    classic_bot_->open_symbol_cb = [this](const std::string& sym, bool select) {
        postToMainThread([this, sym, select]() { openSymbol(sym, select); });
    };
    classic_bot_->setManualOverride(manual_overrides_);
}

void UiApp::registerVolAdaptiveBot(VolAdaptiveBot& vol) {
    vol_bot_ = &vol;
    vol_bot_->setManualOverride(manual_overrides_);
    vol_bot_->open_symbol_cb = [this](const std::string& sym, bool select) {
        postToMainThread([this, sym, select]() { openSymbol(sym, select); });
    };
}

void UiApp::drawStrategySelector() {
    if (!classic_bot_ && !vol_bot_) return; // neither optional strategy registered -- behave exactly as before
    ImGui::SameLine(0, 24);
    ImGui::TextDisabled("Strategy:");
    ImGui::SameLine();
    auto labelFor = [](ActiveStrategy s) {
        switch (s) {
            case ActiveStrategy::Classic: return "Classic (Python port)";
            case ActiveStrategy::VolAdaptive: return "Vol-Adaptive";
            case ActiveStrategy::Original: return "Original";
            default: return "Current";
        }
    };
    ImGui::SetNextItemWidth(170);
    if (ImGui::BeginCombo("##strategy_select", labelFor(active_strategy_))) {
        bool currentSelected = active_strategy_ == ActiveStrategy::Current;
        if (ImGui::Selectable("Current", currentSelected)) active_strategy_ = ActiveStrategy::Current;
        if (currentSelected) ImGui::SetItemDefaultFocus();

        bool originalSelected = active_strategy_ == ActiveStrategy::Original;
        if (ImGui::Selectable("Original", originalSelected)) active_strategy_ = ActiveStrategy::Original;
        if (originalSelected) ImGui::SetItemDefaultFocus();

        if (classic_bot_) {
            bool classicSelected = active_strategy_ == ActiveStrategy::Classic;
            if (ImGui::Selectable("Classic (Python port)", classicSelected)) active_strategy_ = ActiveStrategy::Classic;
            if (classicSelected) ImGui::SetItemDefaultFocus();
        }
        if (vol_bot_) {
            bool volSelected = active_strategy_ == ActiveStrategy::VolAdaptive;
            if (ImGui::Selectable("Vol-Adaptive", volSelected)) active_strategy_ = ActiveStrategy::VolAdaptive;
            if (volSelected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    Theme::hint("\"Current\" is the swing-range strategy as it's evolved in this "
               "C++ port (5min-low/high targeting, trend-reversal trailing stop, "
               "account-wide risk limits). \"Classic\" is a verbatim port of the "
               "original Python app's strategy, before those changes -- plain "
               "swing-high/low targeting and a straightforward percentage "
               "stop-loss. \"Vol-Adaptive\" scales buy/sell targets to each "
               "symbol's own recent volatility instead of a fixed buffer %, and "
               "refuses to buy unless the implied spread clears a minimum "
               "profit threshold. \"Original\" mirrors the Current/Paper "
               "strategy through whichever broker is active, including Alpaca. "
               "Switching does not affect open positions or orders; it "
               "only changes which strategy acts going forward.");
}

void UiApp::pollRemoteBrokerInBackground() {
    // Alpaca-specific for now (the only remote broker that's actually
    // wired up and selectable) -- dynamic_cast rather than adding a
    // "fetch/apply" split to BrokerInterface itself, since that split
    // is an implementation detail of brokers whose process() happens
    // to make a network call, not something every BrokerInterface
    // implementation needs to expose.
    auto* alpaca = dynamic_cast<AlpacaBroker*>(broker_);
    auto* alpacaV2 = alpaca ? nullptr : dynamic_cast<AlpacaV2Broker*>(broker_);
    if (!alpaca && !alpacaV2) return;

    std::vector<std::string> syms;
    for (auto& [sym, s] : symbols_) syms.push_back(sym);
    if (syms.empty()) return;

    if (alpacaV2) {
        // AlpacaV2Broker's realized_pnl/cash are its own incremental
        // bookkeeping (PaperBroker-style) -- no applyAccountUpdate()
        // exists or should exist here (see AlpacaV2Broker.h's header
        // comment for why re-deriving from /account was the root cause
        // of AlpacaBroker's whole bug history). Only orders + positions
        // need polling.
        broker_poll_in_flight_ = true;
        std::thread([this, alpacaV2, syms]() {
            std::string symbolList;
            for (size_t i = 0; i < syms.size(); ++i) {
                if (i) symbolList += ",";
                symbolList += syms[i];
            }
            std::string body = alpacaV2->fetchOrdersJson(symbolList);
            postToMainThread([this, alpacaV2, body]() {
                if (!body.empty()) alpacaV2->applyOrderUpdates("", body);
            });
            std::string posBody = alpacaV2->fetchPositionsJson();
            postToMainThread([this, alpacaV2, posBody]() {
                if (!posBody.empty()) alpacaV2->applyPositionUpdates(posBody);
            });
            postToMainThread([this]() { broker_poll_in_flight_ = false; });
        }).detach();
        return;
    }

    broker_poll_in_flight_ = true;
    std::thread([this, alpaca, syms]() {
        // One batched request for ALL open symbols instead of one
        // sequential request per symbol -- with many tickers open,
        // the old per-symbol loop meant a single 5s poll cycle could
        // take many seconds of sequential network round-trips on this
        // one background thread, confirmed live as sustained 50%+ CPU
        // and a genuinely frozen-feeling UI. Alpaca's /orders?symbols=
        // accepts a comma-separated list, and applyOrderUpdates()
        // doesn't actually use its own `symbol` argument for matching
        // (it's purely by order id), so this works through the exact
        // same path unmodified.
        std::string symbolList;
        for (size_t i = 0; i < syms.size(); ++i) {
            if (i) symbolList += ",";
            symbolList += syms[i];
        }
        std::string body = alpaca->fetchOrdersJson(symbolList);
        postToMainThread([this, alpaca, body]() {
            if (!body.empty()) alpaca->applyOrderUpdates("", body);
        });
        // Reconcile the local position mirror against Alpaca's real
        // /positions on the same cadence -- see AlpacaBroker.h's
        // applyPositionUpdates() comment for why this matters: without
        // it, a missed/partially-raced fill permanently desyncs the
        // local share count from reality, which can silently stop
        // profit-lock/panic/TP from ever firing on a real, profitable
        // position (evaluate()'s `pos.shares > 0` branch never runs if
        // the stale local mirror thinks the position is flat).
        std::string posBody = alpaca->fetchPositionsJson();
        postToMainThread([this, alpaca, posBody]() {
            if (!posBody.empty()) alpaca->applyPositionUpdates(posBody);
        });
        // Re-fetch cash/realized_pnl directly from Alpaca's real
        // /account on the same cadence, same reasoning as positions
        // above -- see AlpacaBroker.h's applyAccountUpdate() comment.
        std::string acctBody = alpaca->fetchAccountJson();
        postToMainThread([this, alpaca, acctBody]() {
            if (!acctBody.empty()) alpaca->applyAccountUpdate(acctBody);
        });
        postToMainThread([this]() { broker_poll_in_flight_ = false; });
    }).detach();
}

void UiApp::pollLiveAlpacaQuotes() {
    if (!live_alpaca_quote_fetcher_) return;
    for (auto& [sym, s] : symbols_) {
        if (live_alpaca_fetch_in_flight_.count(sym)) continue;
        live_alpaca_fetch_in_flight_.insert(sym);
        std::thread([this, sym]() {
            double price = 0.0;
            try {
                price = live_alpaca_quote_fetcher_(sym);
            } catch (...) {
                price = 0.0;
            }
            postToMainThread([this, sym, price]() {
                live_alpaca_fetch_in_flight_.erase(sym);
                auto it = symbols_.find(sym);
                if (it == symbols_.end()) return;
                if (price > 0.0) {
                    it->second.live_alpaca_ticker.setAnchor(price, 0.0);
                    it->second.has_live_alpaca_quote = true;
                }
            });
        }).detach();
    }
}

bool UiApp::activeBrokerIsRemote() const {
    if (active_broker_idx_ < 0 || active_broker_idx_ >= static_cast<int>(registered_brokers_.size())) {
        return false;
    }
    return registered_brokers_[active_broker_idx_].is_remote;
}

double UiApp::strategyEvaluationPrice(const std::string& symbol,
                                      double fallback) const {
    if (!activeBrokerIsRemote()) return fallback;

    // LiveTicker is only a display aid. Feeding its random walk into a real
    // Alpaca strategy makes a synthetic uptick trigger a buy/sell decision
    // at a price the exchange never quoted. A remote strategy gets the last
    // real provider quote instead; no anchor means there is no safe price
    // on which to evaluate this tick.
    double anchor = 0.0;
    if (!market_cache_.anchorPrice(symbol, anchor)) return 0.0;
    return anchor;
}

double UiApp::positionMarkPrice(const std::string& symbol,
                                double fallback) const {
    if (!activeBrokerIsRemote()) return fallback;
    Quote quote;
    if (!market_cache_.anchorQuote(symbol, quote)) return fallback;
    if (quote.has_bid_ask && !quote.bid_ask_estimated && quote.bid > 0.0) {
        return quote.bid;
    }
    return quote.price > 0.0 ? quote.price : fallback;
}

void UiApp::drawBrokerSelector() {
    if (registered_brokers_.empty()) return;

    const std::string& activeLabel = registered_brokers_[active_broker_idx_].label;
    ImGui::TextDisabled("Broker:");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(180);
    if (ImGui::BeginCombo("##broker_select", activeLabel.c_str())) {
        for (int i = 0; i < static_cast<int>(registered_brokers_.size()); ++i) {
            bool selected = (i == active_broker_idx_);
            if (ImGui::Selectable(registered_brokers_[i].label.c_str(), selected)) {
                if (i != active_broker_idx_) {
                    active_broker_idx_ = i;
                    setBroker(*registered_brokers_[i].broker);
                }
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    Theme::hint("Switches which account places real orders \xE2\x80\x94 Paper "
               "is a local simulation with no network calls; Alpaca Paper/Live "
               "route through Alpaca's actual API (Live uses real money) and "
               "are polled for order status every few seconds in the "
               "background instead of instantly, like Paper. Switching clears "
               "the bot's cooldown/open-trade tracking since those reference "
               "the previous broker's orders.");

    ImGui::SameLine(0, 16);
    if (ImGui::Button("Configure Alpaca...")) {
        AlpacaCredentials existing = AlpacaCredentials::load();
        std::snprintf(alpaca_paper_key_buf_, sizeof(alpaca_paper_key_buf_), "%s", existing.api_key.c_str());
        std::snprintf(alpaca_paper_secret_buf_, sizeof(alpaca_paper_secret_buf_), "%s", existing.api_secret.c_str());
        std::snprintf(alpaca_live_key_buf_, sizeof(alpaca_live_key_buf_), "%s", existing.live_api_key.c_str());
        std::snprintf(alpaca_live_secret_buf_, sizeof(alpaca_live_secret_buf_), "%s", existing.live_api_secret.c_str());
        alpaca_creds_save_msg_.clear();
        want_open_alpaca_creds_modal_ = true;
    }
    Theme::hint("Enter your Alpaca Paper and/or Live API key/secret -- "
               "no need to hand-edit any config file. Takes effect on "
               "the next launch (brokers are set up once at startup).");
    drawAlpacaCredentialsModal();
}

void UiApp::drawAlpacaCredentialsModal() {
    if (want_open_alpaca_creds_modal_) {
        ImGui::OpenPopup("alpaca_creds_modal");
        want_open_alpaca_creds_modal_ = false;
    }
    if (ImGui::BeginPopupModal("alpaca_creds_modal", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Alpaca API Credentials");
        ImGui::TextDisabled("Get these from your Alpaca dashboard (alpaca.markets) --");
        ImGui::TextDisabled("Paper and Live each have their OWN separate key pair.");
        ImGui::Separator();

        ImGui::TextColored(Theme::AccentAlt, "Paper (sandbox, fake money)");
        ImGui::SetNextItemWidth(320);
        ImGui::InputText("API Key##paper", alpaca_paper_key_buf_, sizeof(alpaca_paper_key_buf_));
        ImGui::SetNextItemWidth(320);
        ImGui::InputText("API Secret##paper", alpaca_paper_secret_buf_, sizeof(alpaca_paper_secret_buf_),
                        ImGuiInputTextFlags_Password);

        ImGui::Separator();
        ImGui::TextColored(Theme::Down, "Live (real money)");
        ImGui::SetNextItemWidth(320);
        ImGui::InputText("API Key##live", alpaca_live_key_buf_, sizeof(alpaca_live_key_buf_));
        ImGui::SetNextItemWidth(320);
        ImGui::InputText("API Secret##live", alpaca_live_secret_buf_, sizeof(alpaca_live_secret_buf_),
                        ImGuiInputTextFlags_Password);
        Theme::hint("Leave blank if you don't want Live trading available at all.");

        ImGui::Separator();
        if (!alpaca_creds_save_msg_.empty()) {
            ImGui::TextColored(Theme::Up, "%s", alpaca_creds_save_msg_.c_str());
        }

        if (Theme::accentButton("Save")) {
            AlpacaCredentials creds;
            creds.api_key = alpaca_paper_key_buf_;
            creds.api_secret = alpaca_paper_secret_buf_;
            creds.live_api_key = alpaca_live_key_buf_;
            creds.live_api_secret = alpaca_live_secret_buf_;
            try {
                creds.save();
                alpaca_creds_save_msg_ = "Saved. Restart the app for this to take effect.";
            } catch (const std::exception& e) {
                alpaca_creds_save_msg_ = std::string("Save failed: ") + e.what();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Close")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

std::set<std::string> UiApp::openSymbols() {
    std::set<std::string> out;
    for (auto& [sym, _] : symbols_) out.insert(sym);
    return out;
}

void UiApp::openSymbol(const std::string& symbolIn, bool select) {
    std::string symbol = symbolIn;
    std::transform(symbol.begin(), symbol.end(), symbol.begin(), ::toupper);
    if (symbol.empty()) return;
    if (symbols_.count(symbol)) {
        if (select) selected_symbol_ = symbol;
        return;
    }
    SymbolState s;
    s.symbol = symbol;
    s.opened_ts = std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    symbols_[symbol] = s;
    if (select) selected_symbol_ = symbol;
    requestQuote(symbol, true);
}

void UiApp::requestQuote(const std::string& symbol, bool full) {
    if (quote_request_queued_.insert(symbol).second) {
        pending_quote_requests_.emplace_back(symbol, full);
    } else if (full) {
        for (auto& request : pending_quote_requests_) {
            if (request.first == symbol) request.second = true;
        }
    }
}

void UiApp::dispatchNextQuoteRequest() {
    double now = std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    // Watchdog: free any slot that's been stuck far longer than any
    // legitimate request could take. The stuck thread (if it ever does
    // complete) finds its symbol's postToMainThread callback still
    // safe to run, just redundant.
    for (auto it = quote_requests_in_flight_.begin(); it != quote_requests_in_flight_.end();) {
        if (now - it->second >= kQuoteDispatchWatchdogSec) {
            it = quote_requests_in_flight_.erase(it);
        } else {
            ++it;
        }
    }

    while (static_cast<int>(quote_requests_in_flight_.size()) < kMaxConcurrentQuoteRequests &&
           !pending_quote_requests_.empty()) {
        auto [symbol, full] = pending_quote_requests_.front();
        pending_quote_requests_.pop_front();
        quote_requests_in_flight_[symbol] = now;
        fetchQuoteInBackground(symbol, full);
    }
}

void UiApp::fetchQuoteInBackground(const std::string& symbol, bool full) {
    std::thread([this, symbol, full]() {
        Quote q;
        bool gotQuote = false;
        auto* alpaca = dynamic_cast<AlpacaBroker*>(broker_);
        auto* alpacaV2 = alpaca ? nullptr : dynamic_cast<AlpacaV2Broker*>(broker_);

        auto fetchAlpacaQuote = [&]() -> bool {
            if (!alpaca && !alpacaV2) return false;
            if (alpaca && !alpaca->isReady()) return false;
            if (alpacaV2 && !alpacaV2->isReady()) return false;
            try {
                Quote aq = alpaca ? alpaca->fetchMarketQuote(symbol) : alpacaV2->fetchMarketQuote(symbol);
                if (aq.price <= 0) return false;
                // Preserve previous_close from an already-fetched Yahoo
                // quote (the `full` path above) if we have one, else fall
                // back to whatever this symbol's cached anchor already
                // knows (market_cache_ is the thread-safe store every
                // periodic poll already reads/writes, so it survives
                // across calls to this function unlike a local variable)
                // -- Alpaca's quote endpoint has no previous-close field
                // of its own, and change/pct were previously hardcoded to
                // 0.0 unconditionally, which meant every Alpaca-sourced
                // quote showed ZERO %/$ change no matter how much the
                // real price had actually moved, on EVERY poll (not just
                // the first) since setAnchor() re-derives prev_close from
                // change on every single call.
                double prevClose = gotQuote ? q.previous_close : 0.0;
                if (prevClose <= 0.0) {
                    Quote cachedAnchor;
                    if (market_cache_.anchorQuote(symbol, cachedAnchor) &&
                        cachedAnchor.previous_close > 0.0) {
                        prevClose = cachedAnchor.previous_close;
                    }
                }
                if (!gotQuote) q = Quote{};
                q.symbol = symbol;
                q.price = aq.price;
                q.bid = aq.bid;
                q.ask = aq.ask;
                q.bid_size = aq.bid_size;
                q.ask_size = aq.ask_size;
                q.has_bid_ask = aq.has_bid_ask;
                q.bid_ask_estimated = aq.bid_ask_estimated;
                q.previous_close = prevClose;
                q.change = prevClose > 0.0 ? aq.price - prevClose : 0.0;
                q.pct = prevClose > 0.0 ? (aq.price - prevClose) / prevClose * 100.0 : 0.0;
                q.source = DataSource::Live;
                q.fetched_at = aq.fetched_at;
                gotQuote = true;
                return true;
            } catch (...) {
                return false;
            }
        };

        // For a remote broker, prefer that broker's own last-trade feed.
        // A Yahoo quote and Alpaca's executable market can differ enough
        // around a cap crossing to create a false instant-buy trigger.
        // On an initial/full request, keep Yahoo's history for the chart,
        // but replace its price with Alpaca's price when available.
        if (full) {
            try {
                q = market_.quote(symbol, "1d", "1m", true);
                gotQuote = true;
            } catch (...) {
                // Alpaca can still provide a price-only quote below.
            }
            fetchAlpacaQuote();
        } else {
            fetchAlpacaQuote();
        }

        if (!gotQuote) {
            try {
                q = market_.quote(symbol, "1d", full ? "1m" : "5m", full);
                gotQuote = true;
            } catch (const std::exception& e) {
                std::fprintf(stderr, "[QUOTE DEBUG] %s: both Alpaca and Yahoo failed -- %s\n",
                             symbol.c_str(), e.what());
            } catch (...) {
                std::fprintf(stderr, "[QUOTE DEBUG] %s: both Alpaca and Yahoo failed -- unknown error\n",
                             symbol.c_str());
            }
        }
        if (gotQuote) {
            postToMainThread([this, symbol, q]() {
                auto it = symbols_.find(symbol);
                if (it == symbols_.end()) return;
                SymbolState& s = it->second;
                s.last_price = q.price;
                s.has_quote = true;
                last_prices_[symbol] = q.price;

                // Keep a narrow, valid Alpaca bid/ask as the executable
                // quote. The old path stripped every provider quote and
                // replaced it with a synthetic 120s-low/5min-high estimate;
                // that estimate is useful for a chart but is not a price
                // at which Alpaca can actually fill an order. Reject only
                // missing/absurdly-wide quotes, and let the history helper
                // mark those as estimated for display.
                if (q.has_bid_ask && !q.bid_ask_estimated) {
                    market_cache_.updateAnchor(symbol, q);
                } else {
                    Quote qWithoutExecutableBidAsk = q;
                    qWithoutExecutableBidAsk.bid = qWithoutExecutableBidAsk.ask = 0.0;
                    qWithoutExecutableBidAsk.has_bid_ask = false;
                    qWithoutExecutableBidAsk.bid_ask_estimated = true;
                    market_cache_.updateAnchor(symbol, qWithoutExecutableBidAsk);
                }
                market_cache_.updateCurrentPrice(symbol, q.price, DataSource::Live);
                s.ticker.setAnchor(q.price, q.change);
                if (q.has_history) {
                    s.prices.assign(q.history.begin(), q.history.end());
                    // history[] has no per-point timestamp (only bars[]
                    // does, and it's a different length/cadence) — space
                    // these back from now at the live-tick interval so
                    // price_timestamps stays index-aligned with prices.
                    // Only the live tail matters for marker placement;
                    // this backfill just keeps array sizes in sync.
                    s.price_timestamps.clear();
                    double now = std::chrono::duration<double>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
                    for (size_t i = 0; i < s.prices.size(); ++i) {
                        s.price_timestamps.push_back(
                            now - (s.prices.size() - 1 - i) * 0.3);
                    }
                }
                quote_request_queued_.erase(symbol);
                quote_requests_in_flight_.erase(symbol);
            });
        } else {
            postToMainThread([this, symbol]() {
                quote_request_queued_.erase(symbol);
                quote_requests_in_flight_.erase(symbol);
            });
        }
        // If gotQuote is still false here, both Yahoo and (if
        // applicable) Alpaca failed for this symbol this cycle --
        // same silent tolerance the original Yahoo-only version had,
        // same as the Python app's fallback-to-Stooq/soft-fail
        // behavior for quote polls.
    }).detach();
}

void UiApp::tick(double dt) {
    drainMainThreadQueue();

    // Serialize quote traffic. A single worker fetches one symbol at a
    // time, dispatched every 250ms, so opening dozens of symbols cannot
    // spawn hundreds of simultaneous Alpaca/Yahoo requests or flood the
    // main-thread callback queue.
    quote_dispatch_accum_ += dt;
    if (quote_dispatch_accum_ >= 0.25) {
        quote_dispatch_accum_ = 0.0;
        dispatchNextQuoteRequest();
    }

    live_tick_accum_ += dt;
    if (live_tick_accum_ >= 0.3) {
        live_tick_accum_ = 0;
        for (auto& [sym, s] : symbols_) {
            if (s.has_live_alpaca_quote) s.live_alpaca_ticker.tick();
            if (!s.has_quote) continue;
            double px = s.ticker.tick();
            double displayed_price = px;
            // s.ticker is already re-anchored to the last real quote on
            // every poll (see requestQuote()'s setAnchor() call) and
            // smoothly simulates between polls from there -- it does NOT
            // need to be overwritten with MarketCache's anchor here.
            // anchorPrice() returns the raw last-polled quote price
            // verbatim (flat until the next ~15s poll), which is a much
            // less current number than the ticker's own continuously
            // updated value and made the UI/bot see a stale price far
            // behind the real market (e.g. RBLX showing $64.50 "live"
            // while the real ask was $65.46) -- exactly the kind of gap
            // that silently prevented resting limit orders from ever
            // actually crossing the real market and filling.
            last_prices_[sym] = displayed_price;
            market_cache_.updateCurrentPrice(
                sym, displayed_price,
                activeBrokerIsRemote() ? DataSource::Live : DataSource::Simulated);
            double tick_now = std::chrono::duration<double>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            s.prices.push_back(px);
            s.price_timestamps.push_back(tick_now);
            while (s.prices.size() > 600) s.prices.pop_front();
            while (s.price_timestamps.size() > 600) s.price_timestamps.pop_front();
            // Bid/Ask's 120s/5min window reads from this buffer, NOT
            // prices[]/price_timestamps[] above -- see SymbolState's
            // live_ticks comment for why those can't be trusted for
            // this (Yahoo's history backfill at symbol-open gets fake
            // recent timestamps stamped on real but day-old prices).
            s.live_ticks.push_back(px);
            s.live_tick_timestamps.push_back(tick_now);
            while (s.live_ticks.size() > 1200) s.live_ticks.pop_front(); // ~5min cushion at 0.3s/tick, generous
            while (s.live_tick_timestamps.size() > 1200) s.live_tick_timestamps.pop_front();
            // PaperBroker/BacktestBroker's process() is pure local
            // computation (a map lookup and some arithmetic) -- free
            // to call every 0.3s. A remote broker's process() makes a
            // real HTTP request; calling THAT every 0.3s on this
            // (main GUI) thread is what made Alpaca mode stutter, so
            // remote brokers are excluded here and polled separately
            // on a slower, background-threaded cadence instead (see
            // pollRemoteBrokerInBackground() below).
            if (!activeBrokerIsRemote()) broker_->process(sym, px);
        }
    }

    if (activeBrokerIsRemote()) {
        broker_poll_accum_ += dt;
        if (broker_poll_accum_ >= 5.0 && !broker_poll_in_flight_) {
            broker_poll_accum_ = 0;
            pollRemoteBrokerInBackground();
        }
    }

    quote_poll_accum_ += dt;
    // Remote brokers display the REAL anchor quote (positionMarkPrice()),
    // not the local ticker's animated random walk -- that number only
    // changes when this poll actually refreshes it, so a 15s cadence
    // (fine for the simulated/animated local-mode display) made every
    // remote-broker price look frozen for up to 15s at a time, far
    // longer than the real market actually sits still. 3s is still
    // gentle on Alpaca's real/paper API (no meaningful rate-limit
    // concern at this volume) and makes the displayed price change
    // roughly as often as the real market does.
    double quotePollIntervalSec = activeBrokerIsRemote() ? 3.0 : 15.0;
    if (quote_poll_accum_ >= quotePollIntervalSec) {
        quote_poll_accum_ = 0;
        for (auto& [sym, s] : symbols_) requestQuote(sym, false);
    }

    live_alpaca_poll_accum_ += dt;
    if (live_alpaca_poll_accum_ >= 3.0) {
        live_alpaca_poll_accum_ = 0;
        pollLiveAlpacaQuotes();
    }

    equity_sample_accum_ += dt;
    if (equity_sample_accum_ >= 30.0) {
        equity_sample_accum_ = 0;
        sampleEquity();
    }

    bid_ask_refresh_accum_ += dt;
    if (bid_ask_refresh_accum_ >= 60.0) {
        bid_ask_refresh_accum_ = 0;
        refreshBidAskFromHistory();
    }

    bot_tick_accum_ += dt;
    if (bot_tick_accum_ >= 0.5) {
        bot_tick_accum_ = 0;
        // Only one strategy evaluates per tick -- whichever the
        // dropdown has selected. Switching strategies does not touch
        // any bot's existing open orders/positions; it only changes
        // which one keeps acting going forward.
        if (active_strategy_ == ActiveStrategy::Original) {
            bot_.maybeDiscover();
            bot_.maybeDiscoverVolatile();
            for (auto& [sym, s] : symbols_) {
                auto it = last_prices_.find(sym);
                if (it == last_prices_.end()) continue;
                double evaluation_price = strategyEvaluationPrice(sym, it->second);
                // No isTradable() skip here -- AutoTraderBot::evaluate()
                // already has its OWN internal dataStale handling that
                // correctly allows exits (profit-lock, panic, etc.)
                // while only blocking NEW entries on stale data (see its
                // own "Phase 3 safety requirement" comment). This outer
                // gate used to additionally skip calling evaluate() at
                // all when stale, which silently blocked EVERY exit
                // check too, not just new entries -- confirmed live:
                // APP sat at +$5.80 unrealized on Alpaca Paper, well
                // above the $0.50 profit-lock threshold, and never sold
                // because evaluate() was never even reached for it.
                bot_.evaluate(sym, evaluation_price);
            }
        } else if (active_strategy_ == ActiveStrategy::Classic && classic_bot_) {
            classic_bot_->maybeDiscover();
            for (auto& [sym, s] : symbols_) {
                auto it = last_prices_.find(sym);
                if (it == last_prices_.end()) continue;
                double evaluation_price = strategyEvaluationPrice(sym, it->second);
                if (activeBrokerIsRemote()) {
                    // LiveTicker is intentionally synthetic between quote
                    // polls. It is fine for the chart, but a synthetic
                    // dip must never trigger a real Alpaca order.
                    if (!market_cache_.isTradable(sym)) continue; // fresh-anchor gate only -- do NOT overwrite evaluation_price with the stale anchor quote; the live/current price is what the bot must act on
                }
                classic_bot_->evaluate(sym, evaluation_price);
            }
        } else if (active_strategy_ == ActiveStrategy::VolAdaptive && vol_bot_) {
            vol_bot_->maybeDiscover();
            for (auto& [sym, s] : symbols_) {
                auto it = last_prices_.find(sym);
                if (it == last_prices_.end()) continue;
                double evaluation_price = strategyEvaluationPrice(sym, it->second);
                if (activeBrokerIsRemote()) {
                    if (!market_cache_.isTradable(sym)) continue; // fresh-anchor gate only -- do NOT overwrite evaluation_price with the stale anchor quote; the live/current price is what the bot must act on
                }
                vol_bot_->evaluate(sym, evaluation_price);
            }
        } else {
            bot_.maybeDiscover();
            bot_.maybeDiscoverVolatile();
            for (auto& [sym, s] : symbols_) {
                auto it = last_prices_.find(sym);
                if (it == last_prices_.end()) continue;
                double evaluation_price = strategyEvaluationPrice(sym, it->second);
                // See the ActiveStrategy::Original branch's comment --
                // no isTradable() skip here either, same reasoning.
                bot_.evaluate(sym, evaluation_price);
            }
        }
        // Same remote-vs-local split as the live_tick_accum_ block
        // above: PaperBroker's process() is free, AlpacaBroker's is a
        // real network call this missed on the first pass of the
        // Alpaca-slowness fix (it bypassed the activeBrokerIsRemote()
        // guard entirely, still firing every 0.5s per open position --
        // the actual remaining cause of the multi-second freezes).
        if (!activeBrokerIsRemote()) {
            for (auto& [sym, pos] : broker_->acct().positions) {
                auto it = last_prices_.find(sym);
                if (it != last_prices_.end()) broker_->process(sym, it->second);
            }
        }
    }
}

void UiApp::draw() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_NoBringToFrontOnFocus);

    ImGui::TextColored(Theme::Accent, "C++ TRADER");
    ImGui::SameLine();
    ImGui::TextDisabled("  REAL-TIME SANDBOX");
    ImGui::SameLine(0, 24);
    drawBrokerSelector();
    drawStrategySelector();
    ImGui::Separator();

    // Bid/Ask needs 5 real minutes of clean live ticks per symbol
    // before it's trustworthy (see refreshBidAskFromHistory()'s
    // comment) -- this bar shows whichever open symbol still has the
    // most warm-up time left, so it's visible at a glance when Bid/Ask
    // is still "-" because it's genuinely not ready yet, not because
    // of a bug.
    {
        double now = std::chrono::duration<double>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        double maxRemaining = 0.0;
        int warmingCount = 0;
        for (auto& [sym, s] : symbols_) {
            double remaining = 300.0 - (now - s.opened_ts);
            if (remaining > 0.0) {
                ++warmingCount;
                maxRemaining = std::max(maxRemaining, remaining);
            }
        }
        if (warmingCount > 0) {
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                "Bid/Ask warming up: %d symbol%s still building their first clean "
                "5-min window (%.0fs remaining on the newest)",
                warmingCount, warmingCount == 1 ? "" : "s", maxRemaining);
            ImGui::TextColored(Theme::AccentAlt, "%s", buf);
            ImGui::Separator();
        }
    }

    ImGui::SetNextItemWidth(140);
    ImGui::InputTextWithHint("##lookup", "Symbol e.g. AAPL", lookup_buf_,
                             sizeof(lookup_buf_));
    Theme::hint("Type a ticker symbol and click Open (or press Enter) to "
               "add a live tab for it.");
    ImGui::SameLine();
    if (Theme::accentButton("Open") && lookup_buf_[0] != '\0') {
        openSymbol(lookup_buf_, true);
        lookup_buf_[0] = '\0';
    }
    Theme::hint("Opens a new tab for this symbol and starts streaming its price.");
    ImGui::SameLine(0, 24);
    if (Theme::dangerButton("PANIC CLOSE")) {
        ImGui::OpenPopup("Confirm panic close");
    }
    Theme::hint("Cancels every open order and market-sells every open "
               "position immediately, then stops the bot. For getting out "
               "of everything at once.");

    if (ImGui::BeginPopupModal("Confirm panic close", nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Cancel all open orders and market-sell every open");
        ImGui::Text("position in this PAPER account at the last price?");
        ImGui::Separator();
        if (Theme::dangerButton("Yes, panic close", ImVec2(150, 0))) {
            int n = broker_->panicClose(last_prices_);
            bot_.enabled = false;
            ImGui::CloseCurrentPopup();
            // Surfaced in the bot log (not just discarded) so there's
            // visible confirmation something happened -- for a remote
            // broker, the SELL orders placed here are async and won't
            // show as FILLED/closed for a few seconds (see
            // AlpacaBroker::submitLimit/UiApp::pollRemoteBrokerInBackground),
            // so "n orders placed" is the honest immediate signal,
            // not "n positions closed".
            char buf[64];
            std::snprintf(buf, sizeof(buf), "PANIC CLOSE: %d sell order(s) placed", n);
            bot_.log.push_front(buf);
            while (bot_.log.size() > 200) bot_.log.pop_back();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::Separator();

    // Plain ImGui tab bars don't wrap -- past ~10-12 symbols the native
    // tab strip just scrolls sideways behind tiny arrow buttons, making
    // most open tickers neither visible nor clickable. A manually
    // wrapped row of toggle buttons (SameLine() + width check) grows
    // into as many rows as needed instead, so all open symbols (up to
    // ~20 and beyond) stay on-screen and clickable at once.
    {
        float avail = ImGui::GetContentRegionAvail().x;
        float used = 0.0f;
        auto wrapButton = [&](const char* label, bool selected) -> bool {
            ImVec2 sz = ImGui::CalcTextSize(label);
            float w = sz.x + ImGui::GetStyle().FramePadding.x * 2.0f;
            if (used > 0.0f && used + w > avail) {
                used = 0.0f;
            } else if (used > 0.0f) {
                ImGui::SameLine();
            }
            used += w + ImGui::GetStyle().ItemSpacing.x;
            if (selected) {
                ImGui::PushStyleColor(ImGuiCol_Button, Theme::AccentAlt);
            }
            bool clicked = ImGui::Button(label);
            if (selected) ImGui::PopStyleColor();
            return clicked;
        };

        if (wrapButton("Dashboard", show_dashboard_)) {
            show_dashboard_ = true;
        }
        std::string toErase;
        for (auto& [sym, s] : symbols_) {
            ImGui::PushID(sym.c_str());
            bool selected = !show_dashboard_ && selected_symbol_ == sym;
            // Single combined "SYMBOL  x" button/tab instead of a
            // select-button + separate close-button pair -- reads as
            // one pill-shaped tab rather than two side-by-side
            // controls. The x's on-screen position is measured so a
            // click landing on it closes the tab; anywhere else on the
            // same button selects it.
            std::string label = sym + "  \xC3\x97"; // U+00D7 MULTIPLICATION SIGN
            bool clicked = wrapButton(label.c_str(), selected);
            if (clicked) {
                // The button's own rect is only known after wrapButton()
                // actually places it (which row/column it landed on
                // isn't predictable beforehand), so measure the click
                // against ImGui::GetItemRectMin() right after, not a
                // pre-call cursor guess.
                ImVec2 mouse = ImGui::GetIO().MousePos;
                ImVec2 symSize = ImGui::CalcTextSize(sym.c_str());
                ImVec2 btnMin = ImGui::GetItemRectMin();
                float xDividerScreenX = btnMin.x + ImGui::GetStyle().FramePadding.x + symSize.x +
                                       ImGui::CalcTextSize("  ").x;
                if (mouse.x >= xDividerScreenX) {
                    toErase = sym;
                } else {
                    show_dashboard_ = false;
                    selected_symbol_ = sym;
                }
            }
            ImGui::PopID();
        }
        if (!toErase.empty()) {
            std::string sym = toErase;
            postToMainThread([this, sym]() {
                symbols_.erase(sym);
                if (selected_symbol_ == sym) show_dashboard_ = true;
            });
        }
    }
    ImGui::Separator();

    if (show_dashboard_) {
        drawDashboard();
    } else {
        auto it = symbols_.find(selected_symbol_);
        if (it != symbols_.end()) {
            drawSymbolTab(it->second);
        } else {
            show_dashboard_ = true;
        }
    }

    ImGui::End();
}

void UiApp::drawBotPanel() {
    ImGui::BeginChild("bot_panel", ImVec2(0, 260), true);
    ImGui::TextColored(Theme::AccentAlt, "Auto-Trader Bot");

    ImGui::TextColored(bot_.enabled ? Theme::Up : Theme::FgDim,
                       bot_.enabled ? "\xE2\x97\x8F RUNNING" : "\xE2\x97\x8F OFF");
    ImGui::SameLine();
    bool wasEnabled = bot_.enabled;
    bool clicked = wasEnabled ? Theme::dangerButton("STOP BOT")
                              : Theme::buyButton("START BOT");
    if (clicked) bot_.enabled = !bot_.enabled;
    Theme::hint(wasEnabled
        ? "Stops the bot. Open orders stay open; it just won't place new ones."
        : "Starts the swing-range auto-trader with the settings below.");

    ImGui::SameLine(0, 20);

    auto labeledField = [](const char* label, const char* fieldId,
                           double* value, float width, const char* fmt) {
        ImGui::TextUnformatted(label);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width);
        ImGui::InputDouble(fieldId, value, 0, 0, fmt);
    };

    labeledField("Trade size $", "##tradesize", &bot_.trade_dollars, 90, "%.0f");
    Theme::hint("Dollar amount to spend per buy. Share count is this "
               "divided by the limit price.");
    ImGui::SameLine(0, 16);
    labeledField("TP %", "##tp", &bot_.take_profit_pct, 60, "%.1f");
    Theme::hint("Hard take-profit: sell immediately once a position is up "
               "this percent, regardless of swing targets.");
    ImGui::SameLine(0, 16);
    labeledField("Profit lock $", "##profitlock", &bot_.profit_lock_dollars, 80, "%.2f");
    Theme::hint("Sell immediately once a position's unrealized profit "
               "reaches this many dollars, ahead of any other sell rule.");
    ImGui::SameLine(0, 16);
    ImGui::TextUnformatted("Max pos");
    ImGui::SameLine();
    int maxpos = bot_.max_positions;
    ImGui::SetNextItemWidth(60);
    // step=0 so InputInt doesn't draw its own [-][+] buttons (those
    // were eating all the width, leaving no room for the number
    // itself); the shared PANIC CLOSE-style +/- buttons aren't needed
    // here, just a plain numeric field.
    if (ImGui::InputInt("##maxpos", &maxpos, 0, 0)) {
        bot_.max_positions = std::max(1, maxpos);
    }
    Theme::hint("Maximum number of symbols the bot will hold a position in "
               "at the same time.");

    labeledField("Panic %", "##panicpct", &bot_.panic_loss_pct, 60, "%.1f");
    Theme::hint("Hard circuit-breaker: sells immediately, at any position "
               "age, if unrealized loss crosses this percent. Overrides "
               "the usual \"never sell at a loss until 300s old\" rule.");
    ImGui::SameLine(0, 16);
    labeledField("Panic $", "##panicdollars", &bot_.panic_loss_dollars, 90, "%.2f");
    Theme::hint("Same circuit-breaker, but in dollars \xE2\x80\x94 sells "
               "immediately if unrealized loss crosses this amount, "
               "whichever of the two (percent or dollars) triggers first.");
    ImGui::SameLine(0, 16);
    labeledField("Fast drop $", "##fastdropdollars", &bot_.fast_drop_dollars, 70, "%.2f");
    ImGui::SameLine(0, 4);
    double fastDropWindow = bot_.fast_drop_window_sec;
    ImGui::TextUnformatted("in");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(50);
    if (ImGui::InputDouble("##fastdropwindow", &fastDropWindow, 0, 0, "%.0f")) {
        bot_.fast_drop_window_sec = std::max(1.0, fastDropWindow);
    }
    ImGui::SameLine();
    ImGui::TextUnformatted("s");
    Theme::hint("Fast-drop panic: sells immediately if the position's value "
               "has fallen by this many dollars within this many seconds, "
               "even if total unrealized P/L hasn't crossed into a loss at "
               "all yet -- catches a sharp reversal the dollar/percent "
               "panic checks above would miss since those only look at "
               "where P/L stands right now, not how fast it got there.");

    ImGui::TextUnformatted("Aggressiveness");
    ImGui::SameLine();
    float aggr = static_cast<float>(bot_.aggressiveness);
    ImGui::SetNextItemWidth(160);
    if (ImGui::SliderFloat("##aggr", &aggr, 0.0f, 1.0f)) {
        bot_.aggressiveness = aggr;
    }
    Theme::hint("0 = conservative (wider swing buffer, longer cooldown, "
               "won't buy on negative sentiment). 1 = aggressive (tighter "
               "buffer, shorter cooldown, tolerates mildly negative "
               "sentiment). Scales the GA-evolved buffer/cooldown further.");
    ImGui::SameLine(0, 16);
    bool discover = bot_.auto_discover;
    if (ImGui::Checkbox("Auto-discover", &discover)) bot_.auto_discover = discover;
    Theme::hint("When on, periodically scans Yahoo's trending tickers, "
               "scores their headlines, and opens+trades any with clearly "
               "bullish sentiment.");

    ImGui::TextWrapped(
        "Strategy: pure swing-range (last %.0fmin) trading \xE2\x80\x94 rests a BUY "
        "at the actual 5-min low (relaxing to the 120s low after 300s unfilled), "
        "skipped if unreachable vs. the last 120s or if price is already "
        "climbing fast (90s lookback). Once filled, rests a SELL at the 5-min "
        "high (the 120s high instead, once the position has been open 300s+). "
        "A trailing stop exits the instant a still-profitable position retraces "
        "$%.2f or %.1f%% off its peak (once at least $%.2f ahead), so a "
        "reversal doesn't give back the whole gain -- never fires below "
        "breakeven. A separate fast-drop panic sells immediately if value "
        "falls $%.2f within %.0fs, regardless of total P/L. Otherwise never "
        "exits at a loss until %.0fs old (then exits at the best price seen "
        "while holding), except a panic sell at %.1f%% / $%.2f loss which "
        "overrides that at any age. Profit-locks at $%.2f. Gated by a 20-week "
        "trend check, Yahoo headline sentiment, and account-wide risk limits "
        "(daily loss kill switch, per-symbol exposure cap, trade rate limit). "
        "GA: %s",
        bot_.swing_window_sec / 60.0,
        bot_.trend_reversal_dollars, bot_.trend_reversal_pct, bot_.trend_reversal_arm_dollars,
        bot_.fast_drop_dollars, bot_.fast_drop_window_sec,
        bot_.min_loss_exit_age_sec,
        bot_.panic_loss_pct, bot_.panic_loss_dollars,
        bot_.profit_lock_dollars, bot_.tuner.summary().c_str());

    ImGui::Separator();
    ImGui::BeginChild("bot_log", ImVec2(0, 0), false);
    for (auto& line : bot_.log) ImGui::TextUnformatted(line.c_str());
    ImGui::EndChild();
    ImGui::EndChild();
}

void UiApp::drawClassicBotPanel() {
    ImGui::BeginChild("classic_bot_panel", ImVec2(0, 260), true);
    ImGui::TextColored(Theme::AccentAlt, "Classic Swing Bot (Python port)");

    ImGui::TextColored(classic_bot_->enabled ? Theme::Up : Theme::FgDim,
                       classic_bot_->enabled ? "\xE2\x97\x8F RUNNING" : "\xE2\x97\x8F OFF");
    ImGui::SameLine();
    bool wasEnabled = classic_bot_->enabled;
    bool clicked = wasEnabled ? Theme::dangerButton("STOP BOT")
                              : Theme::buyButton("START BOT");
    if (clicked) classic_bot_->enabled = !classic_bot_->enabled;
    Theme::hint(wasEnabled
        ? "Stops the bot. Open orders stay open; it just won't place new ones."
        : "Starts the classic swing-range auto-trader with the settings below.");

    ImGui::SameLine(0, 20);

    auto labeledField = [](const char* label, const char* fieldId,
                           double* value, float width, const char* fmt) {
        ImGui::TextUnformatted(label);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width);
        ImGui::InputDouble(fieldId, value, 0, 0, fmt);
    };

    labeledField("Trade size $", "##ctradesize", &classic_bot_->trade_dollars, 90, "%.0f");
    ImGui::SameLine(0, 16);
    labeledField("TP %", "##ctp", &classic_bot_->take_profit_pct, 60, "%.1f");
    ImGui::SameLine(0, 16);
    labeledField("Stop loss %", "##csl", &classic_bot_->stop_loss_pct, 70, "%.1f");
    Theme::hint("Hard percentage stop-loss -- sells immediately regardless "
               "of position age once unrealized loss crosses this percent. "
               "Simpler than the current strategy's dollar-based panic "
               "circuit breaker.");
    ImGui::SameLine(0, 16);
    labeledField("Profit lock $", "##cprofitlock", &classic_bot_->profit_lock_dollars, 80, "%.2f");

    ImGui::TextUnformatted("Max pos");
    ImGui::SameLine();
    int maxpos = classic_bot_->max_positions;
    ImGui::SetNextItemWidth(60);
    if (ImGui::InputInt("##cmaxpos", &maxpos, 0, 0)) {
        classic_bot_->max_positions = std::max(1, maxpos);
    }
    ImGui::SameLine(0, 16);
    labeledField("Panic $", "##cpanicdollars", &classic_bot_->panic_loss_dollars, 90, "%.2f");
    Theme::hint("Dollar-based panic floor -- sells immediately if unrealized "
               "loss crosses this amount, whichever of stop-loss % or this "
               "triggers first.");

    ImGui::TextUnformatted("Aggressiveness");
    ImGui::SameLine();
    float aggr = static_cast<float>(classic_bot_->aggressiveness);
    ImGui::SetNextItemWidth(160);
    if (ImGui::SliderFloat("##caggr", &aggr, 0.0f, 1.0f)) {
        classic_bot_->aggressiveness = aggr;
    }
    ImGui::SameLine(0, 16);
    bool discover = classic_bot_->auto_discover;
    if (ImGui::Checkbox("Auto-discover##classic", &discover)) classic_bot_->auto_discover = discover;

    ImGui::TextWrapped(
        "Strategy: verbatim port of the original Python app's swing-range "
        "logic, before the current C++ strategy diverged. Rests a BUY below "
        "the 5-min average (skipped if unreachable vs. the last 120s), and "
        "once filled, rests a SELL near the recent swing high. Never exits "
        "at a loss until %.0fs old (then exits at the best price seen while "
        "holding), except a hard stop-loss at %.1f%% / $%.2f which overrides "
        "that at any age. Profit-locks at $%.2f. Gated by a 20-week trend "
        "check and Yahoo headline sentiment. No trend-reversal trailing "
        "stop, no account-wide risk manager -- those are Phase 6-8 "
        "additions this classic mode intentionally omits. GA: %s",
        classic_bot_->min_loss_exit_age_sec,
        classic_bot_->stop_loss_pct, classic_bot_->panic_loss_dollars,
        classic_bot_->profit_lock_dollars, classic_bot_->tuner.summary().c_str());

    ImGui::Separator();
    ImGui::BeginChild("classic_bot_log", ImVec2(0, 0), false);
    for (auto& line : classic_bot_->log) ImGui::TextUnformatted(line.c_str());
    ImGui::EndChild();
    ImGui::EndChild();
}

void UiApp::drawVolAdaptiveBotPanel() {
    ImGui::BeginChild("vol_bot_panel", ImVec2(0, 260), true);
    ImGui::TextColored(Theme::AccentAlt, "Vol-Adaptive Bot");

    ImGui::TextColored(vol_bot_->enabled ? Theme::Up : Theme::FgDim,
                       vol_bot_->enabled ? "\xE2\x97\x8F RUNNING" : "\xE2\x97\x8F OFF");
    ImGui::SameLine();
    bool wasEnabled = vol_bot_->enabled;
    bool clicked = wasEnabled ? Theme::dangerButton("STOP BOT")
                              : Theme::buyButton("START BOT");
    if (clicked) vol_bot_->enabled = !vol_bot_->enabled;
    Theme::hint(wasEnabled
        ? "Stops the bot. Open orders stay open; it just won't place new ones."
        : "Starts the volatility-adaptive auto-trader with the settings below.");

    ImGui::SameLine(0, 20);

    auto labeledField = [](const char* label, const char* fieldId,
                           double* value, float width, const char* fmt) {
        ImGui::TextUnformatted(label);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width);
        ImGui::InputDouble(fieldId, value, 0, 0, fmt);
    };

    labeledField("Trade size $", "##vtradesize", &vol_bot_->trade_dollars, 90, "%.0f");
    ImGui::SameLine(0, 16);
    labeledField("Min profit %", "##vminprofit", &vol_bot_->min_profit_pct, 70, "%.2f");
    Theme::hint("A symbol is skipped entirely unless the implied spread "
               "between its volatility-scaled buy and sell targets clears "
               "this percent -- \"too calm right now to trade profitably,\" "
               "not a forced thin trade. This is what guarantees a real "
               "profit margin exists before any order is placed.");
    ImGui::SameLine(0, 16);
    labeledField("Profit lock $", "##vprofitlock", &vol_bot_->profit_lock_dollars, 80, "%.2f");

    labeledField("k (buy)", "##vkbuy", &vol_bot_->k_buy, 60, "%.2f");
    Theme::hint("Buy target = average - (volatility%% * k_buy). Higher = "
               "lowballs further below average for the same measured "
               "volatility.");
    ImGui::SameLine(0, 16);
    labeledField("k (sell)", "##vksell", &vol_bot_->k_sell, 60, "%.2f");
    Theme::hint("Sell target = average + (volatility%% * k_sell). Higher = "
               "highballs further above average for the same measured "
               "volatility.");
    ImGui::SameLine(0, 16);
    labeledField("Trailing k", "##vtrailk", &vol_bot_->trailing_stop_k, 60, "%.2f");
    Theme::hint("Trailing stop threshold = volatility%% * this. Scales with "
               "each symbol's own volatility instead of a fixed dollar/"
               "percent amount.");

    ImGui::TextUnformatted("Max pos");
    ImGui::SameLine();
    int maxpos = vol_bot_->max_positions;
    ImGui::SetNextItemWidth(60);
    if (ImGui::InputInt("##vmaxpos", &maxpos, 0, 0)) {
        vol_bot_->max_positions = std::max(1, maxpos);
    }
    ImGui::SameLine(0, 16);
    labeledField("Panic $", "##vpanicdollars", &vol_bot_->panic_loss_dollars, 90, "%.2f");
    ImGui::SameLine(0, 16);
    bool discover = vol_bot_->auto_discover;
    if (ImGui::Checkbox("Auto-discover##vol", &discover)) vol_bot_->auto_discover = discover;

    ImGui::TextWrapped(
        "Strategy: volatility-adaptive mean reversion \xE2\x80\x94 measures each "
        "symbol's own realized volatility (average absolute %%-move per "
        "sample over the last %.0fmin) and scales the buy/sell targets from "
        "it, instead of a fixed discount/premium that's too tight for a "
        "choppy stock and needlessly wide for a calm one. A symbol is only "
        "traded if the implied spread between its buy and sell targets "
        "clears %.2f%% -- otherwise it's skipped as too calm right now, "
        "rather than forcing a thin or negative-edge trade. Trailing stop "
        "and the minimum-profit floor both scale with the same volatility "
        "measurement. Hard exits: profit-lock at $%.2f, panic at %.1f%% / "
        "$%.2f, and a max hold time of %.0fs regardless of P/L direction.",
        vol_bot_->vol_window_sec / 60.0, vol_bot_->min_profit_pct,
        vol_bot_->profit_lock_dollars, vol_bot_->panic_loss_pct,
        vol_bot_->panic_loss_dollars, vol_bot_->max_hold_sec);

    ImGui::Separator();
    ImGui::BeginChild("vol_bot_log", ImVec2(0, 0), false);
    for (auto& line : vol_bot_->log) ImGui::TextUnformatted(line.c_str());
    ImGui::EndChild();
    ImGui::EndChild();
}

void UiApp::drawDashboard() {
    if (active_strategy_ == ActiveStrategy::Classic && classic_bot_) drawClassicBotPanel();
    else if (active_strategy_ == ActiveStrategy::VolAdaptive && vol_bot_) drawVolAdaptiveBotPanel();
    else drawBotPanel();

    Account& a = broker_->acct();
    std::map<std::string, double> markPrices = last_prices_;
    for (auto& [sym, pos] : a.positions) {
        if (pos.shares == 0) continue;
        auto it = last_prices_.find(sym);
        double fallback = it != last_prices_.end() ? it->second : pos.avg_price;
        markPrices[sym] = positionMarkPrice(sym, fallback);
    }
    double mv = broker_->marketValue(markPrices);
    double unreal = broker_->totalUnrealized(markPrices);
    double equity = a.cash + mv;

    ImGui::Columns(4, nullptr, false);
    ImGui::Text("Account value\n$%.2f", equity); ImGui::NextColumn();
    ImGui::Text("Cash\n$%.2f", a.cash); ImGui::NextColumn();
    ImGui::Text("Positions value\n$%.2f", mv); ImGui::NextColumn();
    ImGui::Text("Realized P/L\n$%.2f", a.realized_pnl); ImGui::NextColumn();
    ImGui::Columns(1);
    ImGui::Separator();

    ImGui::Text("Unrealized P/L: $%.2f   |  Bought: $%.2f  |  Sold: $%.2f",
               unreal, a.total_bought, a.total_sold);
    ImGui::Separator();

    ImGui::Text("Profit Timeline");
    drawEquityChart(160.0f);
    drawAvgProfitRates();
    ImGui::Separator();

    ImGui::Text("Open Orders");
    if (ImGui::BeginTable("orders", 11, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Symbol"); ImGui::TableSetupColumn("Side");
        ImGui::TableSetupColumn("Shares"); ImGui::TableSetupColumn("Cap");
        ImGui::TableSetupColumn("Live"); ImGui::TableSetupColumn("Alpaca Live");
        ImGui::TableSetupColumn("Real Ask/Bid");
        ImGui::TableSetupColumn("Bid"); ImGui::TableSetupColumn("Ask");
        ImGui::TableSetupColumn("Status"); ImGui::TableSetupColumn("Note");
        ImGui::TableHeadersRow();
        for (auto& o : a.orders) {
            if (o.status != "OPEN" && o.status != "PENDING_PARENT") continue;
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(o.symbol.c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(o.side == "BUY" ? Theme::Down : Theme::Up, "%s", o.side.c_str());
            ImGui::TableNextColumn(); ImGui::Text("%d", o.shares);
            ImGui::TableNextColumn();
            if (o.limit_price > 0.0) ImGui::Text("%.2f", o.limit_price);
            else ImGui::TextDisabled("MKT"); // true market order (e.g. forced exit) -- 0.00 would misread as a broken cap
            ImGui::TableNextColumn();
            auto it = last_prices_.find(o.symbol);
            double live = it != last_prices_.end() ? it->second : 0.0;
            // Smoothly-animated ticker value, not the flat real anchor --
            // positionMarkPrice() only changes once per quote poll (every
            // 3-15s depending on broker), which looked frozen in this
            // column. Trading decisions elsewhere still use the real
            // anchor; this is purely cosmetic, same value the symbol
            // tab's headline price already animates with.
            ImGui::Text("%.2f", live > 0.0 ? live : positionMarkPrice(o.symbol, live));

            // Alpaca Live: independent of whichever broker is active --
            // always the real live-Alpaca price, animated the same
            // smooth way as the symbol tab's own "Alpaca Live" readout
            // (see drawSymbolTab()), fed by the same background poll.
            ImGui::TableNextColumn();
            {
                auto symIt = symbols_.find(o.symbol);
                if (symIt != symbols_.end() && symIt->second.has_live_alpaca_quote) {
                    ImGui::Text("%.2f", symIt->second.live_alpaca_ticker.price);
                } else {
                    ImGui::TextDisabled("-");
                }
            }

            Quote anchor;
            bool haveBidAsk = market_cache_.anchorQuote(o.symbol, anchor) && anchor.has_bid_ask;
            // The REAL Alpaca provider quote -- a BUY only fills against
            // the real ask, a SELL only against the real bid, and
            // neither the animated "Live" column nor the synthetic
            // Bid/Ask columns below are that number (confirmed live:
            // DJT showed Cap == Live with the order still unfilled --
            // "Live" there is purely cosmetic and proves nothing about
            // fill-ability). Shows the side-relevant real price (ask
            // for a BUY order, bid for a SELL order) so Cap can actually
            // be judged against what decides whether it fills. "(est.)"
            // matches anchor.bid_ask_estimated -- Alpaca's free IEX feed
            // can return a missing/absurd real quote for a thin symbol,
            // in which case this number isn't trustworthy either.
            ImGui::TableNextColumn();
            if (haveBidAsk) {
                double realPrice = o.side == "BUY" ? anchor.ask : anchor.bid;
                if (anchor.bid_ask_estimated) ImGui::Text("%.2f (est.)", realPrice);
                else ImGui::Text("%.2f", realPrice);
            } else {
                ImGui::TextDisabled("-");
            }
            // Bid = 120s low + small offset, Ask = raw 5-min high (see
            // requestQuote()'s comment) -- deliberately not Alpaca's
            // raw provider quote, which on its free IEX feed can be
            // missing or absurdly wide for a thin/choppy symbol. Live
            // (last trade) can sit right at a resting order's cap while
            // that's true -- confirmed live for PANW (last trade
            // $471.05 essentially at a $470.94 buy cap, yet the order
            // correctly never filled) -- so these columns show what the
            // strategy is actually targeting instead.
            ImGui::TableNextColumn();
            if (haveBidAsk) ImGui::Text("%.2f", anchor.bid);
            else ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            if (haveBidAsk) ImGui::Text("%.2f", anchor.ask);
            else {
                ImGui::TextDisabled("-");
            }
            ImGui::TableNextColumn(); ImGui::TextUnformatted(o.status.c_str());
            ImGui::TableNextColumn(); ImGui::TextUnformatted(o.note.c_str());
        }
        ImGui::EndTable();
    }

    ImGui::Text("Positions");
    if (ImGui::BeginTable("positions", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Symbol"); ImGui::TableSetupColumn("Shares");
        ImGui::TableSetupColumn("Avg"); ImGui::TableSetupColumn("Last");
        ImGui::TableSetupColumn("Sell target"); ImGui::TableSetupColumn("Unrealized");
        ImGui::TableHeadersRow();
        for (auto& [sym, pos] : a.positions) {
            if (pos.shares == 0) continue;
            // Negative shares (a short) are still shown, in red, rather
            // than silently filtered out -- a short should never happen
            // (no strategy here is designed to manage one), but if the
            // oversell guards in AlpacaBroker ever miss a case, this
            // makes it immediately visible instead of looking like the
            // position just vanished while cash moved on its own.
            bool isShort = pos.shares < 0;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            // Invisible full-row Selectable underneath the symbol text
            // so right-clicking anywhere on the row (not just the
            // text) opens the sell-now context menu.
            // Popup ID must be unique per row -- "row_ctx" alone was
            // shared by every row in this loop (PushID only affects
            // implicit-ID widgets like Selectable's own item ID, not
            // the explicit string literal handed to OpenPopup/
            // BeginPopup), so every row's right-click collided on the
            // same popup state and the menu never reliably opened
            // against the actual row clicked.
            std::string popupId = "row_ctx_" + sym;
            ImGui::PushID(sym.c_str());
            ImGui::Selectable(sym.c_str(), false, ImGuiSelectableFlags_SpanAllColumns);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                ImGui::OpenPopup(popupId.c_str());
            }
            if (ImGui::BeginPopup(popupId.c_str())) {
                ImGui::Text("%s - %d shares @ avg $%.2f", sym.c_str(), pos.shares, pos.avg_price);
                ImGui::Separator();
                if (ImGui::MenuItem("Sell now (market)")) {
                    // A true market order (AlpacaBroker::submitMarketSell)
                    // for brokers that support it -- fills regardless
                    // of whether a local price is even known, unlike
                    // the old limit-at-99%-of-last-price approach
                    // which silently did nothing useful if
                    // last_prices_ had no entry (e.g. during a quote
                    // outage). Falls back to BrokerInterface's
                    // submitLimit() for brokers without a market-order
                    // method (PaperBroker, BacktestBroker).
                    try {
                        // Don't cancel-then-resubmit if a sell is already
                        // resting (bot's own forced exit, or an earlier
                        // click of this same menu item) -- Alpaca's cancel
                        // and the brand-new order can race, landing the new
                        // order while the share is still momentarily
                        // reserved by the one just cancelled (qty_available
                        // briefly 0), so the new "market" order gets
                        // accepted but never actually fills. Clicking this
                        // repeatedly because nothing seemed to happen was
                        // itself the cause -- each click destroyed the
                        // previous (perfectly valid, already pending) order
                        // and raced in a new one that hit the same wall.
                        bool alreadyPending = false;
                        for (auto& o : broker_->acct().orders) {
                            if (o.symbol == sym && o.side == "SELL" &&
                                (o.status == "OPEN" || o.status == "SUBMITTING") &&
                                (o.note.rfind("autobot", 0) == 0 ||
                                 o.note.rfind("manual sell now", 0) == 0)) {
                                alreadyPending = true;
                                break;
                            }
                        }
                        auto* alpaca = dynamic_cast<AlpacaBroker*>(broker_);
                        auto* alpacaV2 = alpaca ? nullptr : dynamic_cast<AlpacaV2Broker*>(broker_);
                        if (alreadyPending) {
                            bot_.log.push_front("MANUAL SELL " + sym +
                                               ": already have a resting sell order -- "
                                               "waiting for it to fill instead of replacing it");
                        } else if (alpaca) {
                            alpaca->submitMarketSell(sym, pos.shares, "manual sell now");
                            bot_.log.push_front("MANUAL SELL (market) " +
                                               std::to_string(pos.shares) + " " + sym);
                        } else if (alpacaV2) {
                            alpacaV2->submitMarketSell(sym, pos.shares, "manual sell now");
                            bot_.log.push_front("MANUAL SELL (market) " +
                                               std::to_string(pos.shares) + " " + sym);
                        } else {
                            auto priceIt = last_prices_.find(sym);
                            double px = priceIt != last_prices_.end() ? priceIt->second : pos.avg_price;
                            broker_->submitLimit(sym, "SELL", pos.shares, px * 0.99, "", "manual sell now");
                            bot_.log.push_front("MANUAL SELL " + std::to_string(pos.shares) +
                                               " " + sym + " @ ~$" + std::to_string(px * 0.99));
                        }
                        while (bot_.log.size() > 200) bot_.log.pop_back();
                    } catch (const std::exception& e) {
                        bot_.log.push_front("MANUAL SELL failed " + sym + ": " + e.what());
                        while (bot_.log.size() > 200) bot_.log.pop_back();
                    }
                }
                ImGui::Separator();
                bool hasOverride = manual_overrides_.has(sym);
                if (ImGui::MenuItem(hasOverride ? "Edit manual override..." : "Set manual override...")) {
                    override_editing_symbol_ = sym;
                    override_buy_buf_[0] = '\0';
                    override_sell_buf_[0] = '\0';
                    override_dollars_buf_[0] = '\0';
                    auto existing = manual_overrides_.get(sym);
                    if (existing) {
                        if (existing->buy_price) {
                            std::snprintf(override_buy_buf_, sizeof(override_buy_buf_), "%.2f", *existing->buy_price);
                        }
                        if (existing->sell_price) {
                            std::snprintf(override_sell_buf_, sizeof(override_sell_buf_), "%.2f", *existing->sell_price);
                        }
                        std::snprintf(override_dollars_buf_, sizeof(override_dollars_buf_), "%.2f", existing->dollars);
                    }
                    want_open_override_modal_ = true;
                }
                if (hasOverride && ImGui::MenuItem("Clear manual override")) {
                    manual_overrides_.clear(sym);
                    bot_.log.push_front("MANUAL OVERRIDE cleared for " + sym);
                    while (bot_.log.size() > 200) bot_.log.pop_back();
                }
                ImGui::EndPopup();
            }
            ImGui::PopID();
            ImGui::TableNextColumn();
            if (isShort) ImGui::TextColored(Theme::Down, "%d (SHORT)", pos.shares);
            else ImGui::Text("%d", pos.shares);
            ImGui::TableNextColumn(); ImGui::Text("%.2f", pos.avg_price);
            auto it = last_prices_.find(sym);
            double last = it != last_prices_.end() ? it->second : 0.0;
            last = positionMarkPrice(sym, last);
            ImGui::TableNextColumn(); ImGui::Text("%.2f", last);

            // The resting autobot SELL order's limit price for this
            // symbol, if one exists -- "where the bot is intending to
            // get out," distinct from Last (where the price actually
            // is right now).
            ImGui::TableNextColumn();
            Order* sellOrder = nullptr;
            for (auto& o : a.orders) {
                if (o.symbol == sym && o.side == "SELL" &&
                    (o.status == "OPEN" || o.status == "SUBMITTING") &&
                    o.note.rfind("autobot", 0) == 0) {
                    sellOrder = &o;
                    break;
                }
            }
            if (sellOrder && sellOrder->limit_price > 0.0) {
                ImGui::Text("%.2f", sellOrder->limit_price);
            } else if (sellOrder) {
                ImGui::TextDisabled("MKT"); // forced market exit -- no fixed cap by design
            } else {
                // No resting SELL order yet -- show what the bot is
                // actually computing as its exit target right now (the
                // 5-min swing high, same statistic sellHigh() uses),
                // not just a bare "-", so the target is visibly live
                // and calculating rather than looking blank/inert.
                auto snap = bot_.snapshot(sym);
                if (snap.has_swing && snap.swing_high > pos.avg_price) {
                    ImGui::TextColored(Theme::AccentAlt, "%.2f*", snap.swing_high);
                } else {
                    ImGui::TextDisabled("-");
                }
            }

            ImGui::TableNextColumn();
            double u = (last - pos.avg_price) * pos.shares;
            ImGui::TextColored(u >= 0 ? Theme::Up : Theme::Down,
                               "%+.2f", u);
        }
        ImGui::EndTable();
    }

    ImGui::Text("Filled Orders");
    if (ImGui::BeginTable("filled_orders", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Symbol"); ImGui::TableSetupColumn("Side");
        ImGui::TableSetupColumn("Shares"); ImGui::TableSetupColumn("Fill Price");
        ImGui::TableSetupColumn("Filled At"); ImGui::TableSetupColumn("P&L");
        ImGui::TableHeadersRow();
        // Most recent first -- orders vector is append-only, so the
        // tail holds the newest activity. Capped to the last 30 so this
        // doesn't grow into an ever-scrolling wall as the session runs.
        int shown = 0;
        for (auto it = a.orders.rbegin(); it != a.orders.rend() && shown < 30; ++it) {
            if (it->status != "FILLED") continue;
            ++shown;
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(it->symbol.c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(it->side == "BUY" ? Theme::Down : Theme::Up, "%s", it->side.c_str());
            ImGui::TableNextColumn(); ImGui::Text("%d", it->shares);
            ImGui::TableNextColumn(); ImGui::Text("%.2f", it->filled_price);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(it->filled_at.c_str());
            ImGui::TableNextColumn();
            if (it->side == "SELL") {
                ImGui::TextColored(it->pnl >= 0 ? Theme::Up : Theme::Down, "%+.2f", it->pnl);
            } else {
                ImGui::TextDisabled("-"); // P&L only realized on the closing (SELL) leg
            }
        }
        ImGui::EndTable();
    }

    drawManualOverrideModal();
}

void UiApp::drawManualOverrideModal() {
    if (want_open_override_modal_) {
        ImGui::OpenPopup("manual_override_modal");
        want_open_override_modal_ = false;
    }
    if (ImGui::BeginPopupModal("manual_override_modal", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Manual override: %s", override_editing_symbol_.c_str());
        Theme::hint("Overrides EVERY bot's own buy/sell decisions for this "
                   "symbol -- while active, the active strategy (Current/"
                   "Classic/Vol-Adaptive, whichever is selected) only places "
                   "orders at these exact prices, sized to the dollar amount "
                   "below, regardless of its normal swing/volatility targeting.");
        ImGui::Separator();

        ImGui::SetNextItemWidth(120);
        ImGui::InputText("Buy price $ (optional)", override_buy_buf_, sizeof(override_buy_buf_));
        ImGui::SetNextItemWidth(120);
        ImGui::InputText("Sell price $ (optional)", override_sell_buf_, sizeof(override_sell_buf_));
        ImGui::SetNextItemWidth(120);
        ImGui::InputText("Alloted $ (for the buy)", override_dollars_buf_, sizeof(override_dollars_buf_));
        Theme::hint("Only this many dollars will be spent on the fixed buy "
                   "price -- the bot will not use its normal trade-size "
                   "setting for this symbol while the override is active.");

        ImGui::Separator();
        if (Theme::buyButton("Save", ImVec2(100, 0))) {
            ManualOverride::Entry entry;
            try {
                if (override_buy_buf_[0] != '\0') entry.buy_price = std::stod(override_buy_buf_);
                if (override_sell_buf_[0] != '\0') entry.sell_price = std::stod(override_sell_buf_);
                if (override_dollars_buf_[0] != '\0') entry.dollars = std::stod(override_dollars_buf_);
            } catch (...) {
                // Malformed number -- entry keeps whatever parsed
                // successfully before the bad field; the save below
                // still proceeds rather than silently discarding valid
                // fields alongside an invalid one.
            }
            manual_overrides_.set(override_editing_symbol_, entry);
            std::string buyStr = entry.buy_price ? ("$" + std::to_string(*entry.buy_price)) : "none";
            std::string sellStr = entry.sell_price ? ("$" + std::to_string(*entry.sell_price)) : "none";
            char buf[220];
            std::snprintf(buf, sizeof(buf),
                "MANUAL OVERRIDE set for %s: buy=%s sell=%s alloted=$%.2f",
                override_editing_symbol_.c_str(), buyStr.c_str(), sellStr.c_str(), entry.dollars);
            bot_.log.push_front(buf);
            while (bot_.log.size() > 200) bot_.log.pop_back();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void UiApp::drawSignalTable(const std::string& symbol) {
    // Phase 5 UI: every registered strategy's current opinion on this
    // symbol, plus what the DecisionManager actually did with them --
    // the roadmap's example table (Momentum Buy/82, VWAP Buy/76, ...)
    // made concrete. With one strategy in the system today this is a
    // table of one row, but the column layout and coordinator-summary
    // line are already correct for when Phase 4's other strategies
    // are added.
    auto signals = decisions_.lastSignalsFor(symbol);
    ImGui::BeginChild("signal_table", ImVec2(0, 110), true);
    ImGui::TextColored(Theme::AccentAlt, "Strategy Signals");
    ImGui::SameLine();
    ImGui::TextDisabled("(min confidence to act: %.0f)", decisions_.minConfidence());

    if (signals.empty()) {
        ImGui::TextDisabled("No signals submitted yet for this symbol.");
    } else if (ImGui::BeginTable("signals", 5,
                                 ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Strategy");
        ImGui::TableSetupColumn("Signal");
        ImGui::TableSetupColumn("Confidence");
        ImGui::TableSetupColumn("Target");
        ImGui::TableSetupColumn("Reason");
        ImGui::TableHeadersRow();
        for (auto& sig : signals) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(sig.strategy_name.c_str());
            ImGui::TableNextColumn();
            ImVec4 col = sig.action == SignalAction::Buy ? Theme::Up :
                        sig.action == SignalAction::Sell ? Theme::Down : Theme::FgDim;
            ImGui::TextColored(col, "%s", toString(sig.action));
            ImGui::TableNextColumn();
            ImGui::Text("%.0f", sig.confidence);
            ImGui::TableNextColumn();
            if (sig.action != SignalAction::Hold) {
                ImGui::Text("$%.2f", sig.target_price);
            } else {
                ImGui::TextDisabled("-");
            }
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", sig.reason.c_str());
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

void UiApp::drawPriceChart(const SymbolState& s, float height) {
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImVec2 size(avail.x, height);
    ImGui::InvisibleButton("chart_canvas", size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y),
                      IM_COL32(27, 31, 42, 255));

    if (s.prices.size() < 2) {
        dl->AddText(ImVec2(origin.x + 10, origin.y + size.y / 2 - 8),
                   IM_COL32(139, 147, 167, 255), "Waiting for data...");
        return;
    }
    double lo = *std::min_element(s.prices.begin(), s.prices.end());
    double hi = *std::max_element(s.prices.begin(), s.prices.end());
    if (hi - lo < 1e-6) hi = lo + 1.0;

    auto mapPoint = [&](size_t i, double v) -> ImVec2 {
        float x = origin.x + (float)i / (float)(s.prices.size() - 1) * size.x;
        float y = origin.y + size.y - (float)((v - lo) / (hi - lo)) * size.y;
        return ImVec2(x, y);
    };

    for (size_t i = 1; i < s.prices.size(); ++i) {
        ImVec2 p0 = mapPoint(i - 1, s.prices[i - 1]);
        ImVec2 p1 = mapPoint(i, s.prices[i]);
        dl->AddLine(p0, p1, IM_COL32(79, 140, 255, 255), 1.8f);
    }

    // Target lines: red for the resting BUY (the lowball entry price in
    // a swing-range trend), green for the resting SELL (the swing-high
    // to follow/exit at) -- this is the opposite color mapping from a
    // plain buy=green/sell=red convention, chosen specifically to match
    // "red marks the low you're buying into, green marks the high
    // you're chasing out at."
    for (auto& o : broker_->acct().orders) {
        if (o.symbol != s.symbol) continue;
        if (o.status != "OPEN" && o.status != "PENDING_PARENT") continue;
        float y = origin.y + size.y - (float)((o.limit_price - lo) / (hi - lo)) * size.y;
        ImU32 col = o.side == "BUY" ? IM_COL32(255, 92, 108, 180) : IM_COL32(38, 194, 129, 180);
        dl->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + size.x, y), col, 1.0f);
    }

    // Trade markers: a small triangle at the point on the chart where
    // each fill actually happened — placed by matching the order's
    // fill timestamp to the nearest sample in price_timestamps, not
    // just drawn at the current edge of the chart. Up-pointing/green
    // for buys, down-pointing/red for sells, so the live history of
    // what the bot (or you) actually did is visible directly on the
    // ticker, not just in the orders table below it.
    if (!s.price_timestamps.empty()) {
        for (auto& o : broker_->acct().orders) {
            if (o.symbol != s.symbol || o.status != "FILLED") continue;
            if (o.filled_ts < s.price_timestamps.front()) continue; // scrolled off

            size_t bestIdx = 0;
            double bestDiff = std::fabs(s.price_timestamps[0] - o.filled_ts);
            for (size_t i = 1; i < s.price_timestamps.size(); ++i) {
                double diff = std::fabs(s.price_timestamps[i] - o.filled_ts);
                if (diff < bestDiff) { bestDiff = diff; bestIdx = i; }
            }

            ImVec2 p = mapPoint(bestIdx, o.filled_price);
            bool isBuy = o.side == "BUY";
            ImU32 col = isBuy ? IM_COL32(38, 194, 129, 255) : IM_COL32(255, 92, 108, 255);
            float r = 5.0f;

            // Darker tick mark directly on the price line at the exact
            // fill point, separate from the triangle below -- a short
            // vertical dash in a darker shade of the same buy/sell
            // color, so the precise transaction point is visible even
            // when zoomed out or when triangles overlap each other.
            ImU32 tickCol = isBuy ? IM_COL32(22, 115, 77, 255) : IM_COL32(153, 55, 65, 255);
            dl->AddLine(ImVec2(p.x, p.y - 9.0f), ImVec2(p.x, p.y + 9.0f), tickCol, 2.5f);

            if (isBuy) {
                // upward triangle
                dl->AddTriangleFilled(ImVec2(p.x, p.y - r),
                                      ImVec2(p.x - r, p.y + r),
                                      ImVec2(p.x + r, p.y + r), col);
            } else {
                // downward triangle
                dl->AddTriangleFilled(ImVec2(p.x, p.y + r),
                                      ImVec2(p.x - r, p.y - r),
                                      ImVec2(p.x + r, p.y - r), col);
            }
        }
    }
}

void UiApp::refreshBidAskFromHistory() {
    double now = std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    for (auto& [symbol, s] : symbols_) {
        // Don't compute Bid/Ask at all until a full clean 5 real
        // minutes of live ticks exist since this symbol was opened --
        // anything less risks a narrow/misleading window, and there's
        // no contaminated history to fall back on here (see
        // live_ticks's own comment), unlike prices[]/price_timestamps[].
        if (now - s.opened_ts < 300.0) continue;

        double low120 = 0.0, high120 = 0.0, high300 = 0.0;
        bool any120 = false, any300 = false;
        for (size_t i = 0; i < s.live_ticks.size() && i < s.live_tick_timestamps.size(); ++i) {
            double age = now - s.live_tick_timestamps[i];
            double p = s.live_ticks[i];
            if (age <= 120.0) {
                if (!any120) { low120 = high120 = p; any120 = true; }
                else { low120 = std::min(low120, p); high120 = std::max(high120, p); }
            }
            if (age <= 300.0) {
                if (!any300) { high300 = p; any300 = true; }
                else { high300 = std::max(high300, p); }
            }
        }
        if (any120 || any300) {
            Quote existing;
            double bid = 0.0, ask = 0.0;
            bool hasExecutableQuote = market_cache_.anchorQuote(symbol, existing) &&
                                      existing.has_bid_ask &&
                                      !existing.bid_ask_estimated;
            if (hasExecutableQuote) continue;
            if (market_cache_.anchorQuote(symbol, existing)) {
                bid = existing.bid;
                ask = existing.ask;
            }
            if (any120) bid = low120 * 1.001; // small offset above the 120s low
            if (any300) ask = high300;        // raw 5-min high, no offset
            market_cache_.updateBidAsk(symbol, bid, ask, true);
        }
    }
}

void UiApp::sampleEquity() {
    const Account& a = broker_->acct();
    std::map<std::string, double> prices;
    for (auto& [sym, pos] : a.positions) {
        if (pos.shares == 0) continue;
        auto it = last_prices_.find(sym);
        double fallback = it != last_prices_.end() ? it->second : pos.avg_price;
        prices[sym] = positionMarkPrice(sym, fallback);
    }
    EquitySamplePoint sample;
    sample.ts = std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    sample.equity = broker_->equity(prices);
    sample.realized_pnl = a.realized_pnl;
    equity_history_.push_back(sample);
    // One sample every 30s caps out at ~2,880/day -- keep a rolling
    // 30-day window (same order of magnitude as the price chart's own
    // 600-sample cap) rather than growing the save file unboundedly.
    while (equity_history_.size() > 86400) equity_history_.pop_front();
}

void UiApp::drawEquityChart(float height) {
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImVec2 size(avail.x, height);
    ImGui::InvisibleButton("equity_chart_canvas", size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y),
                      IM_COL32(27, 31, 42, 255));

    if (equity_history_.size() < 2) {
        dl->AddText(ImVec2(origin.x + 10, origin.y + size.y / 2 - 8),
                   IM_COL32(139, 147, 167, 255),
                   "Gathering equity history (samples every 30s)...");
        return;
    }

    double eqLo = equity_history_[0].equity, eqHi = equity_history_[0].equity;
    double pnlLo = equity_history_[0].realized_pnl, pnlHi = equity_history_[0].realized_pnl;
    for (auto& s : equity_history_) {
        eqLo = std::min(eqLo, s.equity); eqHi = std::max(eqHi, s.equity);
        pnlLo = std::min(pnlLo, s.realized_pnl); pnlHi = std::max(pnlHi, s.realized_pnl);
    }
    if (eqHi - eqLo < 1e-6) { eqLo -= 1.0; eqHi += 1.0; }
    if (pnlHi - pnlLo < 1e-6) { pnlLo -= 1.0; pnlHi += 1.0; }

    size_t n = equity_history_.size();
    auto mapX = [&](size_t i) -> float {
        return origin.x + (float)i / (float)(n - 1) * size.x;
    };
    auto mapY = [&](double v, double lo, double hi) -> float {
        return origin.y + size.y - (float)((v - lo) / (hi - lo)) * size.y;
    };

    // Equity curve (blue) on its own scale, realized P&L (amber) on its
    // own independent scale -- the two are different units of "how
    // much has this account made," so sharing one axis would squash
    // whichever has the smaller range.
    for (size_t i = 1; i < n; ++i) {
        ImVec2 p0(mapX(i - 1), mapY(equity_history_[i - 1].equity, eqLo, eqHi));
        ImVec2 p1(mapX(i), mapY(equity_history_[i].equity, eqLo, eqHi));
        dl->AddLine(p0, p1, IM_COL32(79, 140, 255, 255), 1.8f);
    }
    for (size_t i = 1; i < n; ++i) {
        ImVec2 p0(mapX(i - 1), mapY(equity_history_[i - 1].realized_pnl, pnlLo, pnlHi));
        ImVec2 p1(mapX(i), mapY(equity_history_[i].realized_pnl, pnlLo, pnlHi));
        dl->AddLine(p0, p1, IM_COL32(255, 176, 59, 255), 1.8f);
    }

    char buf[128];
    std::snprintf(buf, sizeof(buf), "Equity: $%.2f -> $%.2f",
                 equity_history_.front().equity, equity_history_.back().equity);
    dl->AddText(ImVec2(origin.x + 8, origin.y + 6), IM_COL32(79, 140, 255, 255), buf);
    std::snprintf(buf, sizeof(buf), "Realized P&L: $%.2f -> $%.2f",
                 equity_history_.front().realized_pnl, equity_history_.back().realized_pnl);
    dl->AddText(ImVec2(origin.x + 8, origin.y + 22), IM_COL32(255, 176, 59, 255), buf);
}

void UiApp::drawAvgProfitRates() {
    if (equity_history_.size() < 2) {
        ImGui::TextDisabled("Avg profit rate: gathering data...");
        return;
    }
    double now = equity_history_.back().ts;
    double nowEquity = equity_history_.back().equity;

    // Finds the oldest sample within `windowSec` of now (or the very
    // first sample if the whole history is shorter than the window),
    // and reports the average $/window-unit rate implied by the
    // equity change since then. Equity already includes unrealized
    // P&L (cash + positions), not just realized gains, per explicit
    // request.
    // Extrapolating a short observed window out to a full day can
    // massively amplify a tiny blip (confirmed live: a one-time
    // realized_pnl formula correction read as a multi-hundred-
    // thousand-dollar-per-minute "profit rate"). Require at least 25%
    // of the target window to have actually elapsed before trusting
    // the extrapolation at all; otherwise report "not enough history"
    // rather than a wildly inflated number for that window specifically.
    auto drawRate = [&](const char* suffix, double windowSec) {
        double cutoff = now - windowSec;
        const EquitySamplePoint* oldest = &equity_history_.front();
        for (auto& p : equity_history_) {
            if (p.ts >= cutoff) { oldest = &p; break; }
        }
        double elapsed = now - oldest->ts;
        if (elapsed < windowSec * 0.25) {
            ImGui::TextDisabled("--%s", suffix);
            return;
        }
        double change = nowEquity - oldest->equity;
        double rate = change / elapsed * windowSec;
        ImGui::TextColored(rate >= 0 ? Theme::Up : Theme::Down, "%+.2f%s", rate, suffix);
    };

    ImGui::TextDisabled("Avg profit rate (equity incl. unrealized):");
    ImGui::SameLine();
    drawRate("/min", 60.0);
    ImGui::SameLine();
    drawRate("/hr", 3600.0);
    ImGui::SameLine();
    drawRate("/day", 86400.0);
}

void UiApp::drawHistoryChart(const std::vector<Bar>& bars, const char* label, float height) {
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImVec2 size(avail.x, height);
    ImGui::InvisibleButton(label, size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y),
                      IM_COL32(27, 31, 42, 255));
    if (bars.size() < 2) {
        dl->AddText(ImVec2(origin.x + 10, origin.y + size.y / 2 - 8),
                   IM_COL32(139, 147, 167, 255), "Loading...");
        return;
    }
    double lo = bars[0].c, hi = bars[0].c;
    for (auto& b : bars) { lo = std::min(lo, b.c); hi = std::max(hi, b.c); }
    if (hi - lo < 1e-6) hi = lo + 1.0;

    for (size_t i = 1; i < bars.size(); ++i) {
        float x0 = origin.x + (float)(i - 1) / (float)(bars.size() - 1) * size.x;
        float x1 = origin.x + (float)i / (float)(bars.size() - 1) * size.x;
        float y0 = origin.y + size.y - (float)((bars[i - 1].c - lo) / (hi - lo)) * size.y;
        float y1 = origin.y + size.y - (float)((bars[i].c - lo) / (hi - lo)) * size.y;
        dl->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(122, 162, 255, 255), 1.4f);
    }
}

void UiApp::drawSymbolTab(SymbolState& s) {
    ImGui::Text("%s", s.symbol.c_str());
    ImGui::SameLine();
    // Display-only: the animated ticker price, not the flat real anchor
    // positionMarkPrice() would otherwise return for a remote broker.
    // That function's "use the real price, not a cosmetic random walk"
    // restriction exists for STRATEGY DECISIONS (buy/sell triggers,
    // unrealized P/L math) -- see its own comment -- not for what the
    // symbol tab's headline number looks like. The ticker is already
    // re-anchored to the real Alpaca price every ~3s (see
    // fetchQuoteInBackground's quote-poll cadence), so this still
    // tracks the real market, it just moves smoothly between those
    // real refreshes instead of sitting pinned and flat for seconds at
    // a time. Change/% computed from the SAME displayed price against
    // the ticker's real prev_close, so the two numbers always agree
    // with each other (previously chg/pct used s.ticker's animated
    // price while the headline number used the flat real anchor --
    // confirmed live as a double bug: change showed 0.00%/+0.00 for
    // every Alpaca symbol since prev_close was itself being reset to
    // the current price on every poll that passed change=0.0).
    // Read the already-ticked value (UiApp::tick() advances s.ticker
    // once per 0.3s on the update loop) -- calling tick() again here
    // would double-advance the random walk on every DRAW frame instead
    // of once per update tick, and skip that loop's own prices[]/
    // live_ticks[] bookkeeping for this sample.
    double displayedPrice = s.ticker.price;
    ImGui::TextColored(Theme::Up, "$%.2f", displayedPrice);
    ImGui::SameLine();
    double chg = s.ticker.prev_close > 0.0 ? displayedPrice - s.ticker.prev_close : 0.0;
    double pct = s.ticker.prev_close > 0.0 ? chg / s.ticker.prev_close * 100.0 : 0.0;
    ImGui::TextColored(chg >= 0 ? Theme::Up : Theme::Down,
                       "%+.2f (%+.2f%%)", chg, pct);

    // Alpaca Live: independent of whichever broker is active in the
    // dropdown -- always shows live Alpaca's own real price, animated
    // the same smooth way as the main "Live" price above. Only appears
    // once a live-Alpaca quote fetcher is actually wired (main.cpp does
    // this only when live credentials are configured) and at least one
    // real quote has come back for this symbol.
    if (s.has_live_alpaca_quote) {
        ImGui::SameLine(0, 16);
        ImGui::TextDisabled("Alpaca Live:");
        ImGui::SameLine();
        ImGui::TextColored(Theme::Up, "$%.2f", s.live_alpaca_ticker.price);
    }

    // Phase 3 requirement: the UI must clearly identify what kind of
    // data is being displayed, and flag staleness visibly rather than
    // silently showing a frozen/simulated price as if it were real.
    ImGui::SameLine(0, 16);
    double curPrice;
    DataSource curSource;
    bool haveCurrent = market_cache_.currentPrice(s.symbol, curPrice, curSource);
    bool stale = market_cache_.isStale(s.symbol);
    if (stale) {
        ImGui::TextColored(Theme::Warn, "\xE2\x97\x8F STALE (%.0fs)",
                           market_cache_.anchorAgeSec(s.symbol));
        Theme::hint("No real quote for this symbol in over "
                    "90s \xE2\x80\x94 the bot will not open new positions "
                    "on this data until a fresh quote arrives. Existing "
                    "positions can still be exited.");
    } else if (haveCurrent && curSource == DataSource::Simulated) {
        ImGui::TextColored(Theme::FgDim, "\xE2\x97\x8F SIMULATED");
        Theme::hint("Price is interpolated between real quotes (same "
                    "technique the original app used to animate the "
                    "chart) \xE2\x80\x94 the underlying anchor is fresh, "
                    "so trading is still allowed.");
    } else if (haveCurrent && curSource == DataSource::Live) {
        ImGui::TextColored(Theme::Up, "\xE2\x97\x8F LIVE");
        Theme::hint("Real quote just fetched from the provider.");
    } else {
        ImGui::TextColored(Theme::FgDim, "\xE2\x97\x8F NO DATA");
        Theme::hint("No quote received yet for this symbol.");
    }

    drawAvgProfitRates();

    // Live strategy/account panel: what the bot currently sees for
    // this symbol and what it's actually holding, refreshed every
    // frame — not just on the Dashboard tab.
    ImGui::BeginChild("live_stats", ImVec2(0, 150), true);
    AutoTraderBot::Snapshot snap = bot_.snapshot(s.symbol);
    Position pos = broker_->position(s.symbol);

    if (pos.shares > 0) {
        double mv = pos.shares * displayedPrice;
        double unreal = (displayedPrice - pos.avg_price) * pos.shares;
        double unrealPct = pos.avg_price != 0
            ? (displayedPrice - pos.avg_price) / pos.avg_price * 100.0 : 0.0;
        ImGui::Text("Position: %d sh @ $%.2f avg  (mkt value $%.2f)",
                   pos.shares, pos.avg_price, mv);
        ImGui::SameLine();
        ImGui::TextColored(unreal >= 0 ? Theme::Up : Theme::Down,
                           "  unrealized %+.2f (%+.2f%%)", unreal, unrealPct);
        if (snap.holding) {
            ImGui::Text("Held %.0fs  |  peak seen while holding: $%.2f  |  "
                       "profit-lock at: $%.2f unrealized",
                       snap.trade_age_sec, snap.trade_peak, bot_.profit_lock_dollars);
            double toProfitLock = bot_.profit_lock_dollars - unreal;
            if (toProfitLock > 0 && pos.shares > 0) {
                double priceNeeded = pos.avg_price + bot_.profit_lock_dollars / pos.shares;
                ImGui::Text("Projected: needs $%.2f (+%.2f%% from here) to hit "
                           "profit-lock", priceNeeded,
                           (priceNeeded - displayedPrice) / displayedPrice * 100.0);
            }
        }
    } else {
        ImGui::TextDisabled("No position in %s.", s.symbol.c_str());
    }

    ImGui::Separator();
    if (snap.has_swing) {
        ImGui::Text("Swing (5min): low $%.2f  avg $%.2f  high $%.2f",
                   snap.swing_low, snap.swing_avg, snap.swing_high);
    } else {
        ImGui::TextDisabled("Swing range: building history...");
    }
    ImGui::Text("Sentiment: %+d%s", snap.sentiment,
               snap.weekly_trend.empty() ? "" :
               (std::string("   |   20wk trend: ") + snap.weekly_trend).c_str());
    if (!snap.sentiment_headline.empty()) {
        ImGui::TextDisabled("  \"%s\"", snap.sentiment_headline.c_str());
    }
    ImGui::Text("Bot: %s%s", bot_.enabled ? "running" : "stopped",
               snap.on_cooldown ? "  (cooldown active)" : "");

    ImGui::Separator();
    ImGui::Text("GA: %s", bot_.tuner.summary().c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset GA")) {
        bot_.tuner.reset();
        bot_.log.push_front("GA manually reset to a fresh random population");
        while (bot_.log.size() > 200) bot_.log.pop_back();
    }
    Theme::hint("Throws away the evolved population and starts over "
               "from generation 0 with fresh random genomes \xE2\x80\x94 use "
               "this if tuning has drifted into a bad local optimum "
               "(e.g. a buffer/cooldown combo that rarely trades). "
               "Does not affect open positions or past trade history.");
    ImGui::EndChild();

    drawSignalTable(s.symbol);

    drawPriceChart(s, 300);

    static char shareBuf[16] = "10";
    static char priceBuf[16] = "";
    ImGui::SetNextItemWidth(80);
    ImGui::InputText("Shares", shareBuf, sizeof(shareBuf));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    ImGui::InputTextWithHint("Limit $", "price", priceBuf, sizeof(priceBuf));
    Theme::hint("Manual order entry: only fills once the live price "
               "crosses this limit (buys fill at or below it, sells at "
               "or above it) \xE2\x80\x94 separate from whatever the bot is doing.");
    ImGui::SameLine();
    if (Theme::buyButton("BUY LIMIT")) {
        try {
            int shares = std::atoi(shareBuf);
            double price = std::atof(priceBuf);
            if (shares > 0 && price > 0) broker_->submitLimit(s.symbol, "BUY", shares, price);
        } catch (...) {}
    }
    ImGui::SameLine();
    if (Theme::sellButton("SELL LIMIT")) {
        try {
            int shares = std::atoi(shareBuf);
            double price = std::atof(priceBuf);
            if (shares > 0 && price > 0) broker_->submitLimit(s.symbol, "SELL", shares, price);
        } catch (...) {}
    }

    if (ImGui::CollapsingHeader("Price History")) {
        if (ImGui::BeginTabBar("history_tabs")) {
            if (ImGui::BeginTabItem("20 Week")) {
                // Same ~20-week window the bot's own trend
                // classification (confirmedUptrend/confirmedDowntrend)
                // uses, rendered as a real mini chart rather than just
                // the up/down/flat label -- "5mo"/"1wk" bars give ~20
                // weekly points, reusing history_bars()/drawHistoryChart
                // instead of weekly_bars() (which returns raw closes,
                // not Bar objects, and isn't a fit for this chart func).
                if (!s.history_20wk_loaded && !s.history_20wk_loading) {
                    s.history_20wk_loading = true;
                    std::thread([this, sym = s.symbol]() {
                        std::vector<Bar> bars;
                        try { bars = market_.history_bars(sym, "5mo", "1wk"); } catch (...) {}
                        postToMainThread([this, sym, bars]() {
                            auto it = symbols_.find(sym);
                            if (it == symbols_.end()) return;
                            it->second.history_20wk = bars;
                            it->second.history_20wk_loaded = true;
                            it->second.history_20wk_loading = false;
                        });
                    }).detach();
                }
                drawHistoryChart(s.history_20wk, "20wk_chart", 240);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("1 Year")) {
                if (!s.history_1y_loaded && !s.history_1y_loading) {
                    s.history_1y_loading = true;
                    std::thread([this, sym = s.symbol]() {
                        std::vector<Bar> bars;
                        try { bars = market_.history_bars(sym, "1y", "1d"); } catch (...) {}
                        postToMainThread([this, sym, bars]() {
                            auto it = symbols_.find(sym);
                            if (it == symbols_.end()) return;
                            it->second.history_1y = bars;
                            it->second.history_1y_loaded = true;
                            it->second.history_1y_loading = false;
                        });
                    }).detach();
                }
                drawHistoryChart(s.history_1y, "1y_chart", 240);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("All-Time")) {
                if (!s.history_max_loaded && !s.history_max_loading) {
                    s.history_max_loading = true;
                    std::thread([this, sym = s.symbol]() {
                        std::vector<Bar> bars;
                        try { bars = market_.history_bars(sym, "max", "1wk"); } catch (...) {}
                        postToMainThread([this, sym, bars]() {
                            auto it = symbols_.find(sym);
                            if (it == symbols_.end()) return;
                            it->second.history_max = bars;
                            it->second.history_max_loaded = true;
                            it->second.history_max_loading = false;
                        });
                    }).detach();
                }
                drawHistoryChart(s.history_max, "max_chart", 240);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }

    if (ImGui::CollapsingHeader("News") && !s.news_fetch_in_flight) {
        if (s.news.empty()) {
            s.news_fetch_in_flight = true;
            std::thread([this, sym = s.symbol]() {
                std::vector<NewsItem> items;
                try { items = market_.news(sym, 10); } catch (...) {}
                postToMainThread([this, sym, items]() {
                    auto it = symbols_.find(sym);
                    if (it == symbols_.end()) return;
                    it->second.news = items;
                    it->second.news_fetch_in_flight = false;
                });
            }).detach();
        }
        for (auto& n : s.news) {
            ImGui::BulletText("%s", n.title.c_str());
            ImGui::TextDisabled("    %s  \xC2\xB7  %s", n.source.c_str(), n.published.c_str());
        }
    }
}
