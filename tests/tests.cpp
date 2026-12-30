// ----- Tests for order book matching ---------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Checks the matching rules in include/orderbook.h: price-time priority,
//           execution at the resting order's price, cancels, market orders, input
//           validation, fixed-point prices and analytics. Tests for the members
//           added for the exchange are in tests/orderbook_additions_tests.cpp.
// ---------------------------------------------------------------------------------

#include <catch2/catch_all.hpp>
#include "orderbook.h"

// ---------------------------------------------------------------------------------
// Helpers

// helpers to build orders cleanly
Order makeLimit(int id, OrderSide side, double price, int64_t qty) {
    return Order(id, side, toTicks(price), qty, OrderType::LIMIT);
}

Order makeMarket(int id, OrderSide side, int64_t qty) {
    return Order(id, side, 0, qty, OrderType::MARKET);
}

constexpr auto BUY = OrderSide::BUY;
constexpr auto SELL = OrderSide::SELL;

// ---------------------------------------------------------------------------------
// Basic matching

TEST_CASE("Matching buy and sell at same price creates a trade") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, BUY,  100.0, 10));
    ob.addOrder(makeLimit(2, SELL, 100.0, 10));

    REQUIRE_FALSE(ob.getBestBid()); // fully filled — nothing resting
    REQUIRE_FALSE(ob.getBestAsk());
    REQUIRE(ob.getTrades().size() == 1);
    const Trade& t = ob.getTrades()[0];
    REQUIRE(t.buyOrderID == 1);
    REQUIRE(t.sellOrderID == 2);
    REQUIRE(t.quantity == 10);
    REQUIRE(t.price == toTicks(100.0));
}

TEST_CASE("No match when spread exists") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, BUY,  99.0, 10));
    ob.addOrder(makeLimit(2, SELL, 101.0, 10));

    REQUIRE(ob.getBestBid() == 99.0);
    REQUIRE(ob.getBestAsk() == 101.0);
    REQUIRE(ob.getTrades().empty());
}

TEST_CASE("Partial fill leaves residual resting") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, BUY,  100.0, 10));
    AddResult r = ob.addOrder(makeLimit(2, SELL, 100.0, 4));

    // sell only filled 4 — 6 should remain on bid
    REQUIRE(ob.getBestBid() == 100.0);
    REQUIRE_FALSE(ob.getBestAsk());
    REQUIRE(r.orderStatus == OrderStatus::FILLED);
    REQUIRE(ob.getTrades().at(0).quantity == 4);
}

TEST_CASE("Incoming limit order partially filled rests with the remainder") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, SELL, 100.0, 4));
    AddResult r = ob.addOrder(makeLimit(2, BUY, 100.0, 10));

    REQUIRE(r.orderStatus == OrderStatus::PARTIAL);
    REQUIRE(r.filledQty == 4);
    REQUIRE(r.remainingQty == 6);
    REQUIRE(ob.getBestBid() == 100.0);
    REQUIRE_FALSE(ob.getBestAsk());
}

// ---------------------------------------------------------------------------------
// Execution price

TEST_CASE("Trades execute at the resting order's price") {
    SECTION("aggressive sell hits a resting bid") {
        OrderBook ob;
        ob.addOrder(makeLimit(1, BUY, 105.0, 10));
        ob.addOrder(makeLimit(2, SELL, 100.0, 10));
        REQUIRE(ob.getTrades().at(0).price == toTicks(105.0));
    }
    SECTION("aggressive buy lifts a resting ask") {
        OrderBook ob;
        ob.addOrder(makeLimit(1, SELL, 100.0, 10));
        ob.addOrder(makeLimit(2, BUY, 105.0, 10));
        REQUIRE(ob.getTrades().at(0).price == toTicks(100.0));
    }
}

// ---------------------------------------------------------------------------------
// Priority

