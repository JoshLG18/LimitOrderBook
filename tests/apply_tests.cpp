// ----- Tests for Exchange::apply -------------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Checks that apply() carries out each of the seven kinds of command by
//           calling the right method and returns that method's reply, and that the
//           same commands in the same order always give the same events and
//           balances, which is what replaying a saved log relies on. Amounts are
//           whole numbers: ticks for cash (100 ticks = 1.00) and shares for stock.
// ---------------------------------------------------------------------------------

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <variant>
#include <vector>

#include "exchange.h"
#include "messages.h"
#include "test_exchange.h"
#include "test_market.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// Each kind of command

TEST_CASE("apply carries out OpenAccount and replies with an AdminResult") {
    TestExchange t;

    CommandResult result = t.exchange.apply(OpenAccount{"alice"});

    REQUIRE(std::holds_alternative<AdminResult>(result));
    CHECK_FALSE(std::get<AdminResult>(result).reject.has_value());
    CHECK(std::get<AdminResult>(result).account == 1);
    CHECK(t.exchange.account(1)->name == "alice");
}

TEST_CASE("apply carries out AddSymbol") {
    TestExchange t;

    CommandResult result = t.exchange.apply(AddSymbol{"ACME"});

    REQUIRE(std::holds_alternative<AdminResult>(result));
    CHECK_FALSE(std::get<AdminResult>(result).reject.has_value());
    CHECK(t.exchange.markets().size() == 1);
}

TEST_CASE("apply carries out DepositCash and DepositShares") {
    TestExchange t;
    t.exchange.apply(OpenAccount{"alice"});
    t.exchange.apply(AddSymbol{"ACME"});

    CommandResult cash = t.exchange.apply(DepositCash{1, 200000});
    CommandResult shares = t.exchange.apply(DepositShares{1, "ACME", 10});

    REQUIRE(std::holds_alternative<AdminResult>(cash));
    REQUIRE(std::holds_alternative<AdminResult>(shares));
    CHECK_FALSE(std::get<AdminResult>(cash).reject.has_value());
    CHECK_FALSE(std::get<AdminResult>(shares).reject.has_value());
    CHECK(t.exchange.account(1)->cash.available() == 200000);
    CHECK(t.exchange.account(1)->shares.at("ACME").available() == 10);
}

TEST_CASE("apply carries out SetHalted") {
    TestExchange t;

    CommandResult result = t.exchange.apply(SetHalted{true});

    REQUIRE(std::holds_alternative<AdminResult>(result));
    CHECK(t.exchange.halted());
}

TEST_CASE("apply carries out SubmitOrder and replies with a SubmitResult") {
    TestExchange t;
    setUp(t);

    CommandResult result =
        t.exchange.apply(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10));

    REQUIRE(std::holds_alternative<SubmitResult>(result));
    const SubmitResult& submit = std::get<SubmitResult>(result);
    CHECK_FALSE(submit.reject.has_value());
    CHECK(submit.order == 1);
    CHECK(submit.remaining == 10);
    CHECK(t.exchange.openOrders(kAlice).size() == 1);
}

TEST_CASE("apply carries out CancelOrder and replies with a CancelResult") {
    TestExchange t;
    setUp(t);
    t.exchange.apply(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 10));

    CommandResult result = t.exchange.apply(CancelOrder{kAlice, 1});

    REQUIRE(std::holds_alternative<CancelResult>(result));
    CHECK(std::get<CancelResult>(result).cancelled == 10);
    CHECK(t.exchange.openOrders(kAlice).empty());
}

// ---------------------------------------------------------------------------------
// Refusals pass straight through

TEST_CASE("A refused command comes back as the same refusal") {
    TestExchange t;
    setUp(t);

    CommandResult deposit = t.exchange.apply(DepositCash{99, 1000});
    CommandResult order = t.exchange.apply(limitOrder(kAlice, "a-1", OrderSide::BUY, 10000, 999));
    CommandResult cancel = t.exchange.apply(CancelOrder{kAlice, 77});

    REQUIRE(std::holds_alternative<AdminResult>(deposit));
    CHECK(std::get<AdminResult>(deposit).reject->reason == RejectReason::UNKNOWN_ACCOUNT);
    REQUIRE(std::holds_alternative<SubmitResult>(order));
    CHECK(std::get<SubmitResult>(order).reject->reason == RejectReason::INSUFFICIENT_CASH);
    REQUIRE(std::holds_alternative<CancelResult>(cancel));
    CHECK(std::get<CancelResult>(cancel).reject->reason == RejectReason::UNKNOWN_ORDER);
}

// ---------------------------------------------------------------------------------
// The same commands always give the same result

