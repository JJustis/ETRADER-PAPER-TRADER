// One-time cleanup utility: cancels every OPEN order on the
// configured Alpaca account. Written to clear a duplicate-order
// pileup that accumulated before AutoTraderBot's SUBMITTING-status
// dedup fix (see autotrader_bot.cpp's standingAutobotOrder) -- not
// part of the app itself, run manually and once.
//
// Usage: ./cleanup_alpaca_duplicates [--live]
//   (no args)  -> operates on Alpaca Paper
//   --live     -> operates on Alpaca LIVE (real money) -- guarded by
//                 an explicit interactive confirmation prompt
#include "../src/brokers/AlpacaBroker.h"
#include "../src/core/AlpacaCredentials.h"
#include <cstdio>
#include <iostream>
#include <thread>
#include <chrono>

int main(int argc, char** argv) {
    bool live = (argc > 1 && std::string(argv[1]) == "--live");

    AlpacaCredentials creds = AlpacaCredentials::load();
    if (!creds.hasCredentials()) {
        std::fprintf(stderr, "No Alpaca credentials found at %s\n",
                     AlpacaCredentials::defaultPath().c_str());
        return 1;
    }

    if (live) {
        std::cout << "About to cancel ALL open orders on Alpaca LIVE (real money).\n"
                     "Type YES to continue: ";
        std::string confirm;
        std::getline(std::cin, confirm);
        if (confirm != "YES") {
            std::cout << "Aborted.\n";
            return 1;
        }
    }

    AlpacaConfig cfg;
    cfg.api_key = creds.api_key;
    cfg.api_secret = creds.api_secret;
    cfg.paper = !live;

    AlpacaBroker broker(cfg, 0.0);
    broker.loadAccount();

    auto open = broker.openOrders();
    std::printf("Found %zu open order(s) on %s.\n", open.size(),
               live ? "Alpaca LIVE" : "Alpaca Paper");

    int cancelled = 0;
    for (auto* o : open) {
        std::printf("Cancelling %s %d %s @ $%.2f (id %s)... ",
                   o->side.c_str(), o->shares, o->symbol.c_str(),
                   o->limit_price, o->id.c_str());
        if (broker.cancel(o->id)) {
            std::printf("ok\n");
            ++cancelled;
        } else {
            std::printf("failed\n");
        }
    }
    // cancel() dispatches to a background thread -- give them a
    // moment to actually reach Alpaca before the process exits and
    // takes the detached threads down with it.
    std::this_thread::sleep_for(std::chrono::seconds(2));

    std::printf("Done. %d/%zu cancel request(s) accepted locally.\n", cancelled, open.size());
    return 0;
}
