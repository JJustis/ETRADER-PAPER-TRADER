#include "MarketData.h"
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <sstream>
#include <algorithm>
#include <cctype>
#include <chrono>

using json = nlohmann::json;

namespace {

std::string urlEncode(CURL* curl, const std::string& s) {
    char* out = curl_easy_escape(curl, s.c_str(), (int)s.size());
    std::string result(out);
    curl_free(out);
    return result;
}

std::string toUpper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return std::toupper(c); });
    return s;
}

size_t writeCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    static_cast<std::string*>(userp)->append(static_cast<char*>(contents), total);
    return total;
}

// Very small, forgiving RSS <item> scanner — avoids pulling in a full
// XML library for what is just title/link/pubDate/source extraction.
std::string between(const std::string& s, const std::string& open,
                    const std::string& close, size_t from, size_t& endPos) {
    size_t a = s.find(open, from);
    if (a == std::string::npos) { endPos = std::string::npos; return ""; }
    a += open.size();
    size_t b = s.find(close, a);
    if (b == std::string::npos) { endPos = std::string::npos; return ""; }
    endPos = b + close.size();
    return s.substr(a, b - a);
}

std::string stripCdata(std::string s) {
    const std::string open = "<![CDATA[";
    const std::string close = "]]>";
    size_t a = s.find(open);
    if (a != std::string::npos) {
        size_t b = s.find(close, a);
        if (b != std::string::npos) {
            return s.substr(a + open.size(), b - (a + open.size()));
        }
    }
    return s;
}

} // namespace

MarketData::MarketData() {
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

MarketData::~MarketData() {
    curl_global_cleanup();
}

std::string MarketData::httpGet(const std::string& url) {
    CURL* curl = curl_easy_init();
    if (!curl) throw MarketDataError("curl_easy_init failed");

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
        "(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36");

    CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK) {
        std::string err = std::string("curl error: ") + curl_easy_strerror(res);
        curl_easy_cleanup(curl);
        throw MarketDataError(err);
    }
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);

    if (httpCode == 429) {
        throw MarketDataError("Yahoo rate-limited (HTTP 429)");
    }
    if (httpCode >= 400) {
        throw MarketDataError("HTTP " + std::to_string(httpCode));
    }
    return response;
}

Quote MarketData::quote(const std::string& symbolIn, const std::string& range,
                        const std::string& interval, bool full) {
    std::string symbol = toUpper(symbolIn);
    std::string url = "https://query1.finance.yahoo.com/v8/finance/chart/" +
                      symbol + "?range=" + range + "&interval=" + interval +
                      "&includePrePost=true";
    std::string body = httpGet(url);
    json payload = json::parse(body);

    auto resultArr = payload["chart"]["result"];
    if (!resultArr.is_array() || resultArr.empty()) {
        throw MarketDataError("No data for '" + symbol + "'.");
    }
    auto data = resultArr[0];
    auto meta = data.value("meta", json::object());
    auto quoteObj = data["indicators"]["quote"][0];

    std::vector<double> closes;
    if (quoteObj.contains("close")) {
        for (auto& v : quoteObj["close"]) {
            if (!v.is_null()) closes.push_back(v.get<double>());
        }
    }
    if (closes.empty()) {
        throw MarketDataError("No price data for '" + symbol + "'.");
    }

    Quote q;
    q.symbol = meta.value("symbol", symbol);
    q.price = meta.contains("regularMarketPrice") &&
              !meta["regularMarketPrice"].is_null()
            ? meta["regularMarketPrice"].get<double>()
            : closes.back();

    double previous = meta.contains("previousClose") &&
                      !meta["previousClose"].is_null()
                    ? meta["previousClose"].get<double>() : 0.0;
    if (previous != 0.0) {
        q.change = q.price - previous;
        q.pct = q.change / previous * 100.0;
    }
    q.previous_close = previous;

    if (meta.contains("regularMarketVolume") &&
        !meta["regularMarketVolume"].is_null()) {
        q.volume = meta["regularMarketVolume"].get<double>();
    }
    if (meta.contains("regularMarketTime") &&
        !meta["regularMarketTime"].is_null()) {
        q.market_timestamp = meta["regularMarketTime"].get<int64_t>();
    }
    q.fetched_at = std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    q.source = DataSource::Live; // real fetch from Yahoo, just now

    if (!full) {
        q.has_history = false;
        return q;
    }

    std::vector<double> opens, highs, lows, volumes;
    auto grab = [&](const char* key, std::vector<double>& out) {
        if (quoteObj.contains(key)) {
            for (auto& v : quoteObj[key]) {
                out.push_back(v.is_null() ? 0.0 : v.get<double>());
            }
        }
    };
    grab("open", opens);
    grab("high", highs);
    grab("low", lows);
    grab("volume", volumes);

    std::vector<int64_t> stamps;
    if (data.contains("timestamp")) {
        for (auto& v : data["timestamp"]) stamps.push_back(v.get<int64_t>());
    }

    size_t n = std::min(closes.size(), stamps.size());
    for (size_t i = 0; i < n; ++i) {
        Bar b;
        b.t = stamps[i];
        b.o = i < opens.size() ? opens[i] : closes[i];
        b.h = i < highs.size() ? highs[i] : closes[i];
        b.l = i < lows.size() ? lows[i] : closes[i];
        b.c = closes[i];
        b.v = i < volumes.size() ? volumes[i] : 0.0;
        q.bars.push_back(b);
    }
    if (q.bars.size() > 500) {
        q.bars.erase(q.bars.begin(), q.bars.end() - 500);
    }

    size_t histStart = closes.size() > 120 ? closes.size() - 120 : 0;
    q.history.assign(closes.begin() + histStart, closes.end());
    q.has_history = true;
    return q;
}

