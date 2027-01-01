// ----- Tests for Exchange::submit ------------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Checks what happens when a trader places an order: every reason it can
//           be refused, that a refusal changes nothing, that a retry gets the
//           original reply, and that an order which rests in the book has the right
//           money set aside. Every test starts with the same market: Alice (account
//           1) has 2,000.00 in cash, Bob (account 2) has 10 ACME shares, and ACME
//           has a market. Amounts are whole numbers: ticks for cash (100 ticks =
//           1.00) and shares for stock.
// ---------------------------------------------------------------------------------

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <string>

#include "exchange.h"
#include "messages.h"
#include "test_exchange.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// Helpers

namespace {

constexpr AccountId kAlice = 1;
constexpr AccountId kBob = 2;

// Alice has 2,000.00 in cash, Bob has 10 ACME shares, and ACME has a market. The
// events from this set-up are cleared, so a test sees only its own.
void setUp(TestExchange& t) {
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.openAccount(OpenAccount{"bob"});
    t.exchange.addSymbol(AddSymbol{"ACME"});
    t.exchange.depositCash(DepositCash{kAlice, 200000});
    t.exchange.depositShares(DepositShares{kBob, "ACME", 10});
    t.events.clear();
}

SubmitOrder limitOrder(AccountId account, const std::string& clientId, OrderSide side,
                       Ticks price, Quantity quantity) {
    return SubmitOrder{account, clientId, "ACME", side, OrderType::LIMIT, price, quantity};
}

SubmitOrder marketOrder(AccountId account, const std::string& clientId, OrderSide side,
                        Ticks price, Quantity quantity) {
    return SubmitOrder{account, clientId, "ACME", side, OrderType::MARKET, price, quantity};
}

// The order was refused for this reason.
void checkRefused(const SubmitResult& result, RejectReason reason) {
    REQUIRE(result.reject.has_value());
    CHECK(result.reject->reason == reason);
    CHECK(result.order == 0);
    CHECK(result.filled == 0);
    CHECK(result.remaining == 0);
    CHECK(result.executions.empty());
    CHECK_FALSE(result.duplicate);
}

// Why the order was refused. Fails the test, instead of reading garbage, if it was not.
RejectReason reasonOf(const SubmitResult& result) {
    REQUIRE(result.reject.has_value());
    return result.reject->reason;
}

// A refused order announces one private OrderRejected to its trader and nothing else.
void checkRejectedEvent(const TestExchange& t, const SubmitOrder& request,
                        RejectReason reason) {
    REQUIRE(t.events.size() == 1);
    CHECK(t.events[0].audience == request.account);
    REQUIRE(isKind<OrderRejected>(t.events[0]));
    CHECK(bodyAs<OrderRejected>(t.events[0]).request == request);
    CHECK(bodyAs<OrderRejected>(t.events[0]).reject.reason == reason);
}

// Nobody's money, orders or prices have changed since setUp.
void checkNothingChanged(const TestExchange& t) {
    CHECK(t.exchange.account(kAlice)->cash.available() == 200000);
    CHECK(t.exchange.account(kAlice)->cash.reserved() == 0);
    CHECK(t.exchange.account(kAlice)->shares.empty());
    CHECK(t.exchange.account(kBob)->shares.at("ACME").available() == 10);
    CHECK(t.exchange.account(kBob)->shares.at("ACME").reserved() == 0);
    CHECK(t.exchange.openOrders(kAlice).empty());
    CHECK(t.exchange.openOrders(kBob).empty());
    CHECK_FALSE(t.exchange.markets()[0].bestBid.has_value());
    CHECK_FALSE(t.exchange.markets()[0].bestAsk.has_value());
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

}  // namespace

// ---------------------------------------------------------------------------------
// Refused: the trader

TEST_CASE("An order from an account that does not exist is refused, with no event") {
    TestExchange t;
    setUp(t);
    SubmitOrder order = limitOrder(99, "a-1", OrderSide::BUY, 10000, 10);

    SubmitResult result = t.exchange.submit(order);

    checkRefused(result, RejectReason::UNKNOWN_ACCOUNT);
    CHECK(t.events.empty());                 // there is nobody to tell
    checkNothingChanged(t);
}

// ---------------------------------------------------------------------------------
// Refused: the order is not allowed

TEST_CASE("An order is refused while trading is halted") {
    TestExchange t;
    setUp(t);
    t.exchange.setHalted(SetHalted{true});
    t.events.clear();
    SubmitOrder order = limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10);

