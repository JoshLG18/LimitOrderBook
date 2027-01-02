// ----- Tests for Exchange::cancel ------------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Checks what happens when a trader cancels an order that is resting in
//           the book: the order leaves the book, what was set aside for it is
//           freed, only the part that had not traded comes back, and the trader is
//           told. Also checks every reason a cancel is refused, and that a refusal
//           changes nothing. Every test starts with the same market as the submit
//           tests: Alice (account 1) has 2,000.00 in cash, Bob (account 2) has 10
//           ACME shares, and ACME has a market.
// ---------------------------------------------------------------------------------

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <string>

#include "exchange.h"
#include "messages.h"
#include "test_exchange.h"
#include "test_market.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// Helpers

namespace {

// Why the cancel was refused. Fails the test, instead of reading garbage, if it was not.
RejectReason reasonOf(const CancelResult& result) {
    REQUIRE(result.reject.has_value());
    return result.reject->reason;
}

}  // namespace

// ---------------------------------------------------------------------------------
// Cancelling a resting order

TEST_CASE("Cancelling a resting buy frees the cash that was set aside") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 6));         // 606.00 set aside

    CancelResult result = t.exchange.cancel(CancelOrder{kAlice, 1});

    CHECK_FALSE(result.reject.has_value());
    CHECK(result.cancelled == 6);
    auto alice = t.exchange.account(kAlice);
    CHECK(alice->cash.available() == 200000);
    CHECK(alice->cash.reserved() == 0);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("Cancelling a resting sell frees the shares that were set aside") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10100, 4));

    CancelResult result = t.exchange.cancel(CancelOrder{kBob, 1});

    CHECK_FALSE(result.reject.has_value());
    CHECK(result.cancelled == 4);
    auto bob = t.exchange.account(kBob);
    CHECK(bob->shares.at("ACME").available() == 10);
    CHECK(bob->shares.at("ACME").reserved() == 0);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("A cancelled order leaves the book and the trader's open orders") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 6));
    REQUIRE(t.exchange.markets()[0].bestBid == Ticks{10100});

    t.exchange.cancel(CancelOrder{kAlice, 1});

    CHECK_FALSE(t.exchange.markets()[0].bestBid.has_value());
    CHECK(t.exchange.openOrders(kAlice).empty());
}

TEST_CASE("Cancelling one order leaves the trader's others alone") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 1));         // order 1
    t.exchange.submit(limitOrder(kAlice, "a-2", OrderSide::BUY, 9900, 2));          // order 2
    t.exchange.submit(limitOrder(kAlice, "a-3", OrderSide::BUY, 9800, 3));          // order 3

    t.exchange.cancel(CancelOrder{kAlice, 2});

    auto orders = t.exchange.openOrders(kAlice);
    REQUIRE(orders.size() == 2);
    CHECK(orders[0].id == 1);
    CHECK(orders[1].id == 3);
    // Orders 1 and 3 still have their own money set aside: 100.00 and 3 x 98.00.
    CHECK(t.exchange.account(kAlice)->cash.reserved() == 10000 + 29400);
    CHECK(t.exchange.markets()[0].bestBid == Ticks{10000});
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("Cancelling a partly filled order frees only what had not traded") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 5));          // order 1
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 2));         // trades 2

    CancelResult result = t.exchange.cancel(CancelOrder{kBob, 1});

    CHECK(result.cancelled == 3);                                                   // 3 of 5 were left
    auto bob = t.exchange.account(kBob);
    CHECK(bob->cash.available() == 20000);                                          // the 2 he sold
    CHECK(bob->shares.at("ACME").available() == 8);                                 // 10 - 2 sold
    CHECK(bob->shares.at("ACME").reserved() == 0);
    CHECK(t.exchange.markets()[0].volume == 2);                                     // the trade stands
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("Cancelling the unfilled part of a buy frees the cash still set aside") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10050, 4));
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 10));        // 4 trade, 6 rest

    CancelResult result = t.exchange.cancel(CancelOrder{kAlice, 2});

    CHECK(result.cancelled == 6);
    auto alice = t.exchange.account(kAlice);
    CHECK(alice->cash.available() == 159800);       // 1,598.00: 2,000.00 minus the 402.00 spent
    CHECK(alice->cash.reserved() == 0);
    CHECK(alice->shares.at("ACME").available() == 4);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

