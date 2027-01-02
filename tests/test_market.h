// ----- Test helpers for a standard market ----------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  tests/submit_tests.cpp and tests/cancel_tests.cpp.
//
// Function: A ready-made market for the order tests: Alice (account 1) with
//           2,000.00 in cash, Bob (account 2) with 10 ACME shares, and a market for
//           ACME. Also builders for limit and market orders, and checks that a
//           refused order was refused for the right reason and changed nothing.
//           Amounts are whole numbers: ticks for cash (100 ticks = 1.00) and
//           shares for stock.
// ---------------------------------------------------------------------------------

#pragma once

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <string>

#include "exchange.h"
#include "messages.h"
#include "test_exchange.h"
#include "types.h"


inline constexpr AccountId kAlice = 1;
inline constexpr AccountId kBob = 2;

// Alice has 2,000.00 in cash, Bob has 10 ACME shares, and ACME has a market. The
// events from this set-up are cleared, so a test sees only its own.
inline void setUp(TestExchange& t) {
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.openAccount(OpenAccount{"bob"});
    t.exchange.addSymbol(AddSymbol{"ACME"});
    t.exchange.depositCash(DepositCash{kAlice, 200000});
    t.exchange.depositShares(DepositShares{kBob, "ACME", 10});
    t.events.clear();
}

inline SubmitOrder limitOrder(AccountId account, const std::string& clientId, OrderSide side,
                       Ticks price, Quantity quantity) {
    return SubmitOrder{account, clientId, "ACME", side, OrderType::LIMIT, price, quantity};
}

inline SubmitOrder marketOrder(AccountId account, const std::string& clientId, OrderSide side,
                        Ticks price, Quantity quantity) {
    return SubmitOrder{account, clientId, "ACME", side, OrderType::MARKET, price, quantity};
}

// The order was refused for this reason.
inline void checkRefused(const SubmitResult& result, RejectReason reason) {
    REQUIRE(result.reject.has_value());
    CHECK(result.reject->reason == reason);
    CHECK(result.order == 0);
    CHECK(result.filled == 0);
    CHECK(result.remaining == 0);
    CHECK(result.executions.empty());
    CHECK_FALSE(result.duplicate);
}

// Why the order was refused. Fails the test, instead of reading garbage, if it was not.
inline RejectReason reasonOf(const SubmitResult& result) {
    REQUIRE(result.reject.has_value());
    return result.reject->reason;
}

// A refused order announces one private OrderRejected to its trader and nothing else.
inline void checkRejectedEvent(const TestExchange& t, const SubmitOrder& request,
                        RejectReason reason) {
    REQUIRE(t.events.size() == 1);
    CHECK(t.events[0].audience == request.account);
    REQUIRE(isKind<OrderRejected>(t.events[0]));
    CHECK(bodyAs<OrderRejected>(t.events[0]).request == request);
    CHECK(bodyAs<OrderRejected>(t.events[0]).reject.reason == reason);
}

// Bob has two sells resting: 3 shares at 100.00 and 5 shares at 101.00.
inline void restTwoSells(TestExchange& t) {
    t.exchange.submit(limitOrder(kBob, "b-1", OrderSide::SELL, 10000, 3));
    t.exchange.submit(limitOrder(kBob, "b-2", OrderSide::SELL, 10100, 5));
}

// All the cash held by Alice and Bob together.
inline Ticks totalCash(const TestExchange& t) {
    return t.exchange.account(kAlice)->cash.total() + t.exchange.account(kBob)->cash.total();
}

// All the ACME shares held by Alice and Bob together. Alice has no ACME balance until
// she first receives some.
inline Quantity totalShares(const TestExchange& t) {
    Quantity total = t.exchange.account(kBob)->shares.at("ACME").total();
    auto alice = t.exchange.account(kAlice);
    if (alice->shares.count("ACME") > 0) total += alice->shares.at("ACME").total();
    return total;
}

// Nobody's money, orders or prices have changed since setUp.
inline void checkNothingChanged(const TestExchange& t) {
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
