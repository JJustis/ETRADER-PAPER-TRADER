#pragma once
#include "brokers/BrokerInterface.h"
#include "market/MarketData.h"
#include "market/MarketCache.h"
#include "core/DecisionManager.h"
#include "autotrader_bot.h"
#include "strategies/ClassicSwingBot.h"
#include "strategies/VolAdaptiveBot.h"
#include "core/EquitySamplePoint.h"
#include "core/AlpacaCredentials.h"
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <random>

// A simulated live-price ticker, ported from LiveTicker in
// paperyahootraderfinal.py — drifts a synthetic price around an
// anchor (the last real Yahoo quote) so the UI has something to
// render between real quote polls, same as the original app.
struct LiveTicker {
    double anchor_price = 0, anchor_change = 0, price = 0, prev_close = 0;
    double band = 0.01, step = 0.0002, drift = 0;
    bool paused = false;
    std::mt19937 rng{std::random_device{}()};

    void setAnchor(double p, double change);
    double tick();
    double changeVal() const { return price - prev_close; }
    double pct() const { return prev_close != 0 ? changeVal() / prev_close * 100.0 : 0.0; }
};

struct SymbolState {
    std::string symbol;
    LiveTicker ticker;
    std::deque<double> prices; // capped, for chart + bot SMA/avg input
    std::deque<double> price_timestamps; // parallel to prices, unix seconds —
                                          // lets the chart place trade markers
                                          // at the right x position by matching
                                          // an order's filled_ts to the nearest
                                          // tick instead of guessing by index
    double last_price = 0;
    bool has_quote = false;

    // Genuine real-time ticks only, gathered after this symbol was
    // opened -- deliberately separate from prices[]/price_timestamps[]
    // above, which get Yahoo's historical closes backfilled into them
    // at symbol-open with FAKE recent timestamps (spaced back from
    // "now" at the live-tick interval, since Yahoo's history has no
    // real per-point timestamp of its own). That contamination made a
    // 120s/5min window computed from prices[] include day-old closing
    // prices as if they'd "just happened," producing nonsensical
    // Bid/Ask (confirmed live: PANW/AZO spreads of $50-$400) --
    // Bid/Ask must only ever be computed from this clean buffer.
    std::deque<double> live_ticks;
    std::deque<double> live_tick_timestamps;
    double opened_ts = 0; // when this symbol was first opened -- for the "warming up" status bar
    std::vector<NewsItem> news;
    double last_news_fetch = 0;
    bool news_fetch_in_flight = false;

    // History sub-view (20wk/1y/all-time), lazy-loaded on tab open.
    std::vector<Bar> history_20wk, history_1y, history_max;
    bool history_20wk_loaded = false, history_1y_loaded = false, history_max_loaded = false;
    bool history_20wk_loading = false, history_1y_loading = false, history_max_loading = false;

    // Independent of ticker/last_price above (which track whichever
    // broker is active) -- always shows live Alpaca's own real price,
    // animated the same smooth way, regardless of what's selected in
    // the broker dropdown. Only populated if main.cpp wired a live-
    // Alpaca quote fetcher via setLiveAlpacaQuoteFetcher().
    LiveTicker live_alpaca_ticker;
    bool has_live_alpaca_quote = false;
};

class UiApp {
public:
    UiApp(BrokerInterface& broker, MarketData& market, AutoTraderBot& bot,
         MarketCache& market_cache, DecisionManager& decisions);

    // Live broker switch -- see AutoTraderBot::setBroker's comment for
    // why this is a pointer reassignment rather than a restart. Also
    // forwards the switch to bot_ so both halves of the app point at
    // the same broker.
    void setBroker(BrokerInterface& broker);

    // The currently active broker -- e.g. so main.cpp can open tabs
    // for whatever positions it actually holds, which may differ from
    // the PaperBroker instance passed to the constructor once the
    // user has switched to Alpaca.
    BrokerInterface& activeBroker() { return *broker_; }

    // For main.cpp to pass into PersistenceStore::save()/load() so
    // manual overrides persist across restarts.
    ManualOverride& manualOverrides() { return manual_overrides_; }

    // Registers a broker as selectable in the top-of-app dropdown
    // (Paper / Alpaca Paper / Alpaca Live / ...). `label` is shown in
    // the dropdown. The first broker registered becomes the
    // initially-selected one. `is_remote` marks brokers whose
    // process() makes a real network call (Alpaca, E*TRADE) so tick()
    // polls them on a slow, background-threaded cadence instead of
    // PaperBroker's free, synchronous, every-0.3s local check --
    // calling a remote process() at local-broker speed is what made
    // the UI stutter before this flag existed.
    void registerBroker(const std::string& label, BrokerInterface& broker, bool is_remote = false);

    // Independent of which broker is active in the dropdown -- shows
    // live Alpaca's real price next to every open symbol's normal
    // "Live" display, animated the same way, so it's always visible
    // regardless of what's currently selected. std::function so this
    // header doesn't need to know about AlpacaBroker at all; main.cpp
    // wires it to alpacaLive->fetchMarketQuote only if live credentials
    // are actually configured. Returns price <= 0 on failure/no data.
    void setLiveAlpacaQuoteFetcher(std::function<double(const std::string& symbol)> fetcher) {
        live_alpaca_quote_fetcher_ = std::move(fetcher);
    }

