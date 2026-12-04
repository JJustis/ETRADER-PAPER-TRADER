#pragma once
#include "../models.h"
#include "QuoteProvider.h"
#include <string>
#include <vector>

// Public, unauthenticated Yahoo Finance endpoints — same ones the
// Python app uses. No API keys. Implements QuoteProvider (quote() /
// history_bars()) and adds Yahoo-specific extras (news, trending,
// weekly_bars) that aren't part of the generic provider interface.
class MarketData : public QuoteProvider {
public:
    MarketData();
    ~MarketData();

    Quote quote(const std::string& symbol, const std::string& range = "1d",
                const std::string& interval = "1m", bool full = true) override;

    std::vector<Bar> history_bars(const std::string& symbol,
                                  const std::string& range,
                                  const std::string& interval) override;

    std::vector<NewsItem> news(const std::string& symbol, int max_items = 15);

    // Yahoo's public trending-tickers list (news/volume driven).
    std::vector<std::string> trending(int max_symbols = 20);

    // Weekly closes for the last `weeks` weeks, oldest first.
    std::vector<double> weekly_bars(const std::string& symbol, int weeks = 20);

private:
    // A libcurl "easy" handle is explicitly NOT safe to reuse across
    // concurrent threads. Every call site here can run on its own
    // std::thread (research, weekly-trend, discovery, history loads,
    // quote polls all fire in parallel), so httpGet creates and tears
    // down its own handle per call instead of sharing one.
    std::string httpGet(const std::string& url);
};
