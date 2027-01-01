// ----- Tests for Exchange::submit ------------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Checks what happens when a trader places an order: every reason it can
//           be refused, that a refusal changes nothing, that a retry gets the
//           original reply, that an order which rests in the book has the right
//           money set aside, that an order which trades moves the cash and shares,
//           hands back any price improvement, and announces each trade, and that a
//           market order trades what it can and cancels the rest.
//           Every test starts with the same market: Alice (account 1) has 2,000.00
//           in cash, Bob (account 2) has 10 ACME shares, and ACME has a market.
//           Amounts are whole numbers: ticks for cash (100 ticks = 1.00) and shares
//           for stock.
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

// Bob has two sells resting: 3 shares at 100.00 and 5 shares at 101.00.
void restTwoSells(TestExchange& t) {
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 3));
    t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::SELL, 10100, 5));
}

// All the cash held by Alice and Bob together.
Ticks totalCash(const TestExchange& t) {
    return t.exchange.account(kAlice)->cash.total() + t.exchange.account(kBob)->cash.total();
}

// All the ACME shares held by Alice and Bob together. Alice has no ACME balance until
// she first receives some.
Quantity totalShares(const TestExchange& t) {
    Quantity total = t.exchange.account(kBob)->shares.at("ACME").total();
    auto alice = t.exchange.account(kAlice);
    if (alice->shares.count("ACME") > 0) total += alice->shares.at("ACME").total();
    return total;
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

// ---------------------------------------------------------------------------------
// Trading: a buy meets a resting sell

TEST_CASE("A buy that meets a resting sell trades at the resting price") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10050, 4));

    SubmitResult result = t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 10));

    CHECK_FALSE(result.reject.has_value());
    CHECK(result.order == 2);
    CHECK(result.status == OrderStatus::PARTIAL);
    CHECK(result.filled == 4);
    CHECK(result.remaining == 6);                   // 6 are resting in the book
    REQUIRE(result.executions.size() == 1);
    CHECK(result.executions[0].price == 10050);     // Bob's price, not Alice's limit
    CHECK(result.executions[0].quantity == 4);
}

TEST_CASE("The buyer pays the resting price and gets back the difference to her limit") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10050, 4));

    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 10));

    // She set aside 1,010.00. The 4 shares cost 402.00, and she paid 2.00 less than her
    // limit, so 2.00 comes back. The other 6 shares keep 606.00 set aside.
    auto alice = t.exchange.account(kAlice);
    CHECK(alice->cash.available() == 99200);
    CHECK(alice->cash.reserved() == 60600);
    CHECK(alice->shares.at("ACME").available() == 4);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("The seller receives the cash and gives up the reserved shares") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10050, 4));

    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 10));

    auto bob = t.exchange.account(kBob);
    CHECK(bob->cash.available() == 40200);
    CHECK(bob->shares.at("ACME").available() == 6);
    CHECK(bob->shares.at("ACME").reserved() == 0);
}

TEST_CASE("A filled order is closed, and a partly filled one keeps its remainder") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10050, 4));

    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 10));

    CHECK(t.exchange.openOrders(kBob).empty());     // all 4 sold
    auto orders = t.exchange.openOrders(kAlice);
    REQUIRE(orders.size() == 1);
    CHECK(orders[0].id == 2);
    CHECK(orders[0].original == 10);
    CHECK(orders[0].remaining == 6);
    CHECK(orders[0].reserved == 60600);             // 6 shares at her 101.00 limit
}

TEST_CASE("A trade updates the market's last price, volume and best prices") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10050, 4));

    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 10));

    auto market = t.exchange.markets()[0];
    CHECK(market.lastPrice == Ticks{10050});
    CHECK(market.volume == 4);
    CHECK(market.bestBid == Ticks{10100});          // Alice's remaining 6
    CHECK_FALSE(market.bestAsk.has_value());        // Bob's order is gone
}

