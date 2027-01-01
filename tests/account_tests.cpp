// ----- Tests for Account ---------------------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Checks what an Account keeps about one trader: the account number and
//           name, the cash balance, one share balance per symbol, the IDs of the
//           live orders, and the latest accepted orders it remembers so that a
//           retry can be answered again. Amounts are whole numbers: ticks for cash
//           (100 ticks = 1.00) and shares for stock.
// ---------------------------------------------------------------------------------

#include <catch2/catch_all.hpp>

#include <stdexcept>
#include <string>
#include <vector>

#include "account.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// A new Account

TEST_CASE("A new account has its number and name and nothing else") {
    Account alice(3, "alice");

    CHECK(alice.id() == 3);
    CHECK(alice.name() == "alice");
    CHECK(alice.cash().total() == 0);
    CHECK(alice.allShares().empty());
    CHECK(alice.openOrderCount() == 0);
    CHECK(alice.openOrderIds().empty());
}

TEST_CASE("Two accounts keep their own number and name") {
    Account alice(1, "alice");
    Account bob(2, "bob");

    CHECK(alice.id() == 1);
    CHECK(alice.name() == "alice");
    CHECK(bob.id() == 2);
    CHECK(bob.name() == "bob");
}

// ---------------------------------------------------------------------------------
// Cash

TEST_CASE("Changes to the cash balance are kept") {
    Account alice(1, "alice");

    alice.cash().credit(200000);
    alice.cash().reserve(101000);

    CHECK(alice.cash().available() == 99000);
    CHECK(alice.cash().reserved() == 101000);
}

TEST_CASE("Cash can be read through a read-only account") {
    Account alice(1, "alice");
    alice.cash().credit(500);

    const Account& view = alice;
    CHECK(view.cash().available() == 500);
}

// ---------------------------------------------------------------------------------
// Shares

TEST_CASE("Asking for a symbol for the first time gives an empty balance") {
    Account alice(1, "alice");

    CHECK(alice.shares("ACME").total() == 0);
    CHECK(alice.allShares().size() == 1);
}

TEST_CASE("Asking for the same symbol again gives the same balance") {
    Account alice(1, "alice");

    alice.shares("ACME").credit(10);
    alice.shares("ACME").reserve(4);

    CHECK(alice.shares("ACME").available() == 6);
    CHECK(alice.shares("ACME").reserved() == 4);
    CHECK(alice.allShares().size() == 1);
}

TEST_CASE("Each symbol has its own balance") {
    Account alice(1, "alice");

    alice.shares("ACME").credit(10);
    alice.shares("MSFT").credit(3);

    CHECK(alice.shares("ACME").total() == 10);
    CHECK(alice.shares("MSFT").total() == 3);
}

TEST_CASE("Shares and cash are separate balances") {
    Account alice(1, "alice");

    alice.cash().credit(1000);
    alice.shares("ACME").credit(10);

    CHECK(alice.cash().total() == 1000);
    CHECK(alice.shares("ACME").total() == 10);
}

TEST_CASE("allShares lists the symbols in alphabetical order") {
    Account alice(1, "alice");
    alice.shares("ZZZ");
    alice.shares("ACME");
    alice.shares("MSFT");

    std::string symbols;
    for (const auto& [symbol, balance] : alice.allShares()) symbols += symbol + " ";

    CHECK(symbols == "ACME MSFT ZZZ ");
}

TEST_CASE("Different accounts do not share balances") {
    Account alice(1, "alice");
    Account bob(2, "bob");

    alice.cash().credit(1000);
    alice.shares("ACME").credit(10);

    CHECK(bob.cash().total() == 0);
    CHECK(bob.allShares().empty());
}

// ---------------------------------------------------------------------------------
// Open orders

TEST_CASE("addOpenOrder records an order ID") {
    Account alice(1, "alice");

    alice.addOpenOrder(18);

    CHECK(alice.openOrderCount() == 1);
    CHECK(alice.openOrderIds().count(18) == 1);
}

TEST_CASE("Open order IDs come out lowest first, whatever order they were added in") {
    Account alice(1, "alice");
    alice.addOpenOrder(30);
    alice.addOpenOrder(10);
    alice.addOpenOrder(20);

    std::vector<OrderId> ids(alice.openOrderIds().begin(), alice.openOrderIds().end());

    CHECK(ids == std::vector<OrderId>{10, 20, 30});
}