namespace {

// A short day at the exchange: a market, two traders, and a few orders that trade,
// rest, are refused and are cancelled.
std::vector<Command> aShortDay() {
    std::vector<Command> commands;
    commands.push_back(OpenAccount{"alice"});
    commands.push_back(OpenAccount{"bob"});
    commands.push_back(AddSymbol{"ACME"});
    commands.push_back(DepositCash{1, 200000});
    commands.push_back(DepositShares{2, "ACME", 10});
    commands.push_back(limitOrder(2, "b-1", OrderSide::SELL, 10050, 4));
    commands.push_back(limitOrder(1, "a-1", OrderSide::BUY, 10100, 10));     // 4 trade, 6 rest
    commands.push_back(limitOrder(1, "a-2", OrderSide::BUY, 10100, 9999));   // refused
    commands.push_back(marketOrder(2, "b-2", OrderSide::SELL, 0, 3));        // 3 more trade
    commands.push_back(SetHalted{true});
    commands.push_back(limitOrder(1, "a-3", OrderSide::BUY, 9000, 1));       // refused: halted
    commands.push_back(SetHalted{false});
    commands.push_back(CancelOrder{1, 2});                                   // the 3 still resting
    return commands;
}

}  // namespace

TEST_CASE("Applying the same commands to two exchanges gives the same events") {
    TestExchange first;
    TestExchange second;

    for (const Command& command : aShortDay()) first.exchange.apply(command);
    for (const Command& command : aShortDay()) second.exchange.apply(command);

    REQUIRE(first.events.size() == second.events.size());
    REQUIRE(first.events.size() > 10);
    for (size_t i = 0; i < first.events.size(); ++i) {
        INFO("event " << i);
        CHECK(first.events[i].seq == second.events[i].seq);
        CHECK(first.events[i].audience == second.events[i].audience);
        CHECK(first.events[i].body.index() == second.events[i].body.index());
    }
}

TEST_CASE("Applying the same commands to two exchanges gives the same balances") {
    TestExchange first;
    TestExchange second;

    for (const Command& command : aShortDay()) first.exchange.apply(command);
    for (const Command& command : aShortDay()) second.exchange.apply(command);

    for (AccountId id : {AccountId{1}, AccountId{2}}) {
        INFO("account " << id);
        auto a = first.exchange.account(id);
        auto b = second.exchange.account(id);
        REQUIRE(a.has_value());
        REQUIRE(b.has_value());
        CHECK(a->cash.available() == b->cash.available());
        CHECK(a->cash.reserved() == b->cash.reserved());
        CHECK(a->shares.at("ACME").available() == b->shares.at("ACME").available());
        CHECK(a->shares.at("ACME").reserved() == b->shares.at("ACME").reserved());
    }
    CHECK(first.exchange.markets()[0].lastPrice == second.exchange.markets()[0].lastPrice);
    CHECK(first.exchange.markets()[0].volume == second.exchange.markets()[0].volume);
}

TEST_CASE("Applying commands gives the same result as calling the methods directly") {
    TestExchange viaApply;
    TestExchange direct;

    viaApply.exchange.apply(OpenAccount{"alice"});
    viaApply.exchange.apply(AddSymbol{"ACME"});
    viaApply.exchange.apply(DepositCash{1, 5000});
    direct.exchange.openAccount(OpenAccount{"alice"});
    direct.exchange.addSymbol(AddSymbol{"ACME"});
    direct.exchange.depositCash(DepositCash{1, 5000});

    REQUIRE(viaApply.events.size() == direct.events.size());
    CHECK(viaApply.exchange.account(1)->cash.available()
          == direct.exchange.account(1)->cash.available());
}

TEST_CASE("The books add up after every command of a short day") {
    TestExchange t;

    for (const Command& command : aShortDay()) {
        t.exchange.apply(command);
        REQUIRE_FALSE(t.exchange.findBrokenInvariant().has_value());
    }
}

TEST_CASE("Story: after the short day, the money and shares are where they should be") {
    TestExchange t;

    for (const Command& command : aShortDay()) t.exchange.apply(command);

    // Bob sold 4 at 100.50 and 3 more to Alice's resting buy at 101.00 = 402.00 + 303.00.
    auto bob = t.exchange.account(2);
    CHECK(bob->cash.available() == 70500);
    CHECK(bob->shares.at("ACME").available() == 3);
    // Alice bought those 7, and cancelled the 3 that were still resting.
    auto alice = t.exchange.account(1);
    CHECK(alice->shares.at("ACME").available() == 7);
    CHECK(alice->cash.available() == 129500);
    CHECK(alice->cash.reserved() == 0);
    CHECK(t.exchange.markets()[0].volume == 7);
    CHECK(t.exchange.openOrders(1).empty());
    CHECK(t.exchange.openOrders(2).empty());
}