    checkRefused(t.exchange.submit(order), RejectReason::HALTED);

    checkRejectedEvent(t, order, RejectReason::HALTED);
    CHECK(t.exchange.openOrders(kAlice).empty());
}

TEST_CASE("Client order IDs of 1 to 64 printable characters are accepted") {
    TestExchange t;
    setUp(t);

    for (const char* id : {"a", "a-17", "order_1.b", "!~"}) {
        INFO("client order ID = " << id);
        SubmitResult result =
            t.exchange.submit(limitOrder(kAlice, id, OrderSide::BUY, 1, 1));
        CHECK_FALSE(result.reject.has_value());
    }
    std::string longest(64, 'x');
    CHECK_FALSE(t.exchange.submit(limitOrder(kAlice, longest, OrderSide::BUY, 1, 1))
                    .reject.has_value());
}

TEST_CASE("Client order IDs that are empty, too long, or hold spaces or control characters are refused") {
    TestExchange t;
    setUp(t);

    for (const char* id : {"", "a b", " a", "a\tb", "a\nb"}) {
        INFO("client order ID = '" << id << "'");
        checkRefused(t.exchange.submit(limitOrder(kAlice, id, OrderSide::BUY, 10000, 10)),
                     RejectReason::INVALID_CLIENT_ID);
    }
    std::string tooLong(65, 'x');
    checkRefused(t.exchange.submit(limitOrder(kAlice, tooLong, OrderSide::BUY, 10000, 10)),
                 RejectReason::INVALID_CLIENT_ID);
}

TEST_CASE("A symbol that is badly formed or has no market is refused") {
    TestExchange t;
    setUp(t);
    SubmitOrder badlyFormed{kAlice, "a-1", "acme", OrderSide::BUY, OrderType::LIMIT, 10000, 10};
    SubmitOrder noMarket{kAlice, "a-2", "ZZZ", OrderSide::BUY, OrderType::LIMIT, 10000, 10};

    checkRefused(t.exchange.submit(badlyFormed), RejectReason::INVALID_SYMBOL);
    checkRefused(t.exchange.submit(noMarket), RejectReason::UNKNOWN_SYMBOL);
}

TEST_CASE("A quantity below 1 or above the limit is refused") {
    TestExchange t;
    setUp(t);

    for (Quantity quantity : {Quantity{0}, Quantity{-1}, kMaxQuantity + 1}) {
        INFO("quantity = " << quantity);
        checkRefused(t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 1, quantity)),
                     RejectReason::INVALID_QUANTITY);
    }
    checkNothingChanged(t);
}

TEST_CASE("Quantities from 1 to the limit are accepted") {
    TestExchange t;
    setUp(t);
    t.exchange.depositShares(DepositShares{kBob, "ACME", kMaxQuantity});

    CHECK_FALSE(t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 1, 1))
                    .reject.has_value());
    CHECK_FALSE(t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::SELL, 1, kMaxQuantity))
                    .reject.has_value());
}

TEST_CASE("A limit price below 1 or above the limit is refused") {
    TestExchange t;
    setUp(t);

    for (Ticks price : {Ticks{0}, Ticks{-1}, kMaxPrice + 1}) {
        INFO("price = " << price);
        checkRefused(t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, price, 10)),
                     RejectReason::INVALID_PRICE);
    }
    checkNothingChanged(t);
}

TEST_CASE("Limit prices from 1 to the limit are accepted") {
    TestExchange t;
    setUp(t);

    CHECK_FALSE(t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 1, 1))
                    .reject.has_value());
    CHECK_FALSE(t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::SELL, kMaxPrice, 1))
                    .reject.has_value());
}

TEST_CASE("A market order with a price set is refused") {
    TestExchange t;
    setUp(t);

    checkRefused(t.exchange.submit(marketOrder(kAlice, "a-1", OrderSide::BUY, 10100, 10)),
                 RejectReason::INVALID_PRICE);
    checkNothingChanged(t);
}