// ---------------------------------------------------------------------------------
// Announcements

TEST_CASE("A cancel announces a private OrderCancelled with the reason REQUESTED") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 6));
    t.events.clear();

    t.exchange.cancel(CancelOrder{kAlice, 1});

    REQUIRE(t.events.size() == 1);
    CHECK(t.events[0].audience == kAlice);
    REQUIRE(isKind<OrderCancelled>(t.events[0]));
    const OrderCancelled& cancelled = bodyAs<OrderCancelled>(t.events[0]);
    CHECK(cancelled.order == 1);
    CHECK(cancelled.symbol == "ACME");
    CHECK(cancelled.quantity == 6);
    CHECK(cancelled.reason == CancelReason::REQUESTED);
}

TEST_CASE("A cancel takes the next event number") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 6));
    const SeqNo before = t.events.back().seq;

    t.exchange.cancel(CancelOrder{kAlice, 1});

    CHECK(t.events.back().seq == before + 1);
}

// ---------------------------------------------------------------------------------
// Refused

TEST_CASE("Cancelling someone else's order is refused, and the order is untouched") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 6));
    t.events.clear();

    CancelResult result = t.exchange.cancel(CancelOrder{kBob, 1});

    CHECK(reasonOf(result) == RejectReason::UNKNOWN_ORDER);
    CHECK(result.cancelled == 0);
    CHECK(t.events.empty());
    CHECK(t.exchange.openOrders(kAlice).size() == 1);
    CHECK(t.exchange.account(kAlice)->cash.reserved() == 60600);
    CHECK(t.exchange.markets()[0].bestBid == Ticks{10100});
}

TEST_CASE("An order that does not exist is refused") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 6));
    t.events.clear();

    CHECK(reasonOf(t.exchange.cancel(CancelOrder{kAlice, 99})) == RejectReason::UNKNOWN_ORDER);
    CHECK(reasonOf(t.exchange.cancel(CancelOrder{kAlice, 0})) == RejectReason::UNKNOWN_ORDER);
    CHECK(reasonOf(t.exchange.cancel(CancelOrder{kAlice, -1})) == RejectReason::UNKNOWN_ORDER);
    CHECK(t.events.empty());
    CHECK(t.exchange.openOrders(kAlice).size() == 1);
}

TEST_CASE("Someone else's order and a missing order are refused for the same reason") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 6));          // order 1

    // Bob cannot tell whether order 1 exists and is not his, or does not exist at all.
    CancelResult notHis = t.exchange.cancel(CancelOrder{kBob, 1});
    CancelResult missing = t.exchange.cancel(CancelOrder{kBob, 50});

    CHECK(reasonOf(notHis) == reasonOf(missing));
}

TEST_CASE("An account that does not exist is refused, with no event") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 6));
    t.events.clear();

    CHECK(reasonOf(t.exchange.cancel(CancelOrder{99, 1})) == RejectReason::UNKNOWN_ACCOUNT);
    CHECK(t.events.empty());
    CHECK(t.exchange.openOrders(kAlice).size() == 1);
}

TEST_CASE("An order that has already been filled cannot be cancelled") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 3));
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 3));         // fills order 1

    CHECK(reasonOf(t.exchange.cancel(CancelOrder{kBob, 1})) == RejectReason::UNKNOWN_ORDER);
    CHECK(t.exchange.account(kBob)->cash.available() == 30000);                     // the sale stands
}

TEST_CASE("An order cannot be cancelled twice, and its money is freed only once") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 6));
    REQUIRE_FALSE(t.exchange.cancel(CancelOrder{kAlice, 1}).reject.has_value());
    t.events.clear();

    CHECK(reasonOf(t.exchange.cancel(CancelOrder{kAlice, 1})) == RejectReason::UNKNOWN_ORDER);

    CHECK(t.events.empty());
    CHECK(t.exchange.account(kAlice)->cash.available() == 200000);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