    // Optional second strategy (verbatim-ported from the original
    // Python app's AutoTraderBot, before Phase 6-8 diverged it --
    // see ClassicSwingBot's header comment) -- selectable alongside
    // the current AutoTraderBot via a dropdown next to the broker
    // selector. Not registered unless main.cpp calls this; if never
    // called, the UI behaves exactly as before this feature existed.
    void registerClassicBot(ClassicSwingBot& classic);

    // Third strategy option: volatility-adaptive mean reversion (see
    // VolAdaptiveBot's header comment). Same optional-registration
    // pattern as registerClassicBot().
    void registerVolAdaptiveBot(VolAdaptiveBot& vol);

    void openSymbol(const std::string& symbol, bool select);
    std::set<std::string> openSymbols();

    // Called once per frame from main.cpp's render loop.
    void draw();

    // Drives price ticks + bot evaluation on a wall-clock cadence,
    // called once per frame (frame time used as the tick delta).
    void tick(double dt);

    // Exposed so main.cpp's PersistenceStore round-trip can save/
    // restore the Dashboard's profit timeline across restarts (there
    // have been many restarts during active debugging, and the chart
    // should survive them like everything else persisted).
    const std::deque<EquitySamplePoint>& equityHistory() const { return equity_history_; }
    void restoreEquityHistory(const std::deque<EquitySamplePoint>& samples) { equity_history_ = samples; }

    // Lets a forced/profit-lock market sell get its fill CONFIRMED
    // immediately instead of waiting up to 5s for the next scheduled
    // poll cycle -- PaperBroker fills synchronously in the same call,
    // so its trades are visibly "done" instantly; a remote broker's
    // order is placed instantly too, but the local mirror only learns
    // it actually filled once applyOrderUpdates() runs. Wired from
    // AutoTraderBot via a callback (see main.cpp) rather than a direct
    // reference, since AutoTraderBot doesn't otherwise know about
    // UiApp. Safe to call even if a poll is already in flight --
    // pollRemoteBrokerInBackground() itself no-ops in that case.
    void pollRemoteBrokerNow() { pollRemoteBrokerInBackground(); }

private:
    BrokerInterface* broker_;
    MarketData& market_;
    AutoTraderBot& bot_;
    MarketCache& market_cache_;
    DecisionManager& decisions_;

    std::map<std::string, SymbolState> symbols_;
    std::map<std::string, double> last_prices_;
    std::string selected_symbol_;
    bool show_dashboard_ = true;
    char lookup_buf_[32] = "";

    double live_tick_accum_ = 0, bot_tick_accum_ = 0, quote_poll_accum_ = 0;
    double quote_dispatch_accum_ = 0;
    std::deque<std::pair<std::string, bool>> pending_quote_requests_;
    std::set<std::string> quote_request_queued_;
    // Up to kMaxConcurrentQuoteRequests may be in flight at once rather
    // than a hard single slot -- with many open symbols (confirmed
    // live: 17+ tabs), one-at-a-time serialization meant a full refresh
    // cycle could take much longer than the 15s re-poll interval to
    // drain, so later symbols in the list silently went longer and
    // longer between real updates, which is exactly what "the live
    // price isn't updating" reported for symbols further down the
    // list. A handful of concurrent requests keeps a full cycle fast
    // without reintroducing the original flooding problem (hundreds of
    // simultaneous requests) this serialization existed to prevent.
    // Each in-flight slot's own start time is tracked so the watchdog
    // below can detect and recover a genuinely stuck one individually.
    // Raised from 4 -- tuned originally for ~17 open tabs, but with 80+
    // tabs open (confirmed live) even a 3s poll interval couldn't drain
    // the queue between cycles at 4 concurrent slots, so most symbols'
    // "Live" price looked frozen far longer than 3s despite the faster
    // poll interval. Still bounded/watchdogged, not a flood.
    static constexpr int kMaxConcurrentQuoteRequests = 12;
    std::map<std::string, double> quote_requests_in_flight_; // symbol -> started_ts
    // Watchdog: a single quote worker can take up to ~45s in the worst
    // case (Yahoo full timeout, then Alpaca, then Yahoo fallback, each
    // with their own 15s curl timeout) if a provider is slow/
    // unreachable for one symbol. Forcibly frees any slot stuck well
    // past any legitimate worst-case duration so the queue can't wedge
    // permanently.
    static constexpr double kQuoteDispatchWatchdogSec = 60.0;

    // Independent live-Alpaca quote poll -- separate cadence/queue from
    // the broker-dependent quote pipeline above, since this must keep
    // running regardless of which broker is active in the dropdown.
    std::function<double(const std::string& symbol)> live_alpaca_quote_fetcher_;
    double live_alpaca_poll_accum_ = 0;
    std::set<std::string> live_alpaca_fetch_in_flight_;
    void pollLiveAlpacaQuotes();

