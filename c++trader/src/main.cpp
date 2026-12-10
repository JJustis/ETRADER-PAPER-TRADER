#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include <GLFW/glfw3.h>
#include <chrono>
#include <cstdio>
#include <thread>

#include "brokers/PaperBroker.h"
#include "brokers/PaperTrader2Broker.h"
#include "brokers/PaperTrader3Broker.h"
#include "brokers/PaperTrader4Broker.h"
#include "market/MarketData.h"
#include "market/MarketCache.h"
#include "core/DecisionManager.h"
#include "autotrader_bot.h"
#include "ui/UiApp.h"
#include "ui/Theme.h"
#include "core/PersistenceStore.h"
#include "core/AlpacaCredentials.h"
#include "risk/AccountRiskManager.h"
#include "brokers/AlpacaBroker.h"
#include "brokers/AlpacaV2Broker.h"
#include "strategies/ClassicSwingBot.h"
#include "strategies/VolAdaptiveBot.h"
#include <memory>
#include <vector>

static void glfwErrorCallback(int error, const char* description) {
    std::fprintf(stderr, "GLFW error %d: %s\n", error, description);
}

static std::string hhmmssForLog() {
    auto t = std::time(nullptr);
    struct tm tmResult;
    localtime_r(&t, &tmResult);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", &tmResult);
    return buf;
}

