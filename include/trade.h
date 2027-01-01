// ----- Trade: the record of one match --------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  include/orderbook.h creates one per match; analytics.h counts them.
//           src/main.cpp prints them, and the tests and the Exchange (docs/SPEC.md
//           section 7) read them through getTrades and drainTrades.
//
// Function: A plain struct holding the buy and sell order IDs, the quantity, the
//           price in ticks (always the resting order's price), how long the match
//           took and when it happened.
// ---------------------------------------------------------------------------------

#pragma once

#include <chrono>
#include <cstdint>

// creating a type to track the info about a trade
struct Trade {
    int buyOrderID;
    int sellOrderID;
    int64_t quantity;
    int64_t price;      // fixed-point ticks; always the resting (maker) order's price
    int64_t latencyNs;
    std::chrono::nanoseconds timestamp; // when the trade is made
};