TEST_CASE("Time priority: earlier order at a price fills first") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, SELL, 100.0, 5));
    ob.addOrder(makeLimit(2, SELL, 100.0, 5));
    ob.addOrder(makeLimit(3, BUY, 100.0, 5));

    REQUIRE(ob.getTrades().size() == 1);
    REQUIRE(ob.getTrades()[0].sellOrderID == 1);
    REQUIRE(ob.hasOrder(2));
    REQUIRE_FALSE(ob.hasOrder(1));
}

TEST_CASE("Price priority: best price fills first") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, SELL, 102.0, 5));
    ob.addOrder(makeLimit(2, SELL, 101.0, 5));
    ob.addOrder(makeLimit(3, BUY, 102.0, 5));

    REQUIRE(ob.getTrades().at(0).sellOrderID == 2);
    REQUIRE(ob.getTrades().at(0).price == toTicks(101.0));
}

TEST_CASE("A large order sweeps multiple price levels") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, SELL, 100.0, 5));
    ob.addOrder(makeLimit(2, SELL, 101.0, 5));
    ob.addOrder(makeLimit(3, SELL, 102.0, 5));
    AddResult r = ob.addOrder(makeLimit(4, BUY, 101.0, 20));

    REQUIRE(ob.getTrades().size() == 2); // 102.0 is beyond the limit
    REQUIRE(r.filledQty == 10);
    REQUIRE(r.remainingQty == 10);
    REQUIRE(ob.getBestBid() == 101.0);
    REQUIRE(ob.getBestAsk() == 102.0);
}

// ---------------------------------------------------------------------------------
// Cancel

TEST_CASE("Cancel removes order from book") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, BUY, 100.0, 10));
    REQUIRE(ob.cancelOrder(1));

    REQUIRE_FALSE(ob.getBestBid());
    REQUIRE_FALSE(ob.hasOrder(1));
}

TEST_CASE("Cancel non-existent order returns false") {
    OrderBook ob;
    REQUIRE(ob.cancelOrder(99) == false);
}

TEST_CASE("Cancelling the middle of a queue preserves the others' priority") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, SELL, 100.0, 5));
    ob.addOrder(makeLimit(2, SELL, 100.0, 5));
    ob.addOrder(makeLimit(3, SELL, 100.0, 5));
    REQUIRE(ob.cancelOrder(2));
    ob.addOrder(makeLimit(4, BUY, 100.0, 10));

    REQUIRE(ob.getTrades().size() == 2);
    REQUIRE(ob.getTrades()[0].sellOrderID == 1);
    REQUIRE(ob.getTrades()[1].sellOrderID == 3);
    REQUIRE(ob.restingOrderCount() == 0);
}

TEST_CASE("Cancelling a filled order returns false") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, BUY, 100.0, 5));
    ob.addOrder(makeLimit(2, SELL, 100.0, 5));
    REQUIRE_FALSE(ob.cancelOrder(1));
}

// ---------------------------------------------------------------------------------
// Market orders

TEST_CASE("Market buy fills against best ask") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, SELL, 101.0, 10));
    AddResult r = ob.addOrder(makeMarket(2, BUY, 10));

    REQUIRE_FALSE(ob.getBestAsk()); // fully consumed
    REQUIRE(r.orderStatus == OrderStatus::FILLED);
    REQUIRE(ob.getTrades().at(0).price == toTicks(101.0));
}

TEST_CASE("Market sell sweeps bids from the best price down") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, BUY, 100.0, 5));
    ob.addOrder(makeLimit(2, BUY, 99.0, 5));
    AddResult r = ob.addOrder(makeMarket(3, SELL, 7));

    REQUIRE(r.filledQty == 7);
    REQUIRE(ob.getTrades().size() == 2);
    REQUIRE(ob.getTrades()[0].price == toTicks(100.0));
    REQUIRE(ob.getTrades()[1].price == toTicks(99.0));
    REQUIRE(ob.getBestBid() == 99.0); // 3 left at 99
}