std::vector<NewsItem> MarketData::news(const std::string& symbolIn, int max_items) {
    std::string symbol = toUpper(symbolIn);
    std::string url = "https://feeds.finance.yahoo.com/rss/2.0/headline?s=" +
                      symbol + "&region=US&lang=en-US";
    std::string body;
    try {
        body = httpGet(url);
    } catch (const std::exception& e) {
        throw MarketDataError(std::string("News feed error: ") + e.what());
    }

    std::vector<NewsItem> items;
    size_t pos = 0;
    while (items.size() < static_cast<size_t>(max_items)) {
        size_t itemStart = body.find("<item>", pos);
        if (itemStart == std::string::npos) break;
        size_t itemEnd = body.find("</item>", itemStart);
        if (itemEnd == std::string::npos) break;
        std::string chunk = body.substr(itemStart, itemEnd - itemStart);
        pos = itemEnd + 7;

        size_t endPos;
        std::string title = stripCdata(between(chunk, "<title>", "</title>", 0, endPos));
        std::string link = stripCdata(between(chunk, "<link>", "</link>", 0, endPos));
        std::string pub = stripCdata(between(chunk, "<pubDate>", "</pubDate>", 0, endPos));
        std::string source = stripCdata(between(chunk, "<source", "</source>", 0, endPos));
        // <source> tag has attributes before '>', trim up to first '>'
        size_t gt = source.find('>');
        if (gt != std::string::npos) source = source.substr(gt + 1);
        if (source.empty()) source = "Yahoo Finance";

        if (!title.empty()) {
            items.push_back({title, link, pub, source});
        }
    }
    return items;
}

std::vector<std::string> MarketData::trending(int max_symbols) {
    std::string url = "https://query1.finance.yahoo.com/v1/finance/trending/US";
    std::string body = httpGet(url);
    json payload = json::parse(body);

    auto resultArr = payload["finance"]["result"];
    std::vector<std::string> symbols;
    if (!resultArr.is_array() || resultArr.empty()) return symbols;

    for (auto& q : resultArr[0]["quotes"]) {
        std::string sym = q.value("symbol", "");
        if (!sym.empty() && sym.find('-') == std::string::npos &&
            sym.find('.') == std::string::npos) {
            symbols.push_back(toUpper(sym));
        }
        if (static_cast<int>(symbols.size()) >= max_symbols) break;
    }
    return symbols;
}

std::vector<double> MarketData::weekly_bars(const std::string& symbol, int weeks) {
    auto bars = history_bars(symbol, "2y", "1wk");
    std::vector<double> closes;
    for (auto& b : bars) closes.push_back(b.c);
    if (static_cast<int>(closes.size()) > weeks) {
        closes.erase(closes.begin(), closes.end() - weeks);
    }
    return closes;
}

std::vector<Bar> MarketData::history_bars(const std::string& symbol,
                                          const std::string& range,
                                          const std::string& interval) {
    std::string sym = toUpper(symbol);
    std::string url = "https://query1.finance.yahoo.com/v8/finance/chart/" +
                      sym + "?range=" + range + "&interval=" + interval;
    std::string body = httpGet(url);
    json payload = json::parse(body);

    auto resultArr = payload["chart"]["result"];
    if (!resultArr.is_array() || resultArr.empty()) {
        throw MarketDataError("No data for '" + sym + "'.");
    }
    auto data = resultArr[0];
    auto quoteObj = data["indicators"]["quote"][0];

    std::vector<int64_t> stamps;
    if (data.contains("timestamp")) {
        for (auto& v : data["timestamp"]) stamps.push_back(v.get<int64_t>());
    }
    std::vector<Bar> bars;
    if (!quoteObj.contains("close")) return bars;

    auto closesArr = quoteObj["close"];
    auto opensArr = quoteObj.value("open", json::array());
    auto highsArr = quoteObj.value("high", json::array());
    auto lowsArr = quoteObj.value("low", json::array());
    auto volsArr = quoteObj.value("volume", json::array());

    size_t n = std::min(stamps.size(), closesArr.size());
    for (size_t i = 0; i < n; ++i) {
        if (closesArr[i].is_null()) continue; // market holiday/gap -- skip, don't fabricate
        Bar b;
        b.t = stamps[i];
        b.c = closesArr[i].get<double>();
        b.o = (i < opensArr.size() && !opensArr[i].is_null())
            ? opensArr[i].get<double>() : b.c;
        b.h = (i < highsArr.size() && !highsArr[i].is_null())
            ? highsArr[i].get<double>() : b.c;
        b.l = (i < lowsArr.size() && !lowsArr[i].is_null())
            ? lowsArr[i].get<double>() : b.c;
        b.v = (i < volsArr.size() && !volsArr[i].is_null())
            ? volsArr[i].get<double>() : 0.0;
        bars.push_back(b);
    }
    return bars;
}