int main() {
    glfwSetErrorCallback(glfwErrorCallback);
    if (!glfwInit()) return 1;

    const char* glsl_version = "#version 130";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);

    GLFWwindow* window = glfwCreateWindow(1400, 900,
        "C++ Trader - Real-Time Paper Sandbox", nullptr, nullptr);
    if (!window) { glfwTerminate(); return 1; }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui::StyleColorsDark();
    Theme::apply();

    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init(glsl_version);

    PaperBroker broker(10000.0);
    // Second local paper account that reproduces the Alpaca V2 engine's
    // order lifecycle (SUBMITTING placeholder -> poll-driven OPEN ->
    // fill) with no network calls. Selectable from the broker dropdown
    // so the two local fill models can be compared side by side.
    PaperTrader2Broker paperTrader2(10000.0);
    // Clone of paperTrader2, created as a starting point for a separate
    // new strategy -- same engine/lifecycle, kept fully independent so
    // experimenting here can never affect paperTrader2's own account.
    PaperTrader3Broker paperTrader3(10000.0);
    // Same strategy/engine as paperTrader3, mirrored onto LIVE Alpaca
    // (real money) instead of paper -- see its mirror_fill_ wiring below,
    // set only if live credentials are actually configured. $100 starting
    // cash, not the usual $10,000 default: this is real money and the
    // live account currently has no funded balance.
    PaperTrader4Broker paperTrader4(100.0);
    MarketData market;
    MarketCache marketCache(90.0); // 90s max anchor age before data is stale
    // Floor lowered from 50 to 25: with this strategy's realistic move
    // sizes (~0.1-0.4%), 25 is "acceptable" and the practical ceiling
    // most signals reach is ~35 (see StrategySignal::confidenceFromInputs'
    // distance multiplier) — confidence still computes on the
    // original 0-100 scale internally, this just changes where the
    // action threshold sits on that scale.
    DecisionManager decisions(25.0);
    AccountRiskManager risk;
    AutoTraderBot bot(broker, market, marketCache, decisions, risk);
    UiApp app(broker, market, bot, marketCache, decisions);
    app.registerBroker("Paper (local)", broker);
    app.registerBroker("PaperTrader2", paperTrader2);
    app.registerBroker("PaperTrader3", paperTrader3);
    app.registerBroker("PaperTrader4 (live mirror)", paperTrader4);
    // Lets a forced market sell on a remote broker get its fill
    // confirmed immediately instead of waiting up to 5s for the next
    // scheduled poll -- see AutoTraderBot::request_immediate_poll's
    // comment.
    bot.request_immediate_poll = [&app]() { app.pollRemoteBrokerNow(); };

    // Verbatim-ported classic strategy (see ClassicSwingBot.h), bound
    // to the same broker the current bot starts on -- UiApp::setBroker()
    // already forwards broker switches to AutoTraderBot; ClassicSwingBot
    // has no equivalent live-switch yet (it isn't the strategy most
    // broker-switch testing happens against), so it stays bound to
    // whichever broker was active at construction time.
    ClassicSwingBot classicBot(broker, market, marketCache);
    app.registerClassicBot(classicBot);

    VolAdaptiveBot volBot(broker, market, marketCache);
    app.registerVolAdaptiveBot(volBot);

    // Alpaca brokers are only registered as selectable if credentials
    // are actually configured (~/.cpptrader_alpaca.json) -- no
    // credentials means no point offering an option that would just
    // fail on first use. Both paper and live Alpaca brokers use the
    // SAME key/secret (Alpaca's own paper/live split is which account
    // the keys belong to, set when you create them on Alpaca's
    // dashboard -- unlike E*TRADE, there's no separate sandbox-vs-
    // production credential pair at the API level here).
    AlpacaCredentials alpacaCreds = AlpacaCredentials::load();
    std::unique_ptr<AlpacaBroker> alpacaPaper, alpacaLive;
    std::unique_ptr<AlpacaV2Broker> alpacaPaperV2;
    if (alpacaCreds.hasCredentials()) {
        AlpacaConfig paperCfg;
        paperCfg.api_key = alpacaCreds.api_key;
        paperCfg.api_secret = alpacaCreds.api_secret;
        paperCfg.paper = true;
        alpacaPaper = std::make_unique<AlpacaBroker>(paperCfg, 0.0);
        try {
            alpacaPaper->loadAccount();
            app.registerBroker("Alpaca Paper", *alpacaPaper, /*is_remote=*/true);
            // Full fill-history replay (for correct retroactive P&L on
            // restored trades) runs on its own background thread --
            // paginating through an account's entire history made the
            // whole app visibly hang for 10-20+ seconds on startup
            // when it ran synchronously inside loadAccount().
            std::thread([alpaca = alpacaPaper.get()]() {
                alpaca->loadHistoricalFillsInBackground();
            }).detach();
        } catch (const std::exception& e) {
            // Logged to the bot's own log (visible in the UI on
            // launch), not just stderr -- a GUI app launched without a
            // visible terminal (desktop icon, background launcher)
            // would otherwise silently lose Alpaca Paper from the
            // broker dropdown with zero indication why, which is
            // exactly what happened: Alpaca's account endpoint can
            // transiently fail (rate limiting, a network blip) and
            // the only trace was an fprintf nobody could see.
            std::string msg = std::string("Alpaca Paper failed to load: ") + e.what() +
                " \xE2\x80\x94 not available in the Broker dropdown this session. "
                "Restart the app to retry.";
            std::fprintf(stderr, "%s\n", msg.c_str());
            bot.log.push_front(hhmmssForLog() + "  " + msg);
        }

        // AlpacaV2Broker: same real paper-account credentials, but its
        // local bookkeeping is a direct clone of PaperBroker's proven
        // formulas (avg-cost positions, incremental realized_pnl)
        // instead of AlpacaBroker's re-derive-from-/account approach --
        // offered as a separate dropdown entry so the two engines can
        // be compared against the same real account without either
        // one's bugs (past or future) affecting the other.
        {
            AlpacaConfig paperV2Cfg;
            paperV2Cfg.api_key = alpacaCreds.api_key;
            paperV2Cfg.api_secret = alpacaCreds.api_secret;
            paperV2Cfg.paper = true;
            alpacaPaperV2 = std::make_unique<AlpacaV2Broker>(paperV2Cfg, 0.0);
            try {
                alpacaPaperV2->loadAccount();
                app.registerBroker("Alpaca Paper (v2 engine)", *alpacaPaperV2, /*is_remote=*/true);
                // V2's bookkeeping is the one built directly from
                // PaperBroker's proven formulas -- default to it over
                // the original AlpacaBroker when credentials are
                // configured, since that's the one actually meant to
                // "work like the paper trader."
                app.setBroker(*alpacaPaperV2);

                // PaperTrader3's own local matching/decision logic stays
                // completely untouched -- this only mirrors each real
                // fill it already decided onto Alpaca as a real market
                // order, fire-and-forget, so PaperTrader3's proven
                // strategy also executes for real without any change to
                // how or when it trades.
                paperTrader3.mirror_fill_ = [v2 = alpacaPaperV2.get()](
                        const std::string& symbol, const std::string& side, int shares) {
                    try {
                        v2->submitMarket(symbol, side, shares, "papertrader3 mirror");
                    } catch (...) {
                        // Mirror is best-effort -- PaperTrader3's own
                        // ledger must never be affected by a failed or
                        // rejected real-side order.
                    }
                };
            } catch (const std::exception& e) {
                std::string msg = std::string("Alpaca Paper (v2 engine) failed to load: ") + e.what() +
                    " \xE2\x80\x94 not available in the Broker dropdown this session. "
                    "Restart the app to retry.";
                std::fprintf(stderr, "%s\n", msg.c_str());
                bot.log.push_front(hhmmssForLog() + "  " + msg);
            }
        }

        // Live requires its OWN key pair -- Alpaca issues genuinely
        // separate credentials per account; a paper key always 401s
        // against the live endpoint and vice versa, they are not
        // interchangeable. Only even attempt (let alone register) the
        // live broker if live_api_key/live_api_secret are actually
        // present in the credentials file, instead of silently reusing
        // the paper pair and producing a guaranteed, confusing 401.
        if (alpacaCreds.hasLiveCredentials()) {
            AlpacaConfig liveCfg;
            liveCfg.api_key = alpacaCreds.live_api_key;
            liveCfg.api_secret = alpacaCreds.live_api_secret;
            liveCfg.paper = false;
            alpacaLive = std::make_unique<AlpacaBroker>(liveCfg, 0.0);
            try {
                alpacaLive->loadAccount();
                app.registerBroker("Alpaca LIVE (real money)", *alpacaLive, /*is_remote=*/true);

                // PaperTrader4 is PaperTrader3's exact strategy/engine --
                // its own local decision logic/ledger is untouched; this
                // only mirrors each real fill it decides onto LIVE
                // Alpaca as a real market order, fire-and-forget, same
                // pattern as paperTrader3's paper mirror above.
                paperTrader4.mirror_fill_ = [live = alpacaLive.get()](
                        const std::string& symbol, const std::string& side, int shares) {
                    try {
                        live->submitMarket(symbol, side, shares, "papertrader4 live mirror");
                    } catch (...) {
                        // Best-effort -- PaperTrader4's own local ledger
                        // must never be affected by a failed/rejected
                        // real-side order.
                    }
                };

                // Independent of which broker is active in the dropdown
                // -- shows live Alpaca's real price on every open symbol
                // tab via the "Alpaca Live" readout, regardless of
                // selection.
                app.setLiveAlpacaQuoteFetcher([live = alpacaLive.get()](const std::string& symbol) -> double {
                    try {
                        return live->fetchQuote(symbol);
                    } catch (...) {
                        return 0.0;
                    }
                });
            } catch (const std::exception& e) {
                // A live-account load failure here is a real problem
                // (unlike the old shared-key version, these are
                // supposed to be valid live credentials) -- logged to
                // the UI, not just stderr, same as the paper failure
                // above.
                std::string msg = std::string("Alpaca LIVE failed to load: ") + e.what() +
                    " \xE2\x80\x94 not available in the Broker dropdown this session.";
                std::fprintf(stderr, "%s\n", msg.c_str());
                bot.log.push_front(hhmmssForLog() + "  " + msg);
            }
        }
    }

    PersistenceStore store;
    bool restored = false;
    std::vector<std::string> savedOpenSymbols;
    std::deque<EquitySamplePoint> savedEquityHistory;
    std::map<std::string, AutoTraderBot::SentimentCacheEntry> savedSentimentCache;
    try {
        restored = store.load(broker, bot, &savedOpenSymbols, &app.manualOverrides(),
                              &savedEquityHistory, &savedSentimentCache);
        app.restoreEquityHistory(savedEquityHistory);
        bot.restoreSentimentCache(savedSentimentCache);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "PersistenceStore::load failed: %s\n", e.what());
    }

    // Open a couple of default symbols so there's something to watch
    // immediately, matching the Python app's default startup symbols.
    // Only when there's no restored session -- a saved state already
    // implies the user had specific tabs open, and forcing AAPL/MSFT
    // back open every launch would be noise once persistence exists.
    if (!restored) {
        app.openSymbol("AAPL", true);
        app.openSymbol("MSFT", false);
    } else if (!savedOpenSymbols.empty()) {
        // Restore the exact tabs that were open last session, not
        // just whatever symbols happen to have a filled position --
        // a watched-but-not-yet-bought symbol's tab was otherwise
        // silently dropped on every restart.
        for (size_t i = 0; i < savedOpenSymbols.size(); ++i) {
            app.openSymbol(savedOpenSymbols[i], i == 0);
        }
    }

    // Always open a tab for every symbol the ACTIVE broker currently
    // holds shares in, regardless of which branch above ran or
    // whether that symbol was in the saved tab list -- a held
    // position should never be invisible just because its tab wasn't
    // open at last save. Checked against the active broker (not
    // necessarily the local PaperBroker instance) since Alpaca's
    // positions are restored fresh from Alpaca's own records each
    // launch (see AlpacaBroker::loadAccount) and wouldn't necessarily
    // overlap with a PaperBroker-era saved tab list anyway.
    for (auto& [sym, pos] : app.activeBroker().acct().positions) {
        if (pos.shares > 0) app.openSymbol(sym, false);
    }
    // Same guarantee for every symbol with a still-open order (e.g. a
    // resting autobot sell that survived a restart, or one restored
    // from Alpaca's own books by AlpacaBroker::loadAccount) -- an open
    // order should never be invisible just because its tab wasn't
    // saved/open last session.
    for (auto* o : app.activeBroker().openOrders()) {
        app.openSymbol(o->symbol, false);
    }

    auto lastFrame = std::chrono::steady_clock::now();
    double saveAccum = 0.0;
    auto currentOpenSymbols = [&app]() {
        auto s = app.openSymbols();
        return std::vector<std::string>(s.begin(), s.end());
    };

    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();

        auto now = std::chrono::steady_clock::now();
        double dt = std::chrono::duration<double>(now - lastFrame).count();
        lastFrame = now;

        // Lightweight perf guard: logs if a tick() call ever blocks
        // long enough to feel like a freeze (helped catch a
        // synchronous Alpaca network call that bypassed the
        // remote-broker async path -- see UiApp::tick()'s
        // activeBrokerIsRemote() guards). Cheap enough (one
        // steady_clock read per frame) to leave in permanently rather
        // than strip out once "fixed" -- a regression here is exactly
        // the kind of thing that's otherwise invisible until a user
        // reports the UI feels slow.
        auto tickStart = std::chrono::steady_clock::now();
        app.tick(dt);
        double tickMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - tickStart).count();
        if (tickMs > 500.0) {
            std::fprintf(stderr, "[PERF] tick() took %.0fms (main thread was blocked)\n", tickMs);
        }

        saveAccum += dt;
        if (saveAccum >= 30.0) {
            saveAccum = 0.0;
            auto sentimentCache = bot.sentimentCacheSnapshot();
            try { store.save(broker, bot, currentOpenSymbols(), &app.manualOverrides(), &app.equityHistory(), &sentimentCache); }
            catch (const std::exception& e) {
                std::fprintf(stderr, "PersistenceStore::save failed: %s\n", e.what());
            }
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        app.draw();

        ImGui::Render();
        int display_w, display_h;
        glfwGetFramebufferSize(window, &display_w, &display_h);
        glViewport(0, 0, display_w, display_h);
        glClearColor(0.06f, 0.07f, 0.09f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        glfwSwapBuffers(window);
    }

    auto finalSentimentCache = bot.sentimentCacheSnapshot();
    try { store.save(broker, bot, currentOpenSymbols(), &app.manualOverrides(), &app.equityHistory(), &finalSentimentCache); }
    catch (const std::exception& e) {
        std::fprintf(stderr, "PersistenceStore::save failed: %s\n", e.what());
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();

    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