TEST_CASE("A trade is announced: the maker, then the taker, then a public print") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10050, 4));
    t.events.clear();

    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 10));

    REQUIRE(t.events.size() == 4);

    CHECK(t.events[0].audience == kAlice);
    REQUIRE(isKind<OrderAccepted>(t.events[0]));
    CHECK(bodyAs<OrderAccepted>(t.events[0]).order == 2);

    // Bob's order was already waiting, so he is the maker.
    CHECK(t.events[1].audience == kBob);
    REQUIRE(isKind<OrderFilled>(t.events[1]));
    const OrderFilled& makerFill = bodyAs<OrderFilled>(t.events[1]);
    CHECK(makerFill.order == 1);
    CHECK(makerFill.symbol == "ACME");
    CHECK(makerFill.side == OrderSide::SELL);
    CHECK(makerFill.price == 10050);
    CHECK(makerFill.quantity == 4);
    CHECK(makerFill.remaining == 0);
    CHECK(makerFill.liquidity == Liquidity::MAKER);

    // Alice's order arrived, so she is the taker.
    CHECK(t.events[2].audience == kAlice);
    REQUIRE(isKind<OrderFilled>(t.events[2]));
    const OrderFilled& takerFill = bodyAs<OrderFilled>(t.events[2]);
    CHECK(takerFill.order == 2);
    CHECK(takerFill.side == OrderSide::BUY);
    CHECK(takerFill.price == 10050);
    CHECK(takerFill.quantity == 4);
    CHECK(takerFill.remaining == 6);
    CHECK(takerFill.liquidity == Liquidity::TAKER);

    // Everyone sees the trade, with no names.
    CHECK_FALSE(t.events[3].audience.has_value());
    REQUIRE(isKind<TradePrint>(t.events[3]));
    const TradePrint& print = bodyAs<TradePrint>(t.events[3]);
    CHECK(print.symbol == "ACME");
    CHECK(print.price == 10050);
    CHECK(print.quantity == 4);
    CHECK(print.aggressor == OrderSide::BUY);
}

TEST_CASE("A buy that is only partly filled by a big sell leaves the sell resting") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 5));          // 5 for sale

    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10200, 2));         // she wants 2

    // Alice's order is filled completely and closed. She set aside 204.00, paid
    // 200.00, and got the 4.00 difference back.
    auto alice = t.exchange.account(kAlice);
    CHECK(alice->cash.available() == 180000);
    CHECK(alice->cash.reserved() == 0);
    CHECK(alice->shares.at("ACME").available() == 2);
    CHECK(t.exchange.openOrders(kAlice).empty());

    // Bob's order still has 3 to sell, with 3 shares still set aside.
    auto bob = t.exchange.account(kBob);
    CHECK(bob->cash.available() == 20000);
    CHECK(bob->shares.at("ACME").available() == 5);
    CHECK(bob->shares.at("ACME").reserved() == 3);
    auto orders = t.exchange.openOrders(kBob);
    REQUIRE(orders.size() == 1);
    CHECK(orders[0].original == 5);
    CHECK(orders[0].remaining == 3);
    CHECK(orders[0].reserved == 3);
    CHECK(t.exchange.markets()[0].bestAsk == Ticks{10000});
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

// ---------------------------------------------------------------------------------
// Trading: a sell meets a resting buy

TEST_CASE("A sell that meets a resting buy trades at the buyer's price") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10));        // rests
    t.events.clear();

    SubmitResult result = t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 9900, 4));

    CHECK(result.status == OrderStatus::FILLED);
    CHECK(result.filled == 4);
    CHECK(result.remaining == 0);
    REQUIRE(result.executions.size() == 1);
    CHECK(result.executions[0].price == 10000);     // Alice was waiting at 100.00
    CHECK(result.executions[0].quantity == 4);

    auto bob = t.exchange.account(kBob);
    CHECK(bob->cash.available() == 40000);          // better than the 99.00 he asked for
    CHECK(bob->shares.at("ACME").available() == 6);
    CHECK(bob->shares.at("ACME").reserved() == 0);
    CHECK(t.exchange.openOrders(kBob).empty());

    // Alice's order was at her limit, so there is nothing to hand back.
    auto alice = t.exchange.account(kAlice);
    CHECK(alice->cash.available() == 100000);
    CHECK(alice->cash.reserved() == 60000);         // 6 shares still wanted at 100.00
    CHECK(alice->shares.at("ACME").available() == 4);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("When a sell arrives, the waiting buyer is the maker and the seller the taker") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10));
    t.events.clear();

    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 9900, 4));

    REQUIRE(t.events.size() == 4);
    CHECK(isKind<OrderAccepted>(t.events[0]));
    CHECK(t.events[1].audience == kAlice);
    CHECK(bodyAs<OrderFilled>(t.events[1]).liquidity == Liquidity::MAKER);
    CHECK(bodyAs<OrderFilled>(t.events[1]).remaining == 6);
    CHECK(t.events[2].audience == kBob);
    CHECK(bodyAs<OrderFilled>(t.events[2]).liquidity == Liquidity::TAKER);
    CHECK(bodyAs<OrderFilled>(t.events[2]).remaining == 0);
    CHECK(bodyAs<TradePrint>(t.events[3]).aggressor == OrderSide::SELL);
}

