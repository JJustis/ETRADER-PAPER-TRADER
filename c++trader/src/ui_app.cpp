#include "ui_app.h"
#include "imgui.h"
#include <algorithm>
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

UiApp::UiApp(Broker& broker, MarketData& market, AutoTraderBot& bot)
    : broker_(broker), market_(market), bot_(bot) {
    bot_.open_symbol_cb = [this](const std::string& sym, bool select) {
        postToMainThread([this, sym, select]() { openSymbol(sym, select); });
    };
    bot_.open_symbols_cb = [this]() { return openSymbols(); };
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
    symbols_[symbol] = s;
    if (select) selected_symbol_ = symbol;
    requestQuote(symbol, true);
}

void UiApp::requestQuote(const std::string& symbol, bool full) {
    std::thread([this, symbol, full]() {
        try {
            Quote q = market_.quote(symbol, "1d", full ? "1m" : "5m", full);
            postToMainThread([this, symbol, q]() {
                auto it = symbols_.find(symbol);
                if (it == symbols_.end()) return;
                SymbolState& s = it->second;
                s.last_price = q.price;
                s.has_quote = true;
                last_prices_[symbol] = q.price;
                s.ticker.setAnchor(q.price, q.change);
                if (q.has_history) {
                    s.prices.assign(q.history.begin(), q.history.end());
                }
            });
        } catch (...) {
            // Silent on failure, same tolerance as the Python app's
            // fallback-to-Stooq/soft-fail behavior for quote polls.
        }
    }).detach();
}

void UiApp::tick(double dt) {
    drainMainThreadQueue();

    live_tick_accum_ += dt;
    if (live_tick_accum_ >= 0.3) {
        live_tick_accum_ = 0;
        for (auto& [sym, s] : symbols_) {
            if (!s.has_quote) continue;
            double px = s.ticker.tick();
            last_prices_[sym] = px;
            s.prices.push_back(px);
            while (s.prices.size() > 600) s.prices.pop_front();
            broker_.process(sym, px);
        }
    }

    quote_poll_accum_ += dt;
    if (quote_poll_accum_ >= 15.0) {
        quote_poll_accum_ = 0;
        for (auto& [sym, s] : symbols_) requestQuote(sym, false);
    }

    bot_tick_accum_ += dt;
    if (bot_tick_accum_ >= 0.5) {
        bot_tick_accum_ = 0;
        bot_.maybeDiscover();
        for (auto& [sym, s] : symbols_) {
            auto it = last_prices_.find(sym);
            if (it == last_prices_.end()) continue;
            bot_.evaluate(sym, it->second);
        }
        for (auto& [sym, pos] : broker_.acct().positions) {
            auto it = last_prices_.find(sym);
            if (it != last_prices_.end()) broker_.process(sym, it->second);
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

    ImGui::TextColored(ImVec4(0.31f, 0.55f, 1.0f, 1.0f), "C++ TRADER");
    ImGui::SameLine();
    ImGui::TextDisabled("  REAL-TIME SANDBOX  ·  PAPER");
    ImGui::Separator();

    ImGui::SetNextItemWidth(140);
    ImGui::InputTextWithHint("##lookup", "Symbol e.g. AAPL", lookup_buf_,
                             sizeof(lookup_buf_));
    ImGui::SameLine();
    if (ImGui::Button("Open") && lookup_buf_[0] != '\0') {
        openSymbol(lookup_buf_, true);
        lookup_buf_[0] = '\0';
    }
    ImGui::Separator();

    if (ImGui::BeginTabBar("##tabs", ImGuiTabBarFlags_Reorderable)) {
        if (ImGui::BeginTabItem("Dashboard")) {
            drawDashboard();
            ImGui::EndTabItem();
        }
        for (auto& [sym, s] : symbols_) {
            bool open = true;
            if (ImGui::BeginTabItem(sym.c_str(), &open)) {
                drawSymbolTab(s);
                ImGui::EndTabItem();
            }
            if (!open) {
                // defer actual erase to avoid invalidating map iterator mid-loop
                postToMainThread([this, sym]() { symbols_.erase(sym); });
            }
        }
        ImGui::EndTabBar();
    }

    ImGui::End();
}

void UiApp::drawBotPanel() {
    ImGui::BeginChild("bot_panel", ImVec2(0, 260), true);
    ImGui::TextColored(ImVec4(0.31f,0.55f,1.0f,1), "Auto-Trader Bot");

    ImGui::TextColored(bot_.enabled ? ImVec4(0.15f,0.76f,0.5f,1) : ImVec4(0.55f,0.57f,0.65f,1),
                       bot_.enabled ? "\xE2\x97\x8F RUNNING" : "\xE2\x97\x8F OFF");
    ImGui::SameLine();
    if (ImGui::Button(bot_.enabled ? "STOP BOT" : "START BOT")) {
        bot_.enabled = !bot_.enabled;
    }
    ImGui::SameLine(0, 20);
    ImGui::SetNextItemWidth(90);
    ImGui::InputDouble("Trade size $", &bot_.trade_dollars, 0, 0, "%.0f");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70);
    ImGui::InputDouble("TP %", &bot_.take_profit_pct, 0, 0, "%.1f");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70);
    ImGui::InputDouble("Profit lock $", &bot_.profit_lock_dollars, 0, 0, "%.2f");
    ImGui::SameLine();
    int maxpos = bot_.max_positions;
    ImGui::SetNextItemWidth(60);
    if (ImGui::InputInt("Max pos", &maxpos)) bot_.max_positions = std::max(1, maxpos);

    float aggr = static_cast<float>(bot_.aggressiveness);
    ImGui::SetNextItemWidth(160);
    if (ImGui::SliderFloat("Aggressiveness", &aggr, 0.0f, 1.0f)) {
        bot_.aggressiveness = aggr;
    }
    ImGui::SameLine();
    bool discover = bot_.auto_discover;
    if (ImGui::Checkbox("Auto-discover", &discover)) bot_.auto_discover = discover;

    ImGui::TextWrapped(
        "Strategy: pure swing-range (last %.0fmin) trading \xE2\x80\x94 rests a BUY "
        "below the 5-min average (skipped if unreachable vs. the last 120s, or "
        "if price is already climbing fast), and once filled, rests a SELL near "
        "the recent swing high. Never exits at a loss until %.0fs old, then "
        "force-exits. Profit-locks at $%.2f. Gated by a 20-week trend check and "
        "Yahoo headline sentiment. GA: %s",
        bot_.swing_window_sec / 60.0, bot_.min_loss_exit_age_sec,
        bot_.profit_lock_dollars, bot_.tuner.summary().c_str());

    ImGui::Separator();
    ImGui::BeginChild("bot_log", ImVec2(0, 0), false);
    for (auto& line : bot_.log) ImGui::TextUnformatted(line.c_str());
    ImGui::EndChild();
    ImGui::EndChild();
}

