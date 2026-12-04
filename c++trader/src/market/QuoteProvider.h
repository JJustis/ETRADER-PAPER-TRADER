#pragma once
#include "../models.h"
#include <string>
#include <vector>
#include <stdexcept>

// Phase 3 abstraction: "something that can fetch a live quote and
// historical candles for a symbol." MarketData (Yahoo's public
// endpoints) implements this today; a future provider (IEX, Polygon,
// a real broker feed) would be a sibling implementation.
//
// Deliberately narrow — only quote()/history_bars(), the two things
// every quote source has. news()/trending()/weekly_bars() stay on
// MarketData directly: they're Yahoo-specific extras (RSS headlines,
// Yahoo's trending-tickers list) that a generic quote provider
// wouldn't be expected to offer, so forcing them into this interface
// would make every future provider implement no-ops for features that
// don't apply to it.
class QuoteProvider {
public:
    virtual ~QuoteProvider() = default;

    // full=true -> bars + history (first load/replay)
    // full=false -> anchor refresh only, no history
    virtual Quote quote(const std::string& symbol, const std::string& range = "1d",
                        const std::string& interval = "1m", bool full = true) = 0;

    // range: "1y" or "max"; interval: "1d" or "1wk" (provider-specific
    // conventions carried over from Yahoo's chart endpoint for now)
    virtual std::vector<Bar> history_bars(const std::string& symbol,
                                          const std::string& range,
                                          const std::string& interval) = 0;
};

struct MarketDataError : public std::runtime_error {
    using std::runtime_error::runtime_error;
};