// ---------------------------------------------------------------------------------
// Trading: one order meets several

TEST_CASE("A big buy works through the cheapest sells first, at each one's own price") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 3));
    t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::SELL, 10100, 5));

    SubmitResult result = t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10200, 8));

    CHECK(result.status == OrderStatus::FILLED);
    CHECK(result.filled == 8);
    CHECK(result.remaining == 0);
    REQUIRE(result.executions.size() == 2);
    CHECK(result.executions[0].price == 10000);
    CHECK(result.executions[0].quantity == 3);
    CHECK(result.executions[1].price == 10100);
    CHECK(result.executions[1].quantity == 5);
}

TEST_CASE("After a buy works through several sells, every price difference comes back") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 3));
    t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::SELL, 10100, 5));

    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10200, 8));

    // She set aside 8 x 102.00 = 816.00. She paid 300.00 + 505.00 = 805.00, and
    // got back 6.00 + 5.00 for paying under her limit. Nothing is left set aside.
    auto alice = t.exchange.account(kAlice);
    CHECK(alice->cash.available() == 119500);
    CHECK(alice->cash.reserved() == 0);
    CHECK(alice->shares.at("ACME").available() == 8);

    auto bob = t.exchange.account(kBob);
    CHECK(bob->cash.available() == 80500);
    CHECK(bob->shares.at("ACME").available() == 2);
    CHECK(bob->shares.at("ACME").reserved() == 0);

    CHECK(t.exchange.openOrders(kAlice).empty());
    CHECK(t.exchange.openOrders(kBob).empty());
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("Each trade of a big order is announced in turn") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 3));
    t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::SELL, 10100, 5));
    t.events.clear();

    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10200, 8));

    // One OrderAccepted, then three events for each of the two trades.
    REQUIRE(t.events.size() == 7);
    CHECK(isKind<OrderAccepted>(t.events[0]));

    CHECK(t.events[1].audience == kBob);
    CHECK(bodyAs<OrderFilled>(t.events[1]).price == 10000);
    CHECK(t.events[2].audience == kAlice);
    CHECK(bodyAs<OrderFilled>(t.events[2]).remaining == 5);      // 5 of her 8 still to fill
    CHECK(isKind<TradePrint>(t.events[3]));

    CHECK(t.events[4].audience == kBob);
    CHECK(bodyAs<OrderFilled>(t.events[4]).price == 10100);
    CHECK(t.events[5].audience == kAlice);
    CHECK(bodyAs<OrderFilled>(t.events[5]).remaining == 0);
    CHECK(isKind<TradePrint>(t.events[6]));
}

TEST_CASE("Orders at the same price trade in the order they arrived") {
    TestExchange t;
    setUp(t);
    t.exchange.openAccount(OpenAccount{"carol"});                       // account 3
    t.exchange.depositShares(DepositShares{3, "ACME", 5});
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 3));   // first
    t.exchange.submit(limitOrder(3, "c-1", OrderSide::SELL, 10000, 3));      // second

    SubmitResult result = t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 3));

    REQUIRE(result.executions.size() == 1);
    CHECK(t.exchange.account(kBob)->cash.available() == 30000);         // Bob was first
    CHECK(t.exchange.account(3)->cash.available() == 0);
    CHECK(t.exchange.openOrders(kBob).empty());
    CHECK(t.exchange.openOrders(3).size() == 1);                        // Carol still waits
}

// ---------------------------------------------------------------------------------
// Trading: retries and self-trades

