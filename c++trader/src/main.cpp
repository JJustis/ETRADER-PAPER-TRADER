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
    DecisionManager decisions(50.0); // min confidence floor to act on a signal
    AutoTraderBot bot(broker, market, marketCache, decisions);
    UiApp app(broker, market, bot, marketCache, decisions);

    PersistenceStore store;
    bool restored = false;
    try {
        restored = store.load(broker, bot);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "PersistenceStore::load failed: %s\n", e.what());
    }

    // Open a couple of default symbols so there's something to watch
    // immediately, matching the Python app's default startup symbols.
    // Only when there's no restored session -- a saved state already
    // implies the user had specific symbols/positions open, and
    // forcing AAPL/MSFT back open every launch would be noise once
    // persistence exists.
    if (!restored) {
        app.openSymbol("AAPL", true);
        app.openSymbol("MSFT", false);
    } else {
        for (auto& [sym, pos] : broker.acct().positions) {
            if (pos.shares > 0) app.openSymbol(sym, false);
        }
        if (!broker.acct().positions.empty()) {
            app.openSymbol(broker.acct().positions.begin()->first, true);
        }
    }

    auto lastFrame = std::chrono::steady_clock::now();
    double saveAccum = 0.0;

    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();

        auto now = std::chrono::steady_clock::now();
        double dt = std::chrono::duration<double>(now - lastFrame).count();
        lastFrame = now;
        app.tick(dt);

        saveAccum += dt;
        if (saveAccum >= 30.0) {
            saveAccum = 0.0;
            try { store.save(broker, bot); }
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

    try { store.save(broker, bot); }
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