    double broker_poll_accum_ = 0;
    double equity_sample_accum_ = 0;
    std::deque<EquitySamplePoint> equity_history_;
    void sampleEquity();
    void drawEquityChart(float height);

    // Average $/minute, $/hour, $/day profit rate, derived from the
    // equity_history_ samples (account equity = cash + positions,
    // includes unrealized P&L, not just realized) -- shown on the
    // Dashboard and repeated on every symbol tab per explicit request,
    // even though it's an account-wide figure, not symbol-specific.
    void drawAvgProfitRates();

    // Bid/Ask (120s-low+offset / 5min-high, see requestQuote()'s
    // comment) refresh on their own fixed 60s cadence, independent of
    // the ~15s quote-poll cycle -- holds steady for a full minute at a
    // time rather than jittering with every quote poll.
    double bid_ask_refresh_accum_ = 0;
    void refreshBidAskFromHistory();
    bool broker_poll_in_flight_ = false;

    struct RegisteredBroker {
        std::string label;
        BrokerInterface* broker;
        bool is_remote;
    };
    std::vector<RegisteredBroker> registered_brokers_;
    int active_broker_idx_ = -1;
    void drawBrokerSelector();

    // "Configure Alpaca..." modal -- lets a packaged build's user enter
    // Paper/Live API key+secret through the UI instead of hand-editing
    // ~/.cpptrader_alpaca.json, which a non-technical user wouldn't
    // know to do. Writes via AlpacaCredentials::save(); takes effect on
    // next launch (brokers are constructed once in main.cpp before
    // UiApp exists, so a freshly-entered credential can't retroactively
    // register a new broker into registered_brokers_ without a much
    // more invasive runtime-reconstruction change, which is out of
    // scope here -- the modal says this explicitly).
    bool want_open_alpaca_creds_modal_ = false;
    char alpaca_paper_key_buf_[64] = "";
    char alpaca_paper_secret_buf_[80] = "";
    char alpaca_live_key_buf_[64] = "";
    char alpaca_live_secret_buf_[80] = "";
    std::string alpaca_creds_save_msg_;
    void drawAlpacaCredentialsModal();

    bool activeBrokerIsRemote() const;
    // Remote brokers must be evaluated against their latest real anchor,
    // not LiveTicker's cosmetic between-poll animation. The local Paper
    // profile keeps the animated price because its matching engine is local.
    double strategyEvaluationPrice(const std::string& symbol,
                                   double fallback) const;
    // Mark remote positions at the executable bid when available, so the
    // P/L shown in the UI matches the price the exit logic can actually sell
    // against. Local Paper keeps using its animated matching price.
    double positionMarkPrice(const std::string& symbol, double fallback) const;
    void pollRemoteBrokerInBackground();

    ClassicSwingBot* classic_bot_ = nullptr; // nullptr unless registerClassicBot() was called
    VolAdaptiveBot* vol_bot_ = nullptr;      // nullptr unless registerVolAdaptiveBot() was called
    // Original is the same trading system that powers the local Paper
    // broker, exposed as an explicit choice so it can be selected as the
    // Alpaca-facing mirror without maintaining a second copy of the rules.
    enum class ActiveStrategy { Current, Original, Classic, VolAdaptive };
    ActiveStrategy active_strategy_ = ActiveStrategy::Current;
    void drawStrategySelector();
    void drawClassicBotPanel();
    void drawVolAdaptiveBotPanel();

    // Manual price override (see ManualOverride.h), set from the
    // Positions table's right-click menu. Shared across all three
    // bots -- owned here since UiApp is what wires up every bot and
    // broker, same role as registered_brokers_ etc.
    ManualOverride manual_overrides_;
    // Modal state for the "Set manual override" popup -- which symbol
    // it's currently editing (empty = not open) and the raw text
    // fields, since ImGui's InputText needs a persistent char buffer,
    // not a value re-initialized every frame.
    std::string override_editing_symbol_;
    char override_buy_buf_[32] = "";
    char override_sell_buf_[32] = "";
    char override_dollars_buf_[32] = "";
    // OpenPopup() for a modal must be called from the same ID-stack
    // level the modal's BeginPopupModal() lives at -- calling it from
    // inside a DIFFERENT already-open popup (the right-click context
    // menu) silently fails to actually open the modal, since the
    // context menu closes itself the same frame a MenuItem is
    // clicked. Deferred via this flag instead: the context menu just
    // requests the open, and drawManualOverrideModal() (called from
    // drawDashboard()'s top level, outside any other popup) performs
    // the actual OpenPopup() call.
    bool want_open_override_modal_ = false;
    void drawManualOverrideModal();

    void requestQuote(const std::string& symbol, bool full);
    void fetchQuoteInBackground(const std::string& symbol, bool full);
    void dispatchNextQuoteRequest();
    void drawDashboard();
    void drawSymbolTab(SymbolState& s);
    void drawPriceChart(const SymbolState& s, float height);
    void drawSignalTable(const std::string& symbol);
    void drawHistoryChart(const std::vector<Bar>& bars, const char* label, float height);
    void drawBotPanel();
};