// ---------------------------------------------------------------------------------
// What a cancel changes afterwards

TEST_CASE("Cancelling still works while trading is halted") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 6));
    t.exchange.setHalted(SetHalted{true});

    CancelResult result = t.exchange.cancel(CancelOrder{kAlice, 1});

    CHECK_FALSE(result.reject.has_value());
    CHECK(result.cancelled == 6);
    CHECK(t.exchange.account(kAlice)->cash.reserved() == 0);
}

TEST_CASE("A cancelled order no longer trades") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 4));
    t.exchange.cancel(CancelOrder{kBob, 1});

    SubmitResult result = t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 4));

    CHECK(result.executions.empty());               // nothing to trade with
    CHECK(result.remaining == 4);                   // so it rests
    CHECK(t.exchange.account(kBob)->cash.total() == 0);
}

TEST_CASE("Cancelling one trader's order does not disturb another's at the same price") {
    TestExchange t;
    setUp(t);
    t.exchange.depositShares(DepositShares{kAlice, "ACME", 5});
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::SELL, 10000, 3));        // order 1, first in line
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 3));          // order 2

    t.exchange.cancel(CancelOrder{kAlice, 1});

    // Someone buys at that price: Bob's order is still there, and it is the one that trades.
    t.exchange.depositCash(DepositCash{kBob, 100000});
    SubmitResult result = t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::BUY, 10000, 3));
    REQUIRE(result.executions.size() == 1);
    CHECK(t.exchange.openOrders(kBob).empty());                                     // he traded with himself
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("Cancelling frees a place when a trader is at the open order limit") {
    TestExchange t;
    setUp(t);
    for (size_t i = 0; i < kMaxOpenOrders; ++i) {
        REQUIRE_FALSE(t.exchange
                          .submit(limitOrder(kAlice, "a-" + std::to_string(i),
                                             OrderSide::BUY, 1, 1))
                          .reject.has_value());
    }
    CHECK(reasonOf(t.exchange.submit(limitOrder(kAlice, "more", OrderSide::BUY, 1, 1)))
          == RejectReason::TOO_MANY_OPEN_ORDERS);

    REQUIRE_FALSE(t.exchange.cancel(CancelOrder{kAlice, 1}).reject.has_value());

    CHECK_FALSE(t.exchange.submit(limitOrder(kAlice, "more", OrderSide::BUY, 1, 1))
                    .reject.has_value());
}

TEST_CASE("A retry of the original order after it was cancelled gets the original reply") {
    TestExchange t;
    setUp(t);
    SubmitOrder order = limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 6);
    SubmitResult first = t.exchange.submit(order);
    t.exchange.cancel(CancelOrder{kAlice, first.order});
    t.events.clear();

    SubmitResult again = t.exchange.submit(order);

    CHECK(again.duplicate);
    CHECK(again.order == first.order);
    CHECK(t.events.empty());
    CHECK(t.exchange.openOrders(kAlice).empty());   // it is not placed again
    CHECK(t.exchange.account(kAlice)->cash.reserved() == 0);
}

// ---------------------------------------------------------------------------------
// A whole story

TEST_CASE("Story: Alice cancels what is left of her order, and the money adds up") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10050, 4));
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 10));        // 4 trade, 6 rest
    REQUIRE(t.exchange.account(kAlice)->cash.reserved() == 60600);                  // 606.00

    CancelResult result = t.exchange.cancel(CancelOrder{kAlice, 2});

    CHECK(result.cancelled == 6);
    auto alice = t.exchange.account(kAlice);
    auto bob = t.exchange.account(kBob);
    CHECK(alice->cash.available() == 159800);                                       // 1,598.00
    CHECK(alice->cash.reserved() == 0);
    CHECK(alice->shares.at("ACME").total() == 4);
    CHECK(bob->cash.available() == 40200);                                          // 402.00
    CHECK(bob->shares.at("ACME").available() == 6);
    CHECK(totalCash(t) == 200000);                                                  // nothing created or lost
    CHECK(totalShares(t) == 10);
    CHECK(t.exchange.openOrders(kAlice).empty());
    CHECK(t.exchange.openOrders(kBob).empty());
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}
