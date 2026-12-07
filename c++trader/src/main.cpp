#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include <GLFW/glfw3.h>
#include <chrono>
#include <cstdio>

#include "brokers/PaperBroker.h"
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
#include "strategies/ClassicSwingBot.h"
#include "strategies/VolAdaptiveBot.h"
#include <memory>
#include <vector>

static void glfwErrorCallback(int error, const char* description) {
    std::fprintf(stderr, "GLFW error %d: %s\n", error, description);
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
    if (alpacaCreds.hasCredentials()) {
        AlpacaConfig paperCfg;
        paperCfg.api_key = alpacaCreds.api_key;
        paperCfg.api_secret = alpacaCreds.api_secret;
        paperCfg.paper = true;
        alpacaPaper = std::make_unique<AlpacaBroker>(paperCfg, 0.0);
        try {
            alpacaPaper->loadAccount();
            app.registerBroker("Alpaca Paper", *alpacaPaper, /*is_remote=*/true);
            // Default to Alpaca Paper when credentials are configured
            // -- UiApp/AutoTraderBot are constructed bound to the
            // local PaperBroker above, so registering Alpaca doesn't
            // by itself make it active; this explicit setBroker() is
            // what actually switches the live pointer.
            app.setBroker(*alpacaPaper);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "Alpaca paper account load failed: %s\n", e.what());
        }

        AlpacaConfig liveCfg = paperCfg;
        liveCfg.paper = false;
        alpacaLive = std::make_unique<AlpacaBroker>(liveCfg, 0.0);
        try {
            alpacaLive->loadAccount();
            app.registerBroker("Alpaca LIVE (real money)", *alpacaLive, /*is_remote=*/true);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "Alpaca live account load failed: %s\n", e.what());
        }
    }

    PersistenceStore store;
    bool restored = false;
    std::vector<std::string> savedOpenSymbols;
    try {
        restored = store.load(broker, bot, &savedOpenSymbols);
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
            try { store.save(broker, bot, currentOpenSymbols()); }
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

    try { store.save(broker, bot, currentOpenSymbols()); }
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
