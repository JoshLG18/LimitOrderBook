// ----- Tests for Exchange::depth -------------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Checks the view of a market's price levels that a trader sees: the best
//           prices first on each side, with the total quantity and the number of
//           orders at each price, and nothing about who the orders belong to. Every
//           test starts with the standard market: Alice (account 1) has 2,000.00 in
//           cash, Bob (account 2) has 10 ACME shares, and ACME has a market.
// ---------------------------------------------------------------------------------

#include <catch2/catch_all.hpp>

#include <cstdint>

#include "exchange.h"
#include "messages.h"
#include "test_exchange.h"
#include "test_market.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// Helpers

namespace {

// Bob offers 3 at 100.00, 2 more at 100.00, and 5 at 101.00. Alice bids 2 at 99.00
// and 4 at 98.00.
void fillBook(TestExchange& t) {
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 3));
    t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::SELL, 10000, 2));
    t.exchange.submit(limitOrder(kBob, "b-3", OrderSide::SELL, 10100, 5));
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 9900, 2));
    t.exchange.submit(limitOrder(kAlice, "a-2", OrderSide::BUY, 9800, 4));
}

}  // namespace

// ---------------------------------------------------------------------------------
// Which markets

TEST_CASE("depth of a symbol with no market is nothing") {
    TestExchange t;
    setUp(t);

    CHECK_FALSE(t.exchange.depth("ZZZ", 5).has_value());
}

TEST_CASE("depth of a market with no orders is two empty sides") {
    TestExchange t;
    setUp(t);

    auto depth = t.exchange.depth("ACME", 5);

    REQUIRE(depth.has_value());
    CHECK(depth->bids.empty());
    CHECK(depth->asks.empty());
}

// ---------------------------------------------------------------------------------
// What it shows

TEST_CASE("depth lists each side best price first, with totals and order counts") {
    TestExchange t;
    setUp(t);
    fillBook(t);

    auto depth = t.exchange.depth("ACME", 5);

    REQUIRE(depth.has_value());
    REQUIRE(depth->bids.size() == 2);
    CHECK(depth->bids[0].price == 9900);            // the highest bid first
    CHECK(depth->bids[0].quantity == 2);
    CHECK(depth->bids[0].orderCount == 1);
    CHECK(depth->bids[1].price == 9800);
    CHECK(depth->bids[1].quantity == 4);

    REQUIRE(depth->asks.size() == 2);
    CHECK(depth->asks[0].price == 10000);           // the lowest ask first
    CHECK(depth->asks[0].quantity == 5);            // 3 + 2 from two orders
    CHECK(depth->asks[0].orderCount == 2);
    CHECK(depth->asks[1].price == 10100);
    CHECK(depth->asks[1].quantity == 5);
    CHECK(depth->asks[1].orderCount == 1);
}

TEST_CASE("depth shows only the best levels that were asked for") {
    TestExchange t;
    setUp(t);
    fillBook(t);

    auto depth = t.exchange.depth("ACME", 1);

    REQUIRE(depth.has_value());
    REQUIRE(depth->bids.size() == 1);
    CHECK(depth->bids[0].price == 9900);
    REQUIRE(depth->asks.size() == 1);
    CHECK(depth->asks[0].price == 10000);
}

TEST_CASE("depth of zero levels is empty") {
    TestExchange t;
    setUp(t);
    fillBook(t);

    auto depth = t.exchange.depth("ACME", 0);

    REQUIRE(depth.has_value());
    CHECK(depth->bids.empty());
    CHECK(depth->asks.empty());
}

// ---------------------------------------------------------------------------------
// It follows the market

TEST_CASE("depth shows what is left after a trade") {
    TestExchange t;
    setUp(t);
    fillBook(t);
    t.exchange.submit(limitOrder(kAlice, "a-3", OrderSide::BUY, 10000, 4));     // takes 4 of the 5 at 100.00

    auto depth = t.exchange.depth("ACME", 5);

    REQUIRE(depth->asks.size() == 2);
    CHECK(depth->asks[0].price == 10000);
    CHECK(depth->asks[0].quantity == 1);
    CHECK(depth->asks[0].orderCount == 1);          // Bob's first order was used up
}

TEST_CASE("depth drops a price when its last order is cancelled") {
    TestExchange t;
    setUp(t);
    fillBook(t);

    t.exchange.cancel(CancelOrder{kAlice, 5});                                  // the 4 at 98.00

    auto depth = t.exchange.depth("ACME", 5);
    REQUIRE(depth->bids.size() == 1);
    CHECK(depth->bids[0].price == 9900);
}

TEST_CASE("depth is a copy that later trades do not change") {
    TestExchange t;
    setUp(t);
    fillBook(t);
    auto before = t.exchange.depth("ACME", 5);

    t.exchange.submit(limitOrder(kAlice, "a-3", OrderSide::BUY, 10100, 10));    // clears the asks

    CHECK(before->asks.size() == 2);
    CHECK(t.exchange.depth("ACME", 5)->asks.empty());
}

TEST_CASE("Each market has its own depth") {
    TestExchange t;
    setUp(t);
    t.exchange.addSymbol(AddSymbol{"MSFT"});
    fillBook(t);

    CHECK(t.exchange.depth("MSFT", 5)->bids.empty());
    CHECK(t.exchange.depth("MSFT", 5)->asks.empty());
    CHECK(t.exchange.depth("ACME", 5)->asks.size() == 2);
}