TEST_CASE("A trader with the most open orders allowed cannot place another") {
    TestExchange t;
    setUp(t);
    for (size_t i = 0; i < kMaxOpenOrders; ++i) {
        REQUIRE_FALSE(t.exchange
                          .submit(limitOrder(kAlice, "a-" + std::to_string(i),
                                             OrderSide::BUY, 1, 1))
                          .reject.has_value());
    }
    REQUIRE(t.exchange.openOrders(kAlice).size() == kMaxOpenOrders);
    t.events.clear();

    // This order also needs more cash than Alice has, but the open order limit is
    // checked first.
    SubmitOrder one_too_many = limitOrder(kAlice, "one-too-many", OrderSide::BUY, 10000, 100);
    checkRefused(t.exchange.submit(one_too_many), RejectReason::TOO_MANY_OPEN_ORDERS);

    checkRejectedEvent(t, one_too_many, RejectReason::TOO_MANY_OPEN_ORDERS);
    CHECK(t.exchange.openOrders(kAlice).size() == kMaxOpenOrders);
}

// ---------------------------------------------------------------------------------
// Refused: not enough money

TEST_CASE("A buy that costs more than the available cash is refused, and says by how much") {
    TestExchange t;
    setUp(t);
    SubmitOrder order = limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 20);   // 2,020.00

    SubmitResult result = t.exchange.submit(order);

    checkRefused(result, RejectReason::INSUFFICIENT_CASH);
    CHECK(result.reject->required == 202000);
    CHECK(result.reject->available == 200000);
    checkRejectedEvent(t, order, RejectReason::INSUFFICIENT_CASH);
    checkNothingChanged(t);
}

TEST_CASE("A buy can use all of the available cash") {
    TestExchange t;
    setUp(t);

    SubmitResult result =
        t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 20));   // exactly 2,000.00

    CHECK_FALSE(result.reject.has_value());
    CHECK(t.exchange.account(kAlice)->cash.available() == 0);
    CHECK(t.exchange.account(kAlice)->cash.reserved() == 200000);
}

TEST_CASE("Cash that is already set aside for one order cannot be used for another") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 15));       // 1,500.00

    SubmitResult result =
        t.exchange.submit(limitOrder(kAlice, "a-2", OrderSide::BUY, 10000, 6));    // needs 600.00

    checkRefused(result, RejectReason::INSUFFICIENT_CASH);
    CHECK(result.reject->required == 60000);
    CHECK(result.reject->available == 50000);
}

TEST_CASE("A sell of more shares than are available is refused, and says by how much") {
    TestExchange t;
    setUp(t);
    SubmitOrder order = limitOrder(kBob, "b-1", OrderSide::SELL, 10100, 11);

    SubmitResult result = t.exchange.submit(order);

    checkRefused(result, RejectReason::INSUFFICIENT_SHARES);
    CHECK(result.reject->required == 11);
    CHECK(result.reject->available == 10);
    checkRejectedEvent(t, order, RejectReason::INSUFFICIENT_SHARES);
    checkNothingChanged(t);
}

TEST_CASE("A sell can use all of the available shares") {
    TestExchange t;
    setUp(t);

    SubmitResult result = t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10100, 10));

    CHECK_FALSE(result.reject.has_value());
    CHECK(t.exchange.account(kBob)->shares.at("ACME").available() == 0);
    CHECK(t.exchange.account(kBob)->shares.at("ACME").reserved() == 10);
}

TEST_CASE("Shares that are already set aside for one order cannot be sold again") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10100, 6));

    SubmitResult result = t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::SELL, 10100, 6));

    checkRefused(result, RejectReason::INSUFFICIENT_SHARES);
    CHECK(result.reject->required == 6);
    CHECK(result.reject->available == 4);
}

TEST_CASE("A refused sell by someone who holds none of the symbol adds nothing to their account") {
    TestExchange t;
    setUp(t);

    SubmitResult result = t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::SELL, 10100, 1));

    checkRefused(result, RejectReason::INSUFFICIENT_SHARES);
    CHECK(result.reject->required == 1);
    CHECK(result.reject->available == 0);
    CHECK(t.exchange.account(kAlice)->shares.empty());
}

// ---------------------------------------------------------------------------------
// The order the checks are made in