TEST_CASE("A retry of an order that traded gets the same reply and trades nothing more") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10050, 4));
    SubmitOrder order = limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 10);
    SubmitResult first = t.exchange.submit(order);
    t.events.clear();

    SubmitResult again = t.exchange.submit(order);

    CHECK(again.duplicate);
    CHECK(again.filled == first.filled);
    CHECK(again.remaining == first.remaining);
    REQUIRE(again.executions.size() == 1);
    CHECK(again.executions[0].price == 10050);
    CHECK(t.events.empty());
    CHECK(t.exchange.account(kBob)->cash.available() == 40200);         // paid once only
    CHECK(t.exchange.markets()[0].volume == 4);
}

TEST_CASE("A trader can trade with herself and the books still add up") {
    TestExchange t;
    setUp(t);
    t.exchange.depositShares(DepositShares{kAlice, "ACME", 10});
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::SELL, 10000, 5));
    t.events.clear();

    SubmitResult result = t.exchange.submit(limitOrder(kAlice, "a-2", OrderSide::BUY, 10000, 5));

    CHECK(result.status == OrderStatus::FILLED);
    auto alice = t.exchange.account(kAlice);
    CHECK(alice->cash.available() == 200000);                           // paid herself
    CHECK(alice->cash.reserved() == 0);
    CHECK(alice->shares.at("ACME").available() == 10);
    CHECK(alice->shares.at("ACME").reserved() == 0);
    CHECK(t.exchange.openOrders(kAlice).empty());
    CHECK(t.exchange.markets()[0].volume == 5);                         // it still counts
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());

    // Alice is told twice, once as the maker and once as the taker.
    REQUIRE(t.events.size() == 4);
    CHECK(t.events[1].audience == kAlice);
    CHECK(t.events[2].audience == kAlice);
}

// ---------------------------------------------------------------------------------
// Recent trades

TEST_CASE("recentTrades lists public trades newest first, without any names") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 3));
    t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::SELL, 10100, 5));
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10200, 8));

    auto trades = t.exchange.recentTrades("ACME", 10);

    REQUIRE(trades.size() == 2);
    CHECK(trades[0].price == 10100);                // the later trade first
    CHECK(trades[0].quantity == 5);
    CHECK(trades[0].aggressor == OrderSide::BUY);
    CHECK(trades[1].price == 10000);
    CHECK(trades[1].quantity == 3);
}

TEST_CASE("recentTrades honours its limit, and an unknown symbol has none") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 3));
    t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::SELL, 10100, 5));
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10200, 8));

    auto latest = t.exchange.recentTrades("ACME", 1);

    REQUIRE(latest.size() == 1);
    CHECK(latest[0].price == 10100);
    CHECK(t.exchange.recentTrades("ACME", 0).empty());
    CHECK(t.exchange.recentTrades("ZZZ", 10).empty());
}

TEST_CASE("Only the latest trades are kept for each market") {
    TestExchange t;
    setUp(t);
    t.exchange.depositCash(DepositCash{kAlice, 20000000});
    t.exchange.depositShares(DepositShares{kBob, "ACME", 2000});
    const size_t total = kMaxRecentTrades + 5;
    for (size_t i = 0; i < total; ++i) {
        const Ticks price = 10000 + static_cast<Ticks>(i);      // a different price each time
        t.exchange.submit(limitOrder(kBob, "b-" + std::to_string(i), OrderSide::SELL, price, 1));
        t.exchange.submit(limitOrder(kAlice, "a-" + std::to_string(i), OrderSide::BUY, price, 1));
    }

    auto trades = t.exchange.recentTrades("ACME", total);

    REQUIRE(trades.size() == kMaxRecentTrades);
    CHECK(trades.front().price == 10000 + static_cast<Ticks>(total - 1));    // the newest
    CHECK(trades.back().price == 10005);                                      // the first 5 are gone
    CHECK(t.exchange.markets()[0].volume == static_cast<Quantity>(total));   // volume counts them all
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

// ---------------------------------------------------------------------------------
// A whole story

TEST_CASE("Story: Bob sells 4, Alice buys 10, and the money adds up at every step") {
    TestExchange t;
    setUp(t);
    REQUIRE(totalCash(t) == 200000);
    REQUIRE(totalShares(t) == 10);

    // Bob offers 4 at 100.50: 4 of his 10 shares are set aside.
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10050, 4));
    CHECK(t.exchange.account(kBob)->shares.at("ACME").available() == 6);
    CHECK(t.exchange.account(kBob)->shares.at("ACME").reserved() == 4);
    CHECK(totalCash(t) == 200000);
    CHECK(totalShares(t) == 10);

    // Alice bids for 10 at up to 101.00. 4 trade at 100.50 and 6 rest.
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10100, 10));
    auto alice = t.exchange.account(kAlice);
    auto bob = t.exchange.account(kBob);
    CHECK(alice->cash.available() == 99200);                            // 992.00
    CHECK(alice->cash.reserved() == 60600);                             // 606.00
    CHECK(alice->shares.at("ACME").total() == 4);
    CHECK(bob->cash.available() == 40200);                              // 402.00
    CHECK(bob->shares.at("ACME").available() == 6);
    CHECK(bob->shares.at("ACME").reserved() == 0);
    CHECK(totalCash(t) == 200000);                                       // nothing created or lost
    CHECK(totalShares(t) == 10);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