void UiApp::drawDashboard() {
    drawBotPanel();

    Account& a = broker_.acct();
    double mv = broker_.marketValue(last_prices_);
    double unreal = broker_.totalUnrealized(last_prices_);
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

    ImGui::Text("Open Orders");
    if (ImGui::BeginTable("orders", 7, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Symbol"); ImGui::TableSetupColumn("Side");
        ImGui::TableSetupColumn("Shares"); ImGui::TableSetupColumn("Cap");
        ImGui::TableSetupColumn("Live"); ImGui::TableSetupColumn("Status");
        ImGui::TableSetupColumn("Note");
        ImGui::TableHeadersRow();
        for (auto& o : a.orders) {
            if (o.status != "OPEN" && o.status != "PENDING_PARENT") continue;
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(o.symbol.c_str());
            ImGui::TableNextColumn(); ImGui::TextUnformatted(o.side.c_str());
            ImGui::TableNextColumn(); ImGui::Text("%d", o.shares);
            ImGui::TableNextColumn(); ImGui::Text("%.2f", o.limit_price);
            ImGui::TableNextColumn();
            auto it = last_prices_.find(o.symbol);
            ImGui::Text("%.2f", it != last_prices_.end() ? it->second : 0.0);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(o.status.c_str());
            ImGui::TableNextColumn(); ImGui::TextUnformatted(o.note.c_str());
        }
        ImGui::EndTable();
    }

    ImGui::Text("Positions");
    if (ImGui::BeginTable("positions", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Symbol"); ImGui::TableSetupColumn("Shares");
        ImGui::TableSetupColumn("Avg"); ImGui::TableSetupColumn("Last");
        ImGui::TableSetupColumn("Unrealized");
        ImGui::TableHeadersRow();
        for (auto& [sym, pos] : a.positions) {
            if (pos.shares <= 0) continue;
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(sym.c_str());
            ImGui::TableNextColumn(); ImGui::Text("%d", pos.shares);
            ImGui::TableNextColumn(); ImGui::Text("%.2f", pos.avg_price);
            auto it = last_prices_.find(sym);
            double last = it != last_prices_.end() ? it->second : 0.0;
            ImGui::TableNextColumn(); ImGui::Text("%.2f", last);
            ImGui::TableNextColumn();
            double u = (last - pos.avg_price) * pos.shares;
            ImGui::TextColored(u >= 0 ? ImVec4(0.15f,0.76f,0.5f,1) : ImVec4(1,0.36f,0.42f,1),
                               "%+.2f", u);
        }
        ImGui::EndTable();
    }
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

    for (auto& o : broker_.acct().orders) {
        if (o.symbol != s.symbol) continue;
        if (o.status != "OPEN" && o.status != "PENDING_PARENT") continue;
        float y = origin.y + size.y - (float)((o.limit_price - lo) / (hi - lo)) * size.y;
        ImU32 col = o.side == "BUY" ? IM_COL32(38, 194, 129, 180) : IM_COL32(255, 92, 108, 180);
        dl->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + size.x, y), col, 1.0f);
    }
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
    ImGui::TextColored(ImVec4(0.15f,0.76f,0.5f,1), "$%.2f", s.ticker.price);
    ImGui::SameLine();
    double chg = s.ticker.changeVal(), pct = s.ticker.pct();
    ImGui::TextColored(chg >= 0 ? ImVec4(0.15f,0.76f,0.5f,1) : ImVec4(1,0.36f,0.42f,1),
                       "%+.2f (%+.2f%%)", chg, pct);

    drawPriceChart(s, 300);

    static char shareBuf[16] = "10";
    static char priceBuf[16] = "";
    ImGui::SetNextItemWidth(80);
    ImGui::InputText("Shares", shareBuf, sizeof(shareBuf));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    ImGui::InputTextWithHint("Limit $", "price", priceBuf, sizeof(priceBuf));
    ImGui::SameLine();
    if (ImGui::Button("BUY LIMIT")) {
        try {
            int shares = std::atoi(shareBuf);
            double price = std::atof(priceBuf);
            if (shares > 0 && price > 0) broker_.submitLimit(s.symbol, "BUY", shares, price);
        } catch (...) {}
    }
    ImGui::SameLine();
    if (ImGui::Button("SELL LIMIT")) {
        try {
            int shares = std::atoi(shareBuf);
            double price = std::atof(priceBuf);
            if (shares > 0 && price > 0) broker_.submitLimit(s.symbol, "SELL", shares, price);
        } catch (...) {}
    }

    if (ImGui::CollapsingHeader("Price History")) {
        if (ImGui::BeginTabBar("history_tabs")) {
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
