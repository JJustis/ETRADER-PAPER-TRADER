#pragma once
#include <string>
#include <vector>
#include <map>
#include <cstdint>

// Mirrors the Python Order/Position/Account dataclasses in
// paperyahootraderfinal.py so engine behavior stays faithful to the
// original app during the C++ port.

struct Order {
    std::string id;
    std::string symbol;
    std::string side;          // "BUY" | "SELL"
    int shares = 0;
    double limit_price = 0.0;
    std::string created;       // HH:MM:SS display string
    double created_ts = 0.0;
    std::string status = "OPEN"; // OPEN | FILLED | CANCELLED | REJECTED | PENDING_PARENT
    double filled_price = 0.0;
    std::string filled_at;
    double filled_ts = 0.0; // unix seconds, for chart marker placement
    double pnl = 0.0;
    std::string account = "default";
    std::string parent_id;
    std::string child_id;
    std::string note;
};

struct Position {
    int shares = 0;
    double avg_price = 0.0;
};

struct Alert {
    std::string id;
    std::string symbol;
    std::string op;      // ">" | "<"
    double price = 0.0;
    bool fired = false;
    std::string created;
    std::string note;
};

struct Account {
    std::string name;
    double cash = 0.0;
    double starting_cash = 0.0;
    std::map<std::string, Position> positions;
    std::vector<Order> orders;
    std::vector<Alert> alerts;
    double realized_pnl = 0.0;
    double total_bought = 0.0;
    double total_sold = 0.0;
    int total_fills = 0;
};

struct Bar {
    int64_t t = 0;
    double o = 0, h = 0, l = 0, c = 0, v = 0;
};

// Where a Quote's data actually came from — the UI must show this,
// and the bot must never trade on anything but Live (Phase 3
// requirement: "never interpret a missing or stale quote as a valid
// trading opportunity").
enum class DataSource {
    Live,        // just fetched from a real quote endpoint
    Delayed,     // real data, but the provider/feed is known-delayed
    Historical,  // a historical bar, not a current quote
    Simulated,   // locally-generated (e.g. LiveTicker's random walk)
};

inline const char* toString(DataSource s) {
    switch (s) {
        case DataSource::Live:       return "LIVE";
        case DataSource::Delayed:    return "DELAYED";
        case DataSource::Historical: return "HISTORICAL";
        case DataSource::Simulated:  return "SIMULATED";
    }
    return "UNKNOWN";
}

struct Quote {
    std::string symbol;
    double price = 0.0;
    double change = 0.0;
    double pct = 0.0;
    std::vector<double> history; // recent closes
    std::vector<Bar> bars;
    bool has_history = false;

    // Added in Phase 3 (market-data upgrade). bid/ask/sizes are not
    // available from Yahoo's public chart endpoint (that needs a
    // licensed Level 1 feed) — has_bid_ask stays false and
    // bid/ask/bid_size/ask_size stay at 0 until a provider that
    // actually has them is wired in. volume/previous_close/timestamp
    // ARE real, from the same endpoint's meta block.
    double bid = 0.0, ask = 0.0;
    int64_t bid_size = 0, ask_size = 0;
    bool has_bid_ask = false;
    // True when bid/ask above look broken (missing, or an absurdly
    // wide spread) -- Alpaca's free IEX feed sometimes returns ask=0 or
    // a nonsensically wide spread for a thin/choppy symbol (confirmed
    // live: RBLX ask=0, PANW/AZO spreads of $50-$400 on stocks that
    // normally trade pennies wide). bid/ask still hold the raw
    // (possibly-broken) values from the provider; callers with their
    // own price history (UiApp) substitute a 5-min low/high instead of
    // trusting these when this flag is set, and label it "(est.)".
    bool bid_ask_estimated = false;
    double volume = 0.0;
    double previous_close = 0.0;
    int64_t market_timestamp = 0; // unix seconds, provider's regularMarketTime
    double fetched_at = 0.0;      // unix seconds (our clock), when we received this
    DataSource source = DataSource::Live;
};

struct NewsItem {
    std::string title;
    std::string link;
    std::string published;
    std::string source;
};