// ---------------------------------------------------------------------------------
// Market orders: a buy

TEST_CASE("A market buy that the book can fill completely pays each price in turn") {
    TestExchange t;
    setUp(t);
    restTwoSells(t);

    SubmitResult result = t.exchange.submit(marketOrder(kAlice, "a-1", OrderSide::BUY, 0, 6));

    CHECK(result.status == OrderStatus::FILLED);
    CHECK(result.filled == 6);
    CHECK(result.remaining == 0);
    REQUIRE(result.executions.size() == 2);
    CHECK(result.executions[0].price == 10000);
    CHECK(result.executions[0].quantity == 3);
    CHECK(result.executions[1].price == 10100);
    CHECK(result.executions[1].quantity == 3);

    // 3 x 100.00 + 3 x 101.00 = 603.00, exactly what was set aside, so nothing comes back.
    auto alice = t.exchange.account(kAlice);
    CHECK(alice->cash.available() == 139700);
    CHECK(alice->cash.reserved() == 0);
    CHECK(alice->shares.at("ACME").available() == 6);
    CHECK(t.exchange.openOrders(kAlice).empty());

    auto bob = t.exchange.account(kBob);
    CHECK(bob->cash.available() == 60300);
    auto bobsOrders = t.exchange.openOrders(kBob);
    REQUIRE(bobsOrders.size() == 1);
    CHECK(bobsOrders[0].remaining == 2);                    // 2 of the 5 at 101.00 are left

    auto market = t.exchange.markets()[0];
    CHECK(market.lastPrice == Ticks{10100});
    CHECK(market.volume == 6);
    CHECK(market.bestAsk == Ticks{10100});
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("A market buy that is filled completely announces no cancel") {
    TestExchange t;
    setUp(t);
    restTwoSells(t);
    t.events.clear();

    t.exchange.submit(marketOrder(kAlice, "a-1", OrderSide::BUY, 0, 6));

    // OrderAccepted, then three events for each of the two trades.
    REQUIRE(t.events.size() == 7);
    for (const Event& event : t.events) CHECK_FALSE(isKind<OrderCancelled>(event));
}

TEST_CASE("Story: a market buy for more than the book holds trades what exists and cancels the rest") {
    TestExchange t;
    setUp(t);
    restTwoSells(t);                                         // 8 shares for sale in all
    t.events.clear();

    SubmitResult result = t.exchange.submit(marketOrder(kAlice, "a-1", OrderSide::BUY, 0, 10));

    CHECK_FALSE(result.reject.has_value());
    CHECK(result.order == 3);
    CHECK(result.status == OrderStatus::CANCELLED);          // part of it was cancelled
    CHECK(result.filled == 8);
    CHECK(result.remaining == 2);                            // the cancelled part
    REQUIRE(result.executions.size() == 2);

    // Only the cost of the 8 shares that exist was set aside: 805.00, all of it spent.
    auto alice = t.exchange.account(kAlice);
    CHECK(alice->cash.available() == 119500);
    CHECK(alice->cash.reserved() == 0);
    CHECK(alice->shares.at("ACME").available() == 8);
    auto bob = t.exchange.account(kBob);
    CHECK(bob->cash.available() == 80500);
    CHECK(bob->shares.at("ACME").available() == 2);

    // A market order never rests: the book is empty again and Alice has no open orders.
    CHECK(t.exchange.openOrders(kAlice).empty());
    CHECK(t.exchange.openOrders(kBob).empty());
    CHECK_FALSE(t.exchange.markets()[0].bestBid.has_value());
    CHECK_FALSE(t.exchange.markets()[0].bestAsk.has_value());
    CHECK(t.exchange.markets()[0].volume == 8);

    // OrderAccepted, two trades of three events each, then the cancel.
    REQUIRE(t.events.size() == 8);
    CHECK(isKind<OrderAccepted>(t.events[0]));
    CHECK(t.events[7].audience == kAlice);
    REQUIRE(isKind<OrderCancelled>(t.events[7]));
    const OrderCancelled& cancelled = bodyAs<OrderCancelled>(t.events[7]);
    CHECK(cancelled.order == 3);
    CHECK(cancelled.symbol == "ACME");
    CHECK(cancelled.quantity == 2);
    CHECK(cancelled.reason == CancelReason::MARKET_REMAINDER);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("A market buy sets aside only the cost of the shares that exist") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 25000, 4));   // 4 at 250.00

    // She asks for 1,000 shares. Only 4 exist, costing 1,000.00, so that is all that
    // is needed, even though 1,000 shares would cost far more than she has.
    SubmitResult result = t.exchange.submit(marketOrder(kAlice, "a-1", OrderSide::BUY, 0, 1000));

    CHECK_FALSE(result.reject.has_value());
    CHECK(result.filled == 4);
    CHECK(result.remaining == 996);
    CHECK(t.exchange.account(kAlice)->cash.available() == 100000);
    CHECK(t.exchange.account(kAlice)->cash.reserved() == 0);
}