TEST_CASE("Checks run in order: halted, client ID, symbol, quantity, price, open orders") {
    TestExchange t;
    setUp(t);

    // Everything is wrong, and trading is halted: that is reported first.
    t.exchange.setHalted(SetHalted{true});
    SubmitOrder everything{kAlice, "", "acme", OrderSide::BUY, OrderType::LIMIT, 0, 0};
    CHECK(reasonOf(t.exchange.submit(everything)) == RejectReason::HALTED);
    t.exchange.setHalted(SetHalted{false});

    // Each fix reveals the next problem.
    CHECK(reasonOf(t.exchange.submit(everything)) == RejectReason::INVALID_CLIENT_ID);
    everything.clientOrderId = "a-1";
    CHECK(reasonOf(t.exchange.submit(everything)) == RejectReason::INVALID_SYMBOL);
    everything.symbol = "ZZZ";
    CHECK(reasonOf(t.exchange.submit(everything)) == RejectReason::UNKNOWN_SYMBOL);
    everything.symbol = "ACME";
    CHECK(reasonOf(t.exchange.submit(everything)) == RejectReason::INVALID_QUANTITY);
    everything.quantity = 10;
    CHECK(reasonOf(t.exchange.submit(everything)) == RejectReason::INVALID_PRICE);
    everything.price = 20100;                    // 10 shares at 201.00 is 2,010.00: too dear
    CHECK(reasonOf(t.exchange.submit(everything)) == RejectReason::INSUFFICIENT_CASH);
}

// ---------------------------------------------------------------------------------
// Refused orders are forgotten

TEST_CASE("A refused order can be fixed and sent again with the same client order ID") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 20));       // too dear

    SubmitResult fixed = t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10));

    CHECK_FALSE(fixed.reject.has_value());
    CHECK_FALSE(fixed.duplicate);
}

// ---------------------------------------------------------------------------------
// Accepted: a limit order that rests

TEST_CASE("A limit buy that nothing can trade with rests in the book") {
    TestExchange t;
    setUp(t);

    SubmitResult result = t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10));

    CHECK_FALSE(result.reject.has_value());
    CHECK(result.order == 1);
    CHECK(result.status == OrderStatus::PENDING);
    CHECK(result.filled == 0);
    CHECK(result.remaining == 10);
    CHECK(result.executions.empty());
    CHECK_FALSE(result.duplicate);
    CHECK(t.exchange.markets()[0].bestBid == Ticks{10000});
}

TEST_CASE("A limit buy sets aside price times quantity in cash") {
    TestExchange t;
    setUp(t);

    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10));       // 1,000.00

    auto alice = t.exchange.account(kAlice);
    CHECK(alice->cash.available() == 100000);
    CHECK(alice->cash.reserved() == 100000);
    CHECK(alice->cash.total() == 200000);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("A limit sell sets aside the shares") {
    TestExchange t;
    setUp(t);

    SubmitResult result = t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10100, 4));

    CHECK_FALSE(result.reject.has_value());
    CHECK(result.remaining == 4);
    auto bob = t.exchange.account(kBob);
    CHECK(bob->shares.at("ACME").available() == 6);
    CHECK(bob->shares.at("ACME").reserved() == 4);
    CHECK(bob->cash.total() == 0);
    CHECK(t.exchange.markets()[0].bestAsk == Ticks{10100});
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("Order numbers count up across all traders") {
    TestExchange t;
    setUp(t);

    SubmitResult first = t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 1));
    SubmitResult second = t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10100, 1));
    SubmitResult third = t.exchange.submit(limitOrder(kAlice, "a-2", OrderSide::BUY, 10000, 1));

    CHECK(first.order == 1);
    CHECK(second.order == 2);
    CHECK(third.order == 3);
}

TEST_CASE("An accepted order is listed in its trader's open orders") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10));

    auto orders = t.exchange.openOrders(kAlice);

    REQUIRE(orders.size() == 1);
    CHECK(orders[0].id == 1);
    CHECK(orders[0].account == kAlice);
    CHECK(orders[0].symbol == "ACME");
    CHECK(orders[0].side == OrderSide::BUY);
    CHECK(orders[0].type == OrderType::LIMIT);
    CHECK(orders[0].limitPrice == 10000);
    CHECK(orders[0].original == 10);
    CHECK(orders[0].remaining == 10);
    CHECK(orders[0].reserved == 100000);
    CHECK(t.exchange.openOrders(kBob).empty());
}

