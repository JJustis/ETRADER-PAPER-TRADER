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

struct Quote {
    std::string symbol;
    double price = 0.0;
    double change = 0.0;
    double pct = 0.0;
    std::vector<double> history; // recent closes
    std::vector<Bar> bars;
    bool has_history = false;
};

struct NewsItem {
    std::string title;
    std::string link;
    std::string published;
    std::string source;
};