TEST_CASE("A market buy whose cost is more than the available cash is refused") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 25000, 10));  // 10 at 250.00
    t.events.clear();
    SubmitOrder order = marketOrder(kAlice, "a-1", OrderSide::BUY, 0, 10);   // costs 2,500.00

    SubmitResult result = t.exchange.submit(order);

    checkRefused(result, RejectReason::INSUFFICIENT_CASH);
    CHECK(result.reject->required == 250000);
    CHECK(result.reject->available == 200000);
    checkRejectedEvent(t, order, RejectReason::INSUFFICIENT_CASH);
    CHECK(t.exchange.account(kAlice)->cash.available() == 200000);
    CHECK(t.exchange.account(kBob)->shares.at("ACME").reserved() == 10);     // Bob's order untouched
}

TEST_CASE("A market buy that costs exactly all the available cash is accepted") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 25000, 10));

    SubmitResult result = t.exchange.submit(marketOrder(kAlice, "a-1", OrderSide::BUY, 0, 8));   // 2,000.00

    CHECK_FALSE(result.reject.has_value());
    CHECK(result.status == OrderStatus::FILLED);
    CHECK(t.exchange.account(kAlice)->cash.available() == 0);
    CHECK(t.exchange.account(kAlice)->shares.at("ACME").available() == 8);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

// ---------------------------------------------------------------------------------
// Market orders: a sell

TEST_CASE("A market sell that the bids can fill sells at the bidder's price") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 5));     // 5 wanted at 100.00

    SubmitResult result = t.exchange.submit(marketOrder(kBob, "b-1", OrderSide::SELL, 0, 3));

    CHECK(result.status == OrderStatus::FILLED);
    CHECK(result.filled == 3);
    REQUIRE(result.executions.size() == 1);
    CHECK(result.executions[0].price == 10000);

    auto bob = t.exchange.account(kBob);
    CHECK(bob->cash.available() == 30000);
    CHECK(bob->shares.at("ACME").available() == 7);
    CHECK(bob->shares.at("ACME").reserved() == 0);
    CHECK(t.exchange.openOrders(kBob).empty());

    auto orders = t.exchange.openOrders(kAlice);                                // 2 still wanted
    REQUIRE(orders.size() == 1);
    CHECK(orders[0].remaining == 2);
    CHECK(orders[0].reserved == 20000);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

