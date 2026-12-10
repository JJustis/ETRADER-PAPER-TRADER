cmake_minimum_required(VERSION 3.16)
project(cpptrader LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(GLFW REQUIRED glfw3)
find_package(CURL REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(OpenGL REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)

add_library(imgui STATIC
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/imgui_demo.cpp
    ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp
    ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
)
target_include_directories(imgui PUBLIC
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
    ${GLFW_INCLUDE_DIRS}
)
target_link_libraries(imgui PUBLIC ${GLFW_LIBRARIES} OpenGL::GL)

add_executable(cpptrader
    src/main.cpp
    src/market/MarketData.cpp
    src/brokers/PaperBroker.cpp
    src/brokers/PaperTrader2Broker.cpp
    src/brokers/PaperTrader3Broker.cpp
    src/brokers/PaperTrader4Broker.cpp
    src/autotrader_bot.cpp
    src/strategies/GeneticTuner.cpp
    src/strategies/ClassicSwingBot.cpp
    src/strategies/VolAdaptiveBot.cpp
    src/ui/UiApp.cpp
    src/brokers/OAuth1.cpp
    src/brokers/EtradeBroker.cpp
    src/brokers/AlpacaBroker.cpp
    src/brokers/AlpacaV2Broker.cpp
    src/core/PersistenceStore.cpp
    src/core/AlpacaCredentials.cpp
    src/risk/AccountRiskManager.cpp
)
target_include_directories(cpptrader PRIVATE src)
target_link_libraries(cpptrader PRIVATE
    imgui
    CURL::libcurl
    nlohmann_json::nlohmann_json
    OpenSSL::Crypto
    Threads::Threads
)

# Unit tests: no GUI/curl/json deps needed — PaperBroker and
# GeneticTuner are pure logic, RiskManager is header-only.
enable_testing()
add_executable(cpptrader_tests
    tests/run_tests.cpp
    tests/test_paper_broker.cpp
    tests/test_papertrader2_broker.cpp
    tests/test_genetic_tuner.cpp
    tests/test_risk_manager.cpp
    tests/test_market_cache.cpp
    tests/test_strategy_signal.cpp
    tests/test_decision_manager.cpp
    tests/test_historical_data.cpp
    tests/test_backtest_broker.cpp
    tests/test_backtest_engine.cpp
    tests/test_performance_metrics.cpp
    tests/test_period_split.cpp
    tests/test_oauth1.cpp
    tests/test_persistence_store.cpp
    tests/test_account_risk_manager.cpp
    tests/test_manual_override.cpp
    tests/test_alpaca_broker.cpp
    src/market/MarketData.cpp
    src/brokers/PaperBroker.cpp
    src/brokers/PaperTrader2Broker.cpp
    src/brokers/PaperTrader3Broker.cpp
    src/brokers/PaperTrader4Broker.cpp
    src/brokers/BacktestBroker.cpp
    src/brokers/OAuth1.cpp
    src/brokers/EtradeBroker.cpp
    tests/test_etrade_broker.cpp
    src/brokers/AlpacaBroker.cpp
    src/brokers/AlpacaV2Broker.cpp
    src/strategies/GeneticTuner.cpp
    src/core/PersistenceStore.cpp
    src/risk/AccountRiskManager.cpp
    src/autotrader_bot.cpp
)
target_include_directories(cpptrader_tests PRIVATE src)
target_link_libraries(cpptrader_tests PRIVATE
    CURL::libcurl
    nlohmann_json::nlohmann_json
    OpenSSL::Crypto
    Threads::Threads
)
add_test(NAME cpptrader_tests COMMAND cpptrader_tests)

# One-time manual cleanup utility (see tools/cleanup_alpaca_duplicates.cpp) --
# not part of the app, not run automatically, built only for direct
# manual invocation when needed.
add_executable(cleanup_alpaca_duplicates
    tools/cleanup_alpaca_duplicates.cpp
    src/brokers/AlpacaBroker.cpp
    src/core/AlpacaCredentials.cpp
)
target_include_directories(cleanup_alpaca_duplicates PRIVATE src)
target_link_libraries(cleanup_alpaca_duplicates PRIVATE
    CURL::libcurl
    nlohmann_json::nlohmann_json
    Threads::Threads
)
