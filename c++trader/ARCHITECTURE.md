# c++trader — existing class structure (pre-Phase-2 baseline)

Written at the Phase 1 checkpoint, before Phase 2 modularization begins.
Describes the current (flat `src/`) layout so the modularization has a
clear map of what's moving where.

## File inventory

| File | Lines | Responsibility |
|---|---:|---|
| `models.h` | 77 | Plain data structs: `Order`, `Position`, `Alert`, `Account`, `Bar`, `Quote`, `NewsItem`. No behavior, just shapes. |
| `broker.h` / `broker.cpp` | 58 / 339 | `Broker`: multi-account ledger + local limit-order matching engine. |
| `market_data.h` / `market_data.cpp` | 44 / 286 | `MarketData`: libcurl + nlohmann/json client for Yahoo Finance's public endpoints. |
| `genetic_tuner.h` / `genetic_tuner.cpp` | 37 / 116 | `GeneticTuner` + `Genome`: evolves strategy timing parameters from real trade P/L. |
| `autotrader_bot.h` / `autotrader_bot.cpp` | 125 / 692 | `AutoTraderBot`: the trading strategy itself — the largest and most stateful class. |
| `ui_app.h` / `ui_app.cpp` | 77 / 597 | `UiApp` + `LiveTicker` + `SymbolState`: the entire Dear ImGui presentation layer. |
| `theme.h` | 146 | `Theme` namespace: color palette, ImGui style application, styled button/tooltip helpers. Pure presentation, no state. |
| `main.cpp` | 87 | GLFW/OpenGL3/ImGui bootstrap, object wiring, the frame loop. |

## Class responsibilities and key relationships

### `Broker` (`broker.h/.cpp`)
Owns `std::map<std::string, Account> accounts_` and a `current_` account
name. All trading verbs live here:
- `submitLimit` — validates (cash/share availability), appends an `Order`.
  Throws `std::invalid_argument` on validation failure (callers catch it).
- `process(symbol, price)` — the matching engine: scans open orders for
  this symbol, fills any that the price has crossed, updates `Position`/
  `Account` cash and P/L. Called every tick for every symbol with a live
  price, by `UiApp::tick`.
- `submitBracket`, `cancel`, `cancelAll`, `cancelAutobotOrders`,
  `panicClose` — order lifecycle management.