TEST_CASE("removeOpenOrder forgets that one order and keeps the others") {
    Account alice(1, "alice");
    alice.addOpenOrder(10);
    alice.addOpenOrder(20);
    alice.addOpenOrder(30);

    alice.removeOpenOrder(20);

    std::vector<OrderId> ids(alice.openOrderIds().begin(), alice.openOrderIds().end());
    CHECK(ids == std::vector<OrderId>{10, 30});
    CHECK(alice.openOrderCount() == 2);
}

TEST_CASE("An order ID can be added again after it was removed") {
    Account alice(1, "alice");
    alice.addOpenOrder(18);
    alice.removeOpenOrder(18);

    alice.addOpenOrder(18);

    CHECK(alice.openOrderCount() == 1);
}

TEST_CASE("Adding an order ID that is already recorded is a bug and changes nothing") {
    Account alice(1, "alice");
    alice.addOpenOrder(18);

    CHECK_THROWS_AS(alice.addOpenOrder(18), std::logic_error);
    CHECK(alice.openOrderCount() == 1);
}

TEST_CASE("Removing an order ID that is not recorded is a bug and changes nothing") {
    Account alice(1, "alice");
    alice.addOpenOrder(18);

    CHECK_THROWS_AS(alice.removeOpenOrder(99), std::logic_error);
    CHECK(alice.openOrderCount() == 1);
}

TEST_CASE("Different accounts keep their own open orders") {
    Account alice(1, "alice");
    Account bob(2, "bob");

    alice.addOpenOrder(18);

    CHECK(bob.openOrderCount() == 0);
}

// ---------------------------------------------------------------------------------
// A whole story

TEST_CASE("Story: Alice buys 10 ACME, 4 trade, and she cancels the other 6") {
    Account alice(1, "alice");
    alice.cash().credit(200000);                     // she starts with 2,000.00

    // She places order 18: buy 10 at up to 101.00.
    alice.cash().reserve(101000);
    alice.addOpenOrder(18);
    CHECK(alice.cash().available() == 99000);
    CHECK(alice.openOrderCount() == 1);

    // 4 shares trade at 100.50, which is 402.00, and she paid 2.00 less than her limit.
    alice.cash().spendReserved(40200);
    alice.cash().release(200);
    alice.shares("ACME").credit(4);
    CHECK(alice.shares("ACME").available() == 4);
    CHECK(alice.cash().reserved() == 60600);

    // She cancels the other 6, so the rest of the reserved cash is freed.
    alice.cash().release(60600);
    alice.removeOpenOrder(18);

    CHECK(alice.cash().available() == 159800);       // 2,000.00 minus the 402.00 spent
    CHECK(alice.cash().reserved() == 0);
    CHECK(alice.shares("ACME").total() == 4);
    CHECK(alice.openOrderCount() == 0);
}

// ---------------------------------------------------------------------------------
// Remembered orders

namespace {

SubmitOrder makeRequest(const std::string& clientOrderId) {
    return SubmitOrder{1, clientOrderId, "ACME", OrderSide::BUY, OrderType::LIMIT, 10100, 10};
}

SubmitResult makeResult(OrderId order) {
    SubmitResult result;
    result.order = order;
    result.status = OrderStatus::PARTIAL;
    result.filled = 4;
    result.remaining = 6;
    result.executions.push_back(Execution{10050, 4});
    return result;
}

}  // namespace

TEST_CASE("Nothing is remembered in a new account") {
    Account alice(1, "alice");

    CHECK_FALSE(alice.findRemembered("a-17").has_value());
}

TEST_CASE("A remembered order can be found again with its reply") {
    Account alice(1, "alice");
    alice.remember(makeRequest("a-17"), makeResult(18));

    auto found = alice.findRemembered("a-17");

    REQUIRE(found.has_value());
    CHECK(found->request == makeRequest("a-17"));
    CHECK(found->result.order == 18);
    CHECK(found->result.status == OrderStatus::PARTIAL);
    CHECK(found->result.filled == 4);
    CHECK(found->result.remaining == 6);
    REQUIRE(found->result.executions.size() == 1);
    CHECK(found->result.executions[0].price == 10050);
    CHECK(found->result.executions[0].quantity == 4);
}