TEST_CASE("A market sell for more than the bids want sells what it can and frees the rest") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 5));
    t.events.clear();

    SubmitResult result = t.exchange.submit(marketOrder(kBob, "b-1", OrderSide::SELL, 0, 8));

    CHECK(result.status == OrderStatus::CANCELLED);
    CHECK(result.filled == 5);
    CHECK(result.remaining == 3);

    // 8 shares were set aside, 5 sold, and the other 3 are free again.
    auto bob = t.exchange.account(kBob);
    CHECK(bob->cash.available() == 50000);
    CHECK(bob->shares.at("ACME").available() == 5);
    CHECK(bob->shares.at("ACME").reserved() == 0);
    CHECK(t.exchange.openOrders(kBob).empty());
    CHECK(t.exchange.openOrders(kAlice).empty());                               // her 5 were all filled

    // OrderAccepted, three events for the trade, then the cancel of the other 3.
    REQUIRE(t.events.size() == 5);
    CHECK(t.events[4].audience == kBob);
    REQUIRE(isKind<OrderCancelled>(t.events[4]));
    CHECK(bodyAs<OrderCancelled>(t.events[4]).quantity == 3);
    CHECK(bodyAs<OrderCancelled>(t.events[4]).reason == CancelReason::MARKET_REMAINDER);
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

// ---------------------------------------------------------------------------------
// Market orders: nothing to trade with

TEST_CASE("A market buy with no sells in the book is refused") {
    TestExchange t;
    setUp(t);
    t.events.clear();
    SubmitOrder order = marketOrder(kAlice, "a-1", OrderSide::BUY, 0, 5);

    checkRefused(t.exchange.submit(order), RejectReason::NO_LIQUIDITY);

    checkRejectedEvent(t, order, RejectReason::NO_LIQUIDITY);
    checkNothingChanged(t);
}

TEST_CASE("A market sell with no buys in the book is refused") {
    TestExchange t;
    setUp(t);
    t.events.clear();
    SubmitOrder order = marketOrder(kBob, "b-1", OrderSide::SELL, 0, 5);

    checkRefused(t.exchange.submit(order), RejectReason::NO_LIQUIDITY);

    checkRejectedEvent(t, order, RejectReason::NO_LIQUIDITY);
    checkNothingChanged(t);
}

TEST_CASE("Only the other side counts: resting buys do not give a market buy anything to trade with") {
    TestExchange t;
    setUp(t);
    t.exchange.submit(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 1));

    checkRefused(t.exchange.submit(marketOrder(kAlice, "a-2", OrderSide::BUY, 0, 2)),
                 RejectReason::NO_LIQUIDITY);
}

TEST_CASE("Whether there is anything to trade with is checked before the trader's means") {
    TestExchange t;
    setUp(t);

    // Alice has no ACME shares and the book is empty: there is nothing to trade with.
    CHECK(reasonOf(t.exchange.submit(marketOrder(kAlice, "a-1", OrderSide::SELL, 0, 1)))
          == RejectReason::NO_LIQUIDITY);

    // With a buyer in the book, the next problem is that she has no shares.
    t.exchange.submit(limitOrder(kAlice, "a-2", OrderSide::BUY, 10000, 1));
    CHECK(reasonOf(t.exchange.submit(marketOrder(kAlice, "a-3", OrderSide::SELL, 0, 1)))
          == RejectReason::INSUFFICIENT_SHARES);
}

// ---------------------------------------------------------------------------------
// Market orders: retries

TEST_CASE("A retry of a market order gets the same reply and trades nothing more") {
    TestExchange t;
    setUp(t);
    restTwoSells(t);
    SubmitOrder order = marketOrder(kAlice, "a-1", OrderSide::BUY, 0, 10);
    SubmitResult first = t.exchange.submit(order);
    t.events.clear();

    SubmitResult again = t.exchange.submit(order);

    CHECK(again.duplicate);
    CHECK(again.status == first.status);
    CHECK(again.filled == 8);
    CHECK(again.remaining == 2);
    CHECK(again.executions.size() == 2);
    CHECK(t.events.empty());
    CHECK(t.exchange.account(kAlice)->shares.at("ACME").available() == 8);   // bought once only
}
