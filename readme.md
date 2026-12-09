# C++ Trader — Real-Time Paper & Live Trading Sandbox

A Dear ImGui desktop trading dashboard, written in C++20. Trades against a
local simulated paper broker out of the box, or against real [Alpaca
Markets](https://alpaca.markets) accounts (paper sandbox or real live
trading) once you add API credentials. Runs three selectable autonomous
strategies, a genetic-algorithm tuner, news-sentiment screening, 20-week/
1-year trend classification, and account-wide risk controls.

> ⚠️ **Live trading places real orders with real money.** Test thoroughly on
> the local Paper broker and Alpaca's Paper sandbox first. This project is
> educational/experimental software and not investment advice.

A legacy single-file Python/Tkinter prototype (`etraderprog.py`) also lives
in this repo for reference, but **c++trader is the actively developed,
primary version** — the Python script is unmaintained.

---

## Table of contents

- [Feature list](#feature-list)
- [Dependencies](#dependencies)
- [Building (Linux/macOS)](#building-linuxmacos)
- [Building for Windows](#building-for-windows)
- [Running](#running)
- [Setting up Alpaca](#setting-up-alpaca)
- [Brokers](#brokers)
- [Strategies](#strategies)
- [Dashboard](#dashboard)
- [Risk controls](#risk-controls)
- [Persistence](#persistence)
- [Project layout](#project-layout)
- [Testing](#testing)
- [Troubleshooting](#troubleshooting)
- [What this program is *not*](#what-this-program-is-not)
- [License](#license)

---

## Feature list

**Brokers**
- Local Paper broker — free, instant, simulated fills, no account needed.
- Alpaca Paper — real market data, Alpaca's sandbox matching engine.
- Alpaca Live — real orders, real money, same code path as Paper.
- Switchable live from the Broker dropdown; switching re-syncs positions/
  orders from whichever account you just selected.

**Strategies** (pick one from the Strategy dropdown; each can run
independently against whichever broker is active)
- **Current** — swing-range lowball/highball limit trading: buy near the
  actual 5-minute low (falling back to the 120-second low if unfilled after
  5 minutes), sell near the 5-minute high. Profit-lock (instant sell once
  unrealized P/L hits a dollar target), an "aged" smaller profit-take after
  5 minutes of holding without reaching the full target, a fast-drop panic
  exit, a hard %/$ panic-loss circuit breaker, and a 300-second "never sell
  at a loss until this old, then force-exit" rule.
- **Classic** — a verbatim port of the original, simpler Python strategy
  (plain swing-high/low targeting, percentage stop-loss, no trailing stop).
- **VolAdaptive** — a volatility-adaptive mean-reversion strategy: buy/sell
  targets scale with each symbol's own realized volatility, with a minimum
  required profit margin before a trade is even considered.

**Market intelligence**
- 20-week and 1-year trend classification per symbol (via Yahoo weekly/
  yearly bars). A confirmed uptrend (both agree, no 10%+ dip off the peak)
  gets priority in auto-discovery; a 20-week downtrend unblocks new buys but
  switches the exit target to a tight 1%-above-cost rise instead of the
  normal swing-high target.
- Auto-discovery: scans Yahoo's trending-tickers list every 2 minutes for
  bullish headline sentiment, and again every 6 minutes specifically for
  high-volatility, rising candidates.
- Cached per-symbol news sentiment (keyword-scored headlines), persisted to
  disk so it survives restarts.
- Real-time Bid/Ask columns computed from each symbol's own recent price
  history (120-second low / 5-minute high) rather than trusting a possibly
  broken real-time quote feed, refreshed on a steady 60-second cadence.

**Safety**
- Hard per-broker guards against overselling into an accidental short
  position (checks the real/live position before every sell, not a
  potentially-stale local cache).
- Debounced buy/sell placement so a single fast fill can't be mistaken for
  "still pending" and get duplicated.
- Account-wide risk manager: daily-loss kill switch, per-symbol exposure
  cap (default 50% of equity), and a trade-rate limiter.
- Manual price override per symbol (right-click a position) that replaces
  the bot's own targeting entirely for that symbol.

**Dashboard**
- Account value, cash, positions value, realized/unrealized P&L.
- Profit Timeline chart — account equity and realized P&L sampled every 30
  seconds, persisted across restarts.
- Open Orders table (cap, live price, computed bid/ask, status, note).
- Positions table (avg cost, last, live sell target, unrealized P&L; shorts
  shown in red and clearly labeled if one ever slips through).
- Filled Orders table — the last 30 fills with realized P&L on the closing
  leg.
- Per-symbol Strategy Signals table showing every strategy's current
  Buy/Sell/Hold read and the reason, even when idle.

---

## Dependencies

- A C++20 compiler (tested with GCC 14) and CMake 3.16+.
- **GLFW3** and **OpenGL** (windowing/rendering backend for the GUI).
- **libcurl** (HTTP requests to Yahoo Finance and Alpaca).
- **OpenSSL** (OAuth1 signing for the optional E*TRADE broker path).
- **nlohmann/json** (JSON parsing).
- **Dear ImGui** — vendored as source under `c++trader/third_party/imgui`,
  no package manager entry needed.

Debian/Ubuntu:

```bash
sudo apt install build-essential cmake pkg-config \
    libglfw3-dev libcurl4-openssl-dev nlohmann-json3-dev libgl1-mesa-dev \
    libssl-dev
```

Fedora:

```bash
sudo dnf install gcc-c++ cmake pkgconf-pkg-config \
    glfw-devel libcurl-devel json-devel mesa-libGL-devel openssl-devel
```

macOS (Homebrew):

```bash
brew install cmake glfw curl nlohmann-json openssl
```

---

## Building (Linux/macOS)

```bash
cd c++trader
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
```

This produces `c++trader/build/cpptrader`, plus a `cpptrader_tests` test
binary and a small `cleanup_alpaca_duplicates` utility (see
[Troubleshooting](#troubleshooting)).

If `third_party/imgui` is ever missing (e.g. a fresh clone that excluded
it), re-vendor it with:

```bash
git clone --depth 1 --branch v1.91.5 https://github.com/ocornut/imgui.git \
    c++trader/third_party/imgui
rm -rf c++trader/third_party/imgui/.git
```

---

## Building for Windows

There's a ready-made cross-compile script, `c++trader/build_windows.sh`,
that produces a single self-contained `cpptrader.exe` (statically linked —
no DLLs to ship, just standard Windows system libraries) using MinGW-w64
from Linux.

It expects prebuilt Windows libraries for GLFW/cURL/OpenSSL under
`c++trader/win-deps/{include,lib}` (not included in this repo — bring your
own, e.g. from a MinGW package set, MXE, or vcpkg's mingw triplet) and a
vendored `c++trader/third_party/nlohmann/json.hpp`.

```bash
sudo apt install g++-mingw-w64-x86-64
cd c++trader
./build_windows.sh
```

Output: `c++trader/dist/windows/cpptrader.exe`.

---

## Running

```bash
./build/cpptrader
```

A window opens with a Dashboard tab and a couple of default symbol tabs. Use
the lookup box at the top to open more symbols — click the ticker buttons at
the top to switch between open tabs (they wrap into as many rows as needed).

The **Auto-Trader Bot** panel on the Dashboard controls the active strategy:
trade size, take-profit %, profit-lock $, max positions, aggressiveness,
panic thresholds, and auto-discover. The **STOP BOT** / **RUNNING** button
enables or disables trading entirely for whichever strategy is selected.

---

## Setting up Alpaca

You don't need to hand-edit any config file. Click **Configure Alpaca...**
next to the Broker dropdown at the top of the window:

1. Get API keys from your account at [alpaca.markets](https://alpaca.markets).
   **Paper and Live each have their own separate key pair** — they are not
   interchangeable, a paper key will not work against the live endpoint.
2. Paste the Paper key/secret (and, optionally, the Live key/secret) into
   the modal and click **Save**.
3. Restart the app. Alpaca Paper and/or Alpaca LIVE then appear as
   selectable options in the Broker dropdown (brokers are constructed once
   at startup, so a freshly-saved credential needs a relaunch to take
   effect).

Credentials are stored in `~/.cpptrader_alpaca.json` (your home directory,
outside the repo, never committed) as:

```json
{
  "api_key": "...",
  "api_secret": "...",
  "live_api_key": "...",
  "live_api_secret": "..."
}
```

The `live_*` fields are optional — leave them out (or blank) if you only
want Paper trading available.

---

## Brokers

| Broker | Real money? | Notes |
|---|---|---|
| Paper (local) | No | Instant local fills, no network calls, no account. |
| Alpaca Paper | No | Real Alpaca sandbox, real market data, fake money. |
| Alpaca LIVE | **Yes** | Real orders against your real Alpaca account. |

Switching the Broker dropdown re-points both the dashboard and whichever
strategy is active at the newly-selected account, and clears cooldown/
open-trade tracking (which referenced the previous broker's orders).

---

## Strategies

Pick one from the Strategy dropdown — only the selected strategy evaluates
and places orders; the others sit idle but keep their own settings panel.

- **Current** (`AutoTraderBot`) — the primary, most actively developed
  strategy. See [Feature list](#feature-list) above for its full rule set.
- **Classic** (`ClassicSwingBot`) — a verbatim port of the original,
  simpler Python prototype's logic, kept as a separate class rather than
  sharing code with Current.
- **VolAdaptive** (`VolAdaptiveBot`) — volatility-scaled mean reversion,
  a different design from either of the above.

---

## Dashboard

See [Feature list](#feature-list) for what each table shows. A right-click
on any row in the Positions table opens a context menu: sell immediately at
market, or set/clear a manual price override for that symbol (which then
replaces the active strategy's own targeting entirely for that symbol until
cleared).

---

## Risk controls

Configured via `AccountRiskManager` (`src/risk/AccountRiskManager.h`):

- **Daily loss kill switch** — once the account's realized P&L for the
  current (local) calendar day crosses a configured loss limit, new order
  placement halts account-wide until manually reset or the next day.
- **Per-symbol exposure cap** — default 50% of total equity; a buy that
  would push one symbol's position value past this is skipped.
- **Trade rate limiter** — caps how many orders can be placed in a given
  window, to avoid a runaway loop hammering the broker.

---

## Persistence

State is written to `~/.cpptrader_state.json` every 30 seconds and on
clean exit: account balances/positions/orders (local Paper broker only —
Alpaca's own servers are the source of truth for Alpaca accounts), bot
settings, GA genome population, open symbol tabs, manual overrides, the
Profit Timeline's full equity history, and the per-symbol sentiment/
seen-headline cache.

Delete `~/.cpptrader_state.json` to reset to a fresh $10,000 Paper account.

---

## Project layout

```
c++trader/
├── src/
│   ├── main.cpp                  # entry point, broker/strategy wiring
│   ├── autotrader_bot.{h,cpp}    # Current strategy + research/discovery/GA orchestration
│   ├── models.h                  # Order, Position, Account, Quote, Bar
│   ├── brokers/
│   │   ├── BrokerInterface.h     # common interface all brokers implement
│   │   ├── PaperBroker.{h,cpp}   # local simulated matching engine
│   │   ├── AlpacaBroker.{h,cpp}  # Alpaca REST adapter (paper + live)
│   │   ├── EtradeBroker.{h,cpp}  # optional E*TRADE OAuth1 sandbox path
│   │   └── BacktestBroker.{h,cpp}
│   ├── strategies/
│   │   ├── Strategy.h            # common strategy interface
│   │   ├── StrategySignal.h      # Buy/Sell/Hold + confidence model
│   │   ├── ClassicSwingBot.{h,cpp}
│   │   ├── VolAdaptiveBot.{h,cpp}
│   │   └── GeneticTuner.{h,cpp}  # evolves timing params from real trade P/L
│   ├── core/
│   │   ├── DecisionManager.h     # strategy-signal arbitration
│   │   ├── PersistenceStore.{h,cpp}
│   │   ├── ManualOverride.h
│   │   ├── AlpacaCredentials.{h,cpp}
│   │   └── EquitySamplePoint.h
│   ├── market/
│   │   ├── MarketData.{h,cpp}    # Yahoo Finance public endpoints
│   │   └── MarketCache.h         # anchor/staleness tracking
│   ├── risk/
│   │   └── AccountRiskManager.{h,cpp}
│   └── ui/
│       ├── UiApp.{h,cpp}         # Dear ImGui dashboard/symbol tabs
│       └── Theme.{h,cpp}
├── tests/                        # cpptrader_tests (ctest), one file per unit
├── tools/
│   └── cleanup_alpaca_duplicates.cpp  # manual utility, see Troubleshooting
├── third_party/imgui/            # vendored Dear ImGui source
├── CMakeLists.txt
└── build_windows.sh              # MinGW-w64 cross-compile script
```

---

## Testing

```bash
cd c++trader/build
ctest --output-on-failure
```

Tests cover the matching engine, risk manager, decision manager, GA tuner,
persistence round-tripping, OAuth1 signing, and the Alpaca broker adapter
(with a mocked HTTP layer — no real network calls).

---

## Troubleshooting

**An Alpaca broker option isn't showing up in the dropdown**
Check `~/.cpptrader_alpaca.json` has non-empty `api_key`/`api_secret` (for
Paper) or `live_api_key`/`live_api_secret` (for Live), and that you
restarted the app after saving — see [Setting up Alpaca](#setting-up-alpaca).
A failed load is also logged into the Dashboard's log panel on launch.

**Duplicate/stuck orders piling up on Alpaca**
Build and run the included cleanup utility, which cancels every open order
on the selected Alpaca account:

```bash
./build/cleanup_alpaca_duplicates          # paper (default)
./build/cleanup_alpaca_duplicates --live   # live (requires typing YES to confirm)
```

**Bid/Ask columns show "-"**
A symbol needs 5 real minutes of live tick history since its tab was opened
before Bid/Ask will compute (a status bar at the top shows how many symbols
are still "warming up" and how much longer). This also prevents Yahoo's
historical-close backfill from ever being mistaken for live data.

**Blank chart / no quote for a symbol**
Yahoo occasionally rate-limits. The app falls back to Alpaca's own quote
endpoint when Alpaca is the active broker; otherwise wait a few seconds for
the next poll (every ~15s).

**Windows build fails to link**
Check that `c++trader/win-deps/{include,lib}` actually contains Windows
(not Linux) builds of GLFW/cURL/OpenSSL, and that `g++-mingw-w64-x86-64` is
installed. See [Building for Windows](#building-for-windows).

---

## What this program is *not*

- **Not** investment advice.
- **Not** a guarantee of profit — every strategy here can and does lose
  money; test on Paper extensively before ever selecting Alpaca LIVE.
- **Not** a market-data source of record. Yahoo's endpoints are public but
  unofficial and can change without notice; Alpaca's own data is used
  wherever available as the broker of record.

---

## License

Educational/experimental software. Use at your own risk, especially with
Alpaca LIVE trading. No warranty of any kind. Not affiliated with or
endorsed by Alpaca Markets, Yahoo, or E*TRADE/Morgan Stanley.