TEST_CASE("Each client order ID finds its own order") {
    Account alice(1, "alice");
    alice.remember(makeRequest("a-1"), makeResult(11));
    alice.remember(makeRequest("a-2"), makeResult(12));
    alice.remember(makeRequest("a-3"), makeResult(13));

    CHECK(alice.findRemembered("a-1")->result.order == 11);
    CHECK(alice.findRemembered("a-2")->result.order == 12);
    CHECK(alice.findRemembered("a-3")->result.order == 13);
}

TEST_CASE("An ID that was never remembered is not found, even if others are") {
    Account alice(1, "alice");
    alice.remember(makeRequest("a-1"), makeResult(11));

    CHECK_FALSE(alice.findRemembered("a-2").has_value());
}

TEST_CASE("Remembering an ID that is already remembered is a bug and changes nothing") {
    Account alice(1, "alice");
    alice.remember(makeRequest("a-17"), makeResult(18));

    CHECK_THROWS_AS(alice.remember(makeRequest("a-17"), makeResult(99)), std::logic_error);
    CHECK(alice.findRemembered("a-17")->result.order == 18);
}

TEST_CASE("Different accounts remember separately") {
    Account alice(1, "alice");
    Account bob(2, "bob");
    alice.remember(makeRequest("a-17"), makeResult(18));

    CHECK_FALSE(bob.findRemembered("a-17").has_value());
}

TEST_CASE("An account remembers up to the limit and forgets nothing before that") {
    Account alice(1, "alice");
    for (size_t i = 0; i < kMaxRememberedOrders; ++i) {
        alice.remember(makeRequest("a-" + std::to_string(i)), makeResult(static_cast<OrderId>(i)));
    }

    for (size_t i = 0; i < kMaxRememberedOrders; ++i) {
        CHECK(alice.findRemembered("a-" + std::to_string(i)).has_value());
    }
}

TEST_CASE("Past the limit the oldest order is forgotten first") {
    Account alice(1, "alice");
    const size_t total = kMaxRememberedOrders + 50;
    for (size_t i = 0; i < total; ++i) {
        alice.remember(makeRequest("a-" + std::to_string(i)), makeResult(static_cast<OrderId>(i)));
    }

    // The first 50 are gone. The latest kMaxRememberedOrders are still there.
    for (size_t i = 0; i < 50; ++i) {
        CHECK_FALSE(alice.findRemembered("a-" + std::to_string(i)).has_value());
    }
    for (size_t i = 50; i < total; ++i) {
        CHECK(alice.findRemembered("a-" + std::to_string(i)).has_value());
    }
}

TEST_CASE("A forgotten ID can be remembered again") {
    Account alice(1, "alice");
    for (size_t i = 0; i <= kMaxRememberedOrders; ++i) {        // one past the limit
        alice.remember(makeRequest("a-" + std::to_string(i)), makeResult(static_cast<OrderId>(i)));
    }
    REQUIRE_FALSE(alice.findRemembered("a-0").has_value());     // the oldest was forgotten

    alice.remember(makeRequest("a-0"), makeResult(500));

    CHECK(alice.findRemembered("a-0")->result.order == 500);
}

TEST_CASE("Story: Alice retries an order, and reuses the ID for a different order") {
    Account alice(1, "alice");

    // Her order a-17 was accepted: 4 shares traded and 6 are resting.
    const SubmitOrder original = makeRequest("a-17");
    alice.remember(original, makeResult(18));

    // The reply was lost, so she sends exactly the same request again.
    auto retry = alice.findRemembered("a-17");
    REQUIRE(retry.has_value());
    CHECK(retry->request == original);           // a genuine retry: answer with the stored reply
    CHECK(retry->result.order == 18);

    // Later she sends a different order with the same ID.
    SubmitOrder different = original;
    different.quantity = 500;
    auto clash = alice.findRemembered("a-17");
    REQUIRE(clash.has_value());
    CHECK_FALSE(clash->request == different);    // the stored request does not match it
}