- `marketValue`, `equity`, `unrealized`, `totalUnrealized` — portfolio
  valuation, given an external `{symbol: price}` map (the caller owns
  "what is the current price," `Broker` doesn't fetch its own quotes).

Single global instance, constructed once in `main()`, passed by reference
to everything else. **Phase 2 target:** becomes `brokers/PaperBroker`
behind a new `BrokerInterface`; `ETradeBroker` will be a sibling
implementation, not a subclass of this one.

### `MarketData` (`market_data.h/.cpp`)
Stateless-ish HTTP client (holds no mutable trading state, just a
curl_global_init/cleanup pair). Every method issues its own request:
- `quote()` — 1m/5m chart bars + current price, with/without history.
- `news()` — hand-rolled RSS `<item>` scanner (deliberately not a full
  XML parser — title/link/pubDate/source is all that's needed).
- `trending()` — Yahoo's public trending-tickers list, used by
  `AutoTraderBot`'s discovery feature.
- `weekly_bars()` / `history_bars()` — longer-range data for the 20-week
  trend gate and the UI's 1yr/all-time history charts.

**Important existing constraint:** each `httpGet` call creates and tears
down its own `CURL*` easy handle. This was a real bug fix mid-port —
`AutoTraderBot` and `UiApp` both fire these calls from ad-hoc
`std::thread`s concurrently (research, weekly-trend, discovery, history
loads, quote polls can all be in flight at once), and libcurl easy
handles are not safe to share across threads. **Phase 3 (market-data
upgrade) must preserve this property** if it introduces any kind of
connection pooling/reuse — pool per-thread, not globally.

### `GeneticTuner` / `Genome` (`genetic_tuner.h/.cpp`)
Self-contained, no dependencies on `Broker` or `MarketData`. A genome is
`{buffer_pct, cooldown_sec, momentum_guard_pct}`. Maintains a population,
credits the currently "best" genome's fitness list on `recordTrade(pnl)`,
and evolves (rank, cull, crossover+mutate) every `evolve_every` trades.
`AutoTraderBot` owns one instance and reads `tuner.current()` on every
strategy decision. **Phase 2 target:** moves into `strategies/` as-is;
Phase 5 wants it reused as a general strategy-parameter optimizer with
separate train/validation data, which will mean it gains a second mode
(or a new wrapping class) rather than changing in place.

### `AutoTraderBot` (`autotrader_bot.h/.cpp`)
The largest, most stateful class — this is "the strategy" today, in a
single monolithic unit. Holds per-symbol maps (guarded by one
`std::mutex mu_`) for: last trade time, last research time, sentiment
score + cached headline, seen-headline sets (dedup), price history
(timestamped deque, used for swing low/avg/high and momentum), open
position open-time + peak-price-while-held, weekly trend + fetch state,
discovery state, and GA bookkeeping.

Core loop, called once per symbol per tick from `UiApp::tick`:
`evaluate(symbol, live_price)` →
1. Record price into the rolling window.
2. Kick off research/weekly-trend refresh if due (each spawns its own
   detached `std::thread`, posts results back via callbacks).
3. If on cooldown, stop.
4. If holding: panic-sell circuit breaker (pct/$ threshold, any age) →
   profit-lock ($ threshold) → hard take-profit (%) → 300s-stale exit
   (rest a sell at the peak price seen while holding, not the live
   price) → otherwise rest/maintain a highball sell near the swing high.
5. If flat: gate on sentiment, position-count limit, swing-average
   availability, momentum (reject if already running up fast), and the
   20-week trend — then rest/maintain a lowball buy below the 5-min
   average, with a 120s-reachability sanity check against the real
   recent trading range.

Talks to the outside world only through two callbacks set by `UiApp`:
`open_symbol_cb` (so discovery can open a new tab) and `open_symbols_cb`
(so discovery knows what's already watched) — this is the one place the
strategy currently reaches back into the UI layer, and it's the seam
Phase 2's `DecisionManager`/strategy-abstraction work should replace.

**Phase 2 target:** splits across `core/DecisionManager` (the
evaluate-loop orchestration and sell-rule precedence),
`strategies/Strategy` + concrete subclasses (the swing-range entry/exit
math becomes one strategy among several), and `risk/` (panic-sell,
position-count cap, cash checks). The research/discovery/weekly-trend
background-thread machinery is generic enough to become
`market/QuoteProvider` + `market/MarketCache` plumbing rather than bot
internals.

### `UiApp` / `LiveTicker` / `SymbolState` (`ui_app.h/.cpp`)
`UiApp` owns `std::map<std::string, SymbolState> symbols_` (one per open
tab) and a `last_prices_` map shared with `Broker`/`AutoTraderBot`.
`LiveTicker` is a small synthetic-price random walk around the last real
Yahoo quote (so the chart has motion between 15s real polls, same trick
the original Python app used). `SymbolState` bundles a ticker, rolling
price deque, cached news/history-bars, and load-in-flight flags.

`UiApp::tick(dt)` is the only place that advances simulated time: ticks
every `LiveTicker` every 0.3s, re-polls real quotes every 15s, and calls
into `bot_.evaluate()` + `broker_.process()` every 0.5s. `UiApp::draw()`
is pure rendering, called once per GLFW frame; all background-thread
results are marshaled back to the main thread through a small
`postToMainThread`/`drainMainThreadQueue` pending-callback queue (plain
functions + a mutex, not a full event bus).

**Phase 2 target:** splits into `ui/Dashboard`, `ui/Charts`,
`ui/StrategyPanel`; the tick-loop orchestration (which isn't really a UI
concern) likely moves to `core/EventManager` or `core/TradingEngine`,
leaving `UiApp` as a thinner render-only layer.

### `Theme` (`theme.h`)
Free functions + `inline const ImVec4` palette constants, applied once in
`main()` via `Theme::apply()`. No state, no class — intentionally just a
namespace of helpers (`buyButton`, `sellButton`, `dangerButton`,
`accentButton`, `hint`). Stays as-is under `ui/` in Phase 2.

### `main.cpp`
GLFW window + OpenGL3 context + ImGui context setup, constructs
`Broker`/`MarketData`/`AutoTraderBot`/`UiApp` in that dependency order,
opens two default symbols, then runs the frame loop (`tick` → `draw` →
render). This is the one place that will need to grow in Phase 2 to also
construct the risk manager, database, and (eventually) whichever
`BrokerInterface` implementation is configured.

## Known constraints to carry into Phase 2

1. **One mutex per `AutoTraderBot` instance** (`mu_`) currently guards
   *all* its per-symbol maps. Splitting the bot into multiple classes
   means either sharing one coarse lock across the new classes or
   introducing finer-grained locking per data structure — don't assume
   the current single-mutex pattern is safe to just copy-paste N times
   into N new classes without deciding which.
2. **No persistence yet.** Unlike the Python app, bot settings and
   account state are not saved across restarts. Phase 2's `database/`
   module is new functionality, not a port of something existing.
3. **`MarketData` per-call CURL handles** (see above) — preserve this
   under any Phase 3 provider-interface refactor.
4. **The bot→UI callback seam** (`open_symbol_cb`/`open_symbols_cb`) is
   the only circular dependency between layers today. Phase 2's module
   boundaries should resolve this explicitly (e.g. an event/command
   queue) rather than carry forward raw `std::function` callbacks
   crossing the core/ui boundary.
