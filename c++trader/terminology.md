# C++Trader — Stock Market Terminology Guide

A practical trading dictionary covering the stock market, automated
micro-trading, brokerage systems, technical analysis, options, and
algorithmic trading — organized from beginner concepts through more
advanced terminology, with notes on how each relates to this codebase.

---

## Table of contents

1. [Understanding the stock market](#1-understanding-the-stock-market)
2. [Stock splits and corporate actions](#2-stock-splits-and-corporate-actions)
3. [Market prices, quotes, and liquidity](#3-market-prices-quotes-and-liquidity)
4. [Trading orders and execution](#4-trading-orders-and-execution)
5. [Trading styles and strategies](#5-trading-styles-and-strategies)
6. [Technical analysis and indicators](#6-technical-analysis-and-indicators)
7. [Options terminology](#7-options-terminology)
8. [Portfolio performance and financial measurements](#8-portfolio-performance-and-financial-measurements)
9. [Algorithmic trading terminology](#9-algorithmic-trading-terminology)
10. [Terms specific to automated micro-trading](#10-terms-specific-to-automated-micro-trading)
11. [How these terms fit into C++Trader](#11-how-these-terms-fit-into-ctrader)
12. [The most important concepts to learn first](#12-the-most-important-concepts-to-learn-first)

---

## 1. Understanding the stock market

**Stock**
Ownership in a publicly traded company. Buying Apple stock makes you a
shareholder in Apple.

**Share**
An individual unit of stock ownership. Buying 10 shares at $20 each is a
$200 investment before fees.

**Ticker symbol**
The short code identifying a security — `AAPL` (Apple), `MSFT`
(Microsoft), `NVDA` (NVIDIA), `TSLA` (Tesla), `AMZN` (Amazon). C++Trader
uses ticker symbols to request market data and submit orders.

**Stock exchange**
A marketplace for securities — NYSE, NASDAQ, CBOE.

**Brokerage**
Provides access to financial markets and facilitates trading — Alpaca,
E\*TRADE, Charles Schwab, Interactive Brokers, Fidelity. C++Trader connects
to a brokerage through an API rather than touching an exchange directly.

**Market capitalization**
The total market value of a company's outstanding shares.

```
Market Cap = Share Price × Outstanding Shares
```

Companies are commonly categorized as small-cap, mid-cap, or large-cap.

**Float**
The number of shares available for public trading. A smaller float can mean
more dramatic price movements, since fewer shares are available to trade.

**ETF (Exchange-Traded Fund)**
A basket of investments packaged into a fund that trades on an exchange
like a stock — e.g. a fund tracking the S&P 500 or Nasdaq-100.

**Index**
Measures the performance of a group of securities — S&P 500, Nasdaq
Composite, Dow Jones Industrial Average, Russell 2000. Useful for comparing
an individual stock or strategy against the broader market.

**IPO (Initial Public Offering)**
When a private company first offers shares to public investors.

---

## 2. Stock splits and corporate actions

**Stock split**
Increases share count while proportionally decreasing price per share. A
2-for-1 split on 10 shares at $100 (=$1,000 total) becomes 20 shares at $50
(still $1,000 theoretical value) — it does not automatically make
shareholders richer.

**Reverse stock split**
Reduces share count while proportionally increasing price per share. A
1-for-10 reverse split on 100 shares at $2 (=$200) becomes 10 shares at $20
(still $200 theoretical value). Sometimes used to meet minimum exchange
listing requirements.

**Dividend**
A distribution of company profits or assets to eligible shareholders,
usually cash, sometimes additional shares.

**Ex-dividend date**
The date a stock begins trading without the right to the upcoming
dividend. You generally must own shares before this date to qualify.

**Dividend yield**

```
Dividend Yield = (Annual Dividend / Share Price) × 100
```

**Merger**
Two companies combining their businesses.

**Acquisition**
One company purchasing another company or its assets.

**Spin-off**
A company separates part of its business into an independent company,
sometimes distributing shares to existing shareholders.

**Delisting**
A security is removed from an exchange, voluntarily or for failing to meet
listing requirements.

**Corporate action**
Any event that changes a company's securities or affects shareholders —
splits, reverse splits, dividends, mergers, acquisitions, spin-offs.

> **Why C++Trader needs to understand this:** a stock split changes share
> count and the historical price series. Indicators, historical returns,
> and position tracking all need to account for corporate actions.

---

## 3. Market prices, quotes, and liquidity

**Bid**
The highest displayed price a buyer is currently offering. If the bid is
$50.10, a buyer wants to pay $50.10/share.

**Ask**
The lowest displayed price a seller is currently requesting, also called
the offer. If the ask is $50.15, a seller wants $50.15/share.

**Bid-ask spread**

```
Spread = Ask − Bid
```

Bid $50.10, ask $50.15 → spread $0.05. Critical for micro-trading, where a
small potential profit can be fully consumed by the spread.

**Midpoint**

```
Midpoint = (Bid + Ask) / 2
```

A useful reference price, but not necessarily an executable one.

**Last price**
The price of the most recent reported trade — not necessarily the price
you can buy or sell at right now.

**Volume**
The number of shares traded over a period. High volume generally means
more trading activity.

**Average Daily Volume (ADV)**
The average number of shares traded per day over a selected period — used
to evaluate liquidity.

**Liquidity**
How easily a stock can be bought or sold without significantly moving its
price. Highly liquid stocks tend to have more participants, more volume,
and narrower spreads.

**Market depth**
The quantity of buy and sell orders available at different price levels —
e.g. 500 shares at $50.10, 1,000 at $50.05, 700 at $50.00.

**Order book**
Displays outstanding buy and sell orders — a key input for advanced
automated trading.

**Level 1 data**
Best bid, best ask, bid size, ask size, last trade price, last trade
volume.

**Level 2 data**
Deeper market data showing additional bid/ask levels beyond the best —
helps identify where significant size is sitting.

**Volatility**
How much a stock's price fluctuates. High volatility = bigger swings; low
volatility = relatively stable.

**Slippage**
When an order executes at a different price than expected. Expecting to
buy at $50.00 but filling at $50.08 is $0.08/share of slippage — this can
seriously damage a strategy targeting tiny profits.

**Liquidity risk**
The risk that you can't enter or exit a position at a reasonable price
because there aren't enough buyers or sellers.

---

## 4. Trading orders and execution

**Market order**
Buy or sell immediately at the best available price. Prioritizes execution
over price — no price guarantee, can slip, can be costly in illiquid
names.

**Limit order**
Specifies the max price you'll pay (buy) or min price you'll accept
(sell). A buy limit at $49.90 on a $50 stock won't execute above $49.90 —
but may never execute at all.

**Stop order**
Becomes a market order once its stop price is reached — often used to
trigger an entry or exit.

**Stop-limit order**
Becomes a limit order once the stop price is triggered — gives price
control, but no execution guarantee.

**Stop-loss**
A risk-management rule that closes a position if price moves against you.
Entry $50, stop $49 → $1/share planned risk (a gap or execution issue can
still produce a larger real loss).

**Take-profit**
Closes a position once it reaches a target. Entry $50, target $50.50.

**Bracket order**
An entry combined with linked protective exits (one profit-take, one
stop-loss) — executing one side typically cancels the other, depending on
broker support.

**Trailing stop**
A stop that follows price as it moves favorably. Buy at $50 with a $1
trailing stop: price rises to $55, stop moves to $54; if price then falls,
the stop generally doesn't move back down.

**Fill**
An executed portion of an order.

**Partial fill**
Only part of the requested quantity executes — e.g. 40 of 100 shares.

**Order rejection**
A broker or venue refuses an order — insufficient buying power, invalid
parameters, unsupported order type, market restrictions, risk controls.

**Time in force**
How long an order stays active:
- **DAY** — expires at end of session
- **GTC** — Good Till Canceled
- **IOC** — Immediate or Cancel
- **FOK** — Fill or Kill

**Order routing**
Directing a trade to an exchange, market maker, or other execution venue.

**Settlement**
Completing the exchange of securities and cash after a trade. U.S. stocks
and ETFs generally use **T+1** settlement.

**T+1**
A trade generally settles one business day after the transaction date —
matters for managing available cash and trading restrictions.

---

## 5. Trading styles and strategies

**Day trading**
Opening and closing positions within the same trading day.

**Swing trading**
Holding positions for days or weeks to capture larger price moves.

**Scalping**
Capturing small price movements through frequent trades — buy $50.00, sell
$50.05, $0.05/share gross. Spreads, slippage, fees, and timing can erase
that gain entirely.

**Micro-trading**
Informal term for trading focused on small price movements, small position
sizes, or frequent transactions — not a formally standardized category.
This is the general style C++Trader is built around.

**Momentum trading**
Attempts to ride stocks moving strongly in one direction — rising price,
rising volume, strong recent momentum, price above a moving average.

**Mean reversion**
Based on the idea that prices sometimes return toward a historical
average. Doesn't always work — prices can keep moving away from the mean
instead of reverting.

**Breakout trading**
Attempts to capture a move when price breaks above resistance or below
support.

**Trend following**
Attempts to stay aligned with an established market direction.

**Pullback**
A temporary move against an existing trend — e.g. $50 → $55 → brief dip to
$53 → resumes rising.

**Reversal**
A change in the direction of a price trend.

**Pair trading**
Trading two related securities against each other — e.g. buy one, short
the other, when their relative prices diverge from an established
relationship.

**Arbitrage**
Exploiting price differences between related assets or markets. Real
opportunities can vanish quickly and often require sophisticated
execution.

**Market making**
Continuously quoting buy and sell prices to provide liquidity, attempting
to earn the spread while managing inventory and adverse price moves.

**Hedging**
Taking an offsetting position to reduce exposure to a particular risk —
can reduce one risk while introducing others.

**Algorithmic trading**
Using computer programs to analyze markets and execute trades under
predefined rules. C++Trader is an algorithmic trading application.

---

## 6. Technical analysis and indicators

**Candlestick**
Represents price activity over a period: open, high, low, close. Green
generally means close > open; red generally means the opposite.

**Support**
A price area where buying interest has previously appeared — may act as a
temporary floor, not guaranteed to hold.

**Resistance**
A price area where selling interest has previously appeared — may
temporarily cap upward price movement.

**Moving average**
An average price over a selected number of periods — helps identify trends
and smooth short-term noise.

**SMA — Simple Moving Average**
Arithmetic average of prices over a period (e.g. the last 10 closes).

**EMA — Exponential Moving Average**
Weights recent prices more heavily; reacts faster than a comparable SMA.

**VWAP — Volume Weighted Average Price**
Average trading price weighted by volume — commonly used by institutional
and algorithmic strategies to judge whether a trade is above or below the
session's volume-weighted average.

**RSI — Relative Strength Index**
A momentum indicator from 0–100. Conventionally: above 70 often
"overbought," below 30 often "oversold" — reference levels, not automatic
buy/sell signals.

**MACD — Moving Average Convergence Divergence**
Measures the relationship between two moving averages — used to spot
momentum shifts, trend direction, and potential crossovers.

**Bollinger Bands**
Built around a moving average using standard deviation — visualizes price
relative to recent volatility.

**ATR — Average True Range**
Measures recent price-range volatility. Doesn't predict direction; useful
for stop-distance sizing, volatility filtering, position sizing, and
adaptive thresholds.

**Momentum**
Measures the strength or speed of a price movement.

**Overbought**
An indicator condition suggesting unusually strong upward momentum — not a
guarantee of an imminent drop.

**Oversold**
An indicator condition suggesting unusually strong downward momentum — not
a guarantee of an imminent rise.

**Golden cross**
A shorter-term moving average crosses above a longer-term one —
conventionally bullish.

**Death cross**
A shorter-term moving average crosses below a longer-term one —
conventionally bearish.

**Gap**
A stock opens significantly above or below its previous trading range,
often after earnings or major news.

**False breakout**
Price briefly clears resistance or breaks support, then reverses.
Automated strategies need to account for these.

---

## 7. Options terminology

Options involve contracts, expiration dates, strike prices, and additional
risk beyond ordinary stock trading.

**Option**
A contract giving the holder the right, but not the obligation, to buy or
sell an underlying asset under specified terms.

**Call option**
The right to buy the underlying at a strike price — call buyers generally
benefit as the underlying rises, all else equal.

**Put option**
The right to sell the underlying at a strike price — put buyers generally
benefit as the underlying falls, all else equal.

**Strike price**
The price at which an option can be exercised.

**Expiration date**
The date the contract expires.

**Premium**
The price paid to purchase an option; the seller receives it.

**In the money**
Exercising would have positive intrinsic value — call: underlying above
strike; put: underlying below strike.

**At the money**
Strike price ≈ the underlying's current price.

**Out of the money**
Exercising would have no positive intrinsic value — call: underlying below
strike; put: underlying above strike.

**Implied volatility**
The volatility level implied by an option's market price via a pricing
model — can significantly affect premiums.

**Delta**
Estimated option-price change per one-unit change in the underlying, all
else equal.

**Gamma**
How quickly delta changes as the underlying price changes.

**Theta**
Estimated option-value change as time passes, all else equal.

**Vega**
Estimated option-price sensitivity to changes in implied volatility.

**Covered call**
Own shares + sell a call against them.

**Cash-secured put**
Sell a put while reserving enough cash to buy the underlying if assigned.

**Butterfly spread**
Combines options at three strike prices — e.g. a long call butterfly: buy
one call at a lower strike, sell two calls at a middle strike, buy one
call at a higher strike (equally spaced, same expiration). Aims to profit
when the underlying finishes near the middle strike; has defined max
profit/loss as a standard long butterfly, before fees.

> **Important distinction:** a stock split changes share count; a
> butterfly is an options strategy. They are unrelated concepts.

---

## 8. Portfolio performance and financial measurements

These determine whether C++Trader is actually performing well.

| Term | Meaning |
|---|---|
| **Account equity** | Current account value: cash + marked value of positions. |
| **Cash balance** | Cash recorded in the brokerage account. |
| **Buying power** | Amount available for purchases under the broker's rules. |
| **Portfolio** | All investments and positions held in an account. |
| **Benchmark** | A reference index used to compare performance. |
| **Return** | Gain or loss over a period. |
| **Realized P/L** | Profit or loss from closed positions. |
| **Unrealized P/L** | Estimated profit or loss from open positions. |
| **Net P/L** | Profit or loss after costs and fees. |
| **Win rate** | % of completed trades that were profitable. |
| **Average win** | Average profit per winning trade. |
| **Average loss** | Average loss per losing trade. |
| **Profit factor** | Gross profits ÷ gross losses. |
| **Expectancy** | Average expected result per trade, from win probability and average win/loss. |
| **Drawdown** | A decline from a previous account-value peak. |
| **Maximum drawdown** | The largest peak-to-trough decline over a measured period. |
| **Sharpe ratio** | Excess returns relative to return variability. |
| **Sortino ratio** | Return relative to downside variability only. |
| **Turnover** | Trading activity relative to portfolio size. |
| **Transaction costs** | Commissions, fees, spreads, slippage, and other trading expenses. |

**Key formulas**

```
Win Rate   = (Winning Trades / Total Trades) × 100
Profit Factor = Gross Profits / Gross Losses
Expectancy = (P_win × AvgWin) − (P_loss × AvgLoss)
```

Where `P_win`/`P_loss` are the probabilities of a winning/losing trade and
`AvgWin`/`AvgLoss` are the average winning/losing trade sizes.

A strategy can win 80% of its trades and still lose money if the average
loss dwarfs the average win — which is why C++Trader should evaluate net
profitability, not just win count.

---

## 9. Algorithmic trading terminology

**Algorithm**
A set of programmed instructions solving a problem or task — e.g.
deciding when to enter or exit a position.

**Trading strategy**
A rule set covering: what to monitor, when to buy, when to sell, how much
to trade, and when to stop trading.

**Trading signal**
An indication a potential opportunity has appeared — e.g. an EMA crossover,
RSI crossing a threshold, a volume spike, or a resistance breakout.

**Signal confidence**
A numerical score for how strongly a model/strategy supports a signal. A
90% confidence score is not automatically a 90% probability of profit — it
needs statistical calibration.

**Backtesting**
Evaluating a strategy against historical data, without placing real
trades.

**Paper trading**
Simulated trading with no real money — useful for testing strategy
behavior, order logic, portfolio management, risk controls, and broker
connectivity.

**Live trading**
Submitting orders to a real brokerage account — real money at risk, and
execution can differ substantially from simulation.

**Latency**
Time delay between events — market data arriving, your strategy
processing a quote, your order reaching the broker, the broker's
acknowledgement.

**Throughput**
How much work a system can process over a period — e.g. thousands of
market-data updates per second.

**WebSocket**
A persistent connection letting a server push data to your app
continuously — commonly used for streaming market data.

**Polling**
Repeatedly requesting updates from a server — e.g. the latest quote every
few seconds.

**Rate limit**
Restricts how often an app can request data from a provider. C++Trader
must respect Alpaca's API limits.

**Reconnection**
Logic that restores a connection after an interruption, restoring
subscriptions and reconciling orders/account state.

**Heartbeat**
A periodic message confirming a connection is still alive.

**Idempotency**
Repeating an operation shouldn't create duplicate effects — critical for
order submission. If a request times out, check whether the original order
was accepted before retrying.

**Reconciliation**
Comparing the app's local records against the real brokerage account:
open orders, fills, positions, cash, buying power, equity.

**Kill switch**
A control that stops trading — ideally: blocks new orders, cancels
eligible open orders, preserves records, allows reconciliation, and
requires an intentional restart.

**Overfitting**
A strategy tuned so closely to historical data that it performs poorly on
new data.

**Out-of-sample testing**
Evaluating a strategy on data not used during its development.

**Walk-forward testing**
Repeatedly training/tuning on an earlier period, testing on a later one —
checks whether a strategy adapts to changing conditions.

**Look-ahead bias**
A backtest accidentally uses information unavailable at the simulated
decision time.

**Survivorship bias**
A historical test only includes securities that survived/remain listed,
excluding failures and delistings.

---

## 10. Terms specific to automated micro-trading

| Term | Meaning and importance |
|---|---|
| **Micro-profit** | A small gross profit from an individual trade. |
| **Spread capture** | Attempting to earn some or all of the bid-ask spread. |
| **Market impact** | The effect your own order has on the market price. |
| **Adverse selection** | The risk of being filled right before the market moves against you. |
| **Quote imbalance** | A difference between displayed buying and selling interest. |
| **Order flow** | The stream of buy/sell orders and executions. |
| **Trade frequency** | How many trades a strategy generates over a period. |
| **Holding time** | How long a position stays open. |
| **Entry threshold** | The minimum signal strength required to enter a trade. |
| **Exit threshold** | The condition that closes a position. |
| **Cooldown** | A waiting period before a strategy can trade again. |
| **Maximum exposure** | The max permitted amount invested/at risk. |
| **Position limit** | The max shares or dollar value in a position. |
| **Daily loss limit** | A threshold that disables trading after a daily loss. |
| **Stale quote protection** | Prevents decisions based on old market data. |
| **Duplicate order protection** | Prevents one signal from unintentionally creating multiple orders. |

---

## 11. How these terms fit into C++Trader

### Architecture mapping

**Market Data Engine**
Bid, ask, spread, volume, OHLC, VWAP, timestamps, Level 1/2 data,
WebSocket.

**Strategy Engine**
Momentum, scalping, breakout, mean reversion, RSI, EMA, MACD.

**Risk Manager**
Position sizing, exposure, stop-loss, drawdown, daily loss limit.

**Execution Engine**
Market/limit orders, order routing, fills, partial fills, slippage, order
state, cancellation.

**Alpaca Brokerage Integration**
Authentication, account data, paper trading, live orders, positions,
balances, reconciliation.

**Performance and Historical Database**
Trade history, P/L, win rate, profit factor, drawdown, Sharpe ratio,
backtesting results.

### Illustrative C++ data structures

These are starting shapes to reason about the domain, not complete
production implementations.

```cpp
struct MarketQuote {
    std::string symbol;

    double bid_price = 0.0;
    double ask_price = 0.0;

    double bid_size = 0.0;
    double ask_size = 0.0;

    double last_price = 0.0;
    double last_size = 0.0;

    double midpoint = 0.0;
    double spread = 0.0;

    std::chrono::system_clock::time_point provider_timestamp;
    std::chrono::system_clock::time_point received_timestamp;

    bool is_stale = true;
};

struct TradingSignal {
    std::string symbol;
    std::string strategy_name;

    enum class Direction { Buy, Sell, Hold };
    Direction direction = Direction::Hold;

    double confidence = 0.0;
    double reference_price = 0.0;

    std::string reason;
};

struct RiskLimits {
    double max_position_value = 100.0;
    double max_daily_loss = 10.0;

    int max_open_positions = 3;

    bool allow_short_selling = false;
    bool trading_enabled = false;
};
```

---

## 12. The most important concepts to learn first

If you're developing C++Trader as a real automated trading application,
prioritize in this order:

1. **Bid, ask, and spread** — understand the real cost of entering and
   exiting trades.
2. **Volume and liquidity** — understand whether a stock can realistically
   support your trade size.
3. **Market orders and limit orders** — understand how orders execute and
   why execution prices vary.
4. **Slippage and partial fills** — understand why simulated profits may
   not survive real execution.
5. **VWAP, EMA, RSI, and momentum** — understand common indicators and how
   they generate signals.
6. **Position sizing and risk management** — understand how much capital a
   trade can expose.
7. **Backtesting and out-of-sample testing** — determine whether a
   strategy has evidence of working beyond its development data.
8. **Order reconciliation and kill switches** — keep the software safe
   when the network, broker, or application fails.

> **One final point about micro-trading:** a strategy that makes $0.10/share
> on paper does not necessarily make $0.10/share in practice. The bid-ask
> spread, execution price, slippage, partial fills, fees, and market
> movement all eat into the result. C++Trader should calculate its
> expected *net* profit before ever approving a trade.