TEST_CASE("Open orders are listed lowest order number first, and an unknown account has none") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 1));
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10100, 1));
    t.exchange.submit(limitOrder(kAlice, "a-2", OrderSide::BUY, 9900, 1));

    auto orders = t.exchange.openOrders(kAlice);

    REQUIRE(orders.size() == 2);
    CHECK(orders[0].id == 1);
    CHECK(orders[1].id == 3);
    CHECK(t.exchange.openOrders(99).empty());
}

TEST_CASE("An accepted order announces a private OrderAccepted") {
    TestExchange t;
    setUp(t);
    SubmitOrder order = limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10);

    t.exchange.submit(order);

    REQUIRE(t.events.size() == 1);
    CHECK(t.events[0].audience == kAlice);
    REQUIRE(isKind<OrderAccepted>(t.events[0]));
    CHECK(bodyAs<OrderAccepted>(t.events[0]).order == 1);
    CHECK(bodyAs<OrderAccepted>(t.events[0]).request == order);
}

// ---------------------------------------------------------------------------------
// Retries

TEST_CASE("The same request sent again gets the original reply and does nothing") {
    TestExchange t;
    setUp(t);
    SubmitOrder order = limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10);
    SubmitResult first = t.exchange.submit(order);
    t.events.clear();

    SubmitResult again = t.exchange.submit(order);

    CHECK_FALSE(first.duplicate);
    CHECK_FALSE(again.reject.has_value());
    CHECK(again.duplicate);
    CHECK(again.order == first.order);
    CHECK(again.status == first.status);
    CHECK(again.remaining == first.remaining);
    CHECK(t.events.empty());                                         // nothing new announced
    CHECK(t.exchange.openOrders(kAlice).size() == 1);                // no second order
    CHECK(t.exchange.account(kAlice)->cash.reserved() == 100000);    // no second reservation
}

TEST_CASE("The same client order ID for a different request is refused") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10));
    t.events.clear();
    SubmitOrder different = limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 5);

    checkRefused(t.exchange.submit(different), RejectReason::CLIENT_ID_REUSED);

    checkRejectedEvent(t, different, RejectReason::CLIENT_ID_REUSED);
    CHECK(t.exchange.openOrders(kAlice).size() == 1);
    CHECK(t.exchange.account(kAlice)->cash.reserved() == 100000);
}

TEST_CASE("Different traders can use the same client order ID") {
    TestExchange t;
    setUp(t);

    SubmitResult alice = t.exchange.submit(limitOrder(kAlice, "x-1", OrderSide::BUY, 10000, 1));
    SubmitResult bob = t.exchange.submit(limitOrder(kBob, "x-1", OrderSide::SELL, 10100, 1));

    CHECK_FALSE(alice.reject.has_value());
    CHECK_FALSE(bob.reject.has_value());
    CHECK_FALSE(alice.duplicate);
    CHECK_FALSE(bob.duplicate);
    CHECK(alice.order != bob.order);
}

// ---------------------------------------------------------------------------------
// A whole story

TEST_CASE("Story: Alice's order is too big, so she halves it and sends it again") {
    TestExchange t;
    setUp(t);

    // She wants 25 shares at 100.00 but has only 2,000.00.
    SubmitResult tooBig = t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 25));
    REQUIRE(tooBig.reject.has_value());
    CHECK(tooBig.reject->reason == RejectReason::INSUFFICIENT_CASH);
    CHECK(tooBig.reject->required == 250000);
    CHECK(tooBig.reject->available == 200000);

    // She sends 12 with the same ID. Nothing was remembered, so it is a new order.
    SubmitResult fixed = t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 12));
    CHECK_FALSE(fixed.reject.has_value());
    CHECK(fixed.order == 1);

    // Her reply is lost, so she sends it again. She gets the same answer, once only.
    SubmitResult retry = t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 12));
    CHECK(retry.duplicate);
    CHECK(retry.order == 1);

    auto alice = t.exchange.account(kAlice);
    CHECK(alice->cash.available() == 80000);       // 1,200.00 is set aside, once
    CHECK(alice->cash.reserved() == 120000);
    CHECK(t.exchange.openOrders(kAlice).size() == 1);

    // Her private news: the refusal, then the acceptance. Nothing for the retry.
    REQUIRE(t.events.size() == 2);
    CHECK(isKind<OrderRejected>(t.events[0]));
    CHECK(isKind<OrderAccepted>(t.events[1]));
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}