TEST_CASE("Market order with no liquidity does nothing") {
    OrderBook ob;
    AddResult r = ob.addOrder(makeMarket(1, BUY, 10)); // empty book — should not crash
    REQUIRE_FALSE(ob.getBestBid());
    REQUIRE_FALSE(ob.getBestAsk());
    REQUIRE(r.orderStatus == OrderStatus::CANCELLED);
    REQUIRE(r.remainingQty == 10);
    REQUIRE_FALSE(ob.hasOrder(1)); // market orders never rest
}

TEST_CASE("Market order remainder is cancelled, not rested") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, SELL, 100.0, 4));
    AddResult r = ob.addOrder(makeMarket(2, BUY, 10));

    REQUIRE(r.filledQty == 4);
    REQUIRE(r.remainingQty == 6);
    REQUIRE(r.orderStatus == OrderStatus::CANCELLED);
    REQUIRE_FALSE(ob.getBestBid());
}

// ---------------------------------------------------------------------------------
// Validation

TEST_CASE("Invalid orders are rejected and leave the book untouched") {
    OrderBook ob;

    REQUIRE(ob.addOrder(makeLimit(1, BUY, 100.0, 0)).status == AddStatus::INVALID_QUANTITY);
    REQUIRE(ob.addOrder(makeLimit(2, BUY, 100.0, -5)).status == AddStatus::INVALID_QUANTITY);
    REQUIRE(ob.addOrder(makeLimit(3, BUY, -1.0, 5)).status == AddStatus::INVALID_PRICE);
    REQUIRE(ob.addOrder(makeLimit(4, BUY, 0.0, 5)).status == AddStatus::INVALID_PRICE);
    REQUIRE(ob.addOrder(makeMarket(5, BUY, 0)).status == AddStatus::INVALID_QUANTITY);

    REQUIRE(ob.restingOrderCount() == 0);
    REQUIRE(ob.analytics.buyOrders == 0); // rejected orders are not counted
}

TEST_CASE("Duplicate IDs are rejected while the original is resting") {
    OrderBook ob;
    REQUIRE(ob.addOrder(makeLimit(1, BUY, 100.0, 5)).accepted());
    REQUIRE(ob.addOrder(makeLimit(1, BUY, 101.0, 5)).status == AddStatus::DUPLICATE_ID);

    REQUIRE(ob.getBestBid() == 100.0);
    REQUIRE(ob.cancelOrder(1));
    REQUIRE_FALSE(ob.getBestBid()); // nothing orphaned
}

// ---------------------------------------------------------------------------------
// Fixed-point prices and analytics

TEST_CASE("toTicks rounds to the nearest tick") {
    REQUIRE(toTicks(100.50) == 10050);
    REQUIRE(toTicks(0.29) == 29); // 0.29 * 100 == 28.999999999999996 in floating point
    REQUIRE(toTicks(-1.0) == -100);
    REQUIRE(fromTicks(10050) == 100.5);
}

TEST_CASE("Analytics: VWAP and spread") {
    OrderBook ob;
    ob.addOrder(makeLimit(1, SELL, 100.01, 3));
    ob.addOrder(makeLimit(2, SELL, 100.02, 1));
    ob.addOrder(makeMarket(3, BUY, 4));

    REQUIRE(ob.analytics.totalTrades == 2);
    REQUIRE(ob.analytics.totalVolume == 4);
    REQUIRE(ob.analytics.getVWAP() == Catch::Approx(100.0125)); // not truncated to a tick

    REQUIRE_FALSE(ob.analytics.getSpread(ob.getBestBid(), ob.getBestAsk()));
    ob.addOrder(makeLimit(4, BUY, 99.0, 1));
    ob.addOrder(makeLimit(5, SELL, 101.0, 1));
    REQUIRE(*ob.analytics.getSpread(ob.getBestBid(), ob.getBestAsk()) == Catch::Approx(2.0));
}
