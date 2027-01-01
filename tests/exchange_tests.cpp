// ----- Tests for Exchange --------------------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Checks the Exchange a command at a time. Every test uses an Exchange
//           whose events are collected in a list, so it can check both the reply
//           and what was announced. Amounts are whole numbers: ticks for cash (100
//           ticks = 1.00) and shares for stock.
// ---------------------------------------------------------------------------------

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <limits>
#include <vector>

#include "exchange.h"
#include "messages.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// Helpers

namespace {

// An Exchange whose events are collected in a list, so a test can look at them.
struct TestExchange {
    std::vector<Event> events;
    Exchange exchange{[this](const Event& event) { events.push_back(event); }};
};

// The event body of one kind, for example bodyAs<Deposited>(event).
template <typename Body>
const Body& bodyAs(const Event& event) {
    return std::get<Body>(event.body);
}

template <typename Body>
bool isKind(const Event& event) {
    return std::holds_alternative<Body>(event.body);
}

}  // namespace

// ---------------------------------------------------------------------------------
// A new exchange

TEST_CASE("A new exchange is empty and not halted") {
    TestExchange t;

    CHECK(t.exchange.markets().empty());
    CHECK_FALSE(t.exchange.halted());
    CHECK_FALSE(t.exchange.account(1).has_value());
    CHECK(t.events.empty());
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

// ---------------------------------------------------------------------------------
// openAccount

TEST_CASE("The first account is number 1 and the next is number 2") {
    TestExchange t;

    AdminResult alice = t.exchange.openAccount(OpenAccount{"alice"});
    AdminResult bob = t.exchange.openAccount(OpenAccount{"bob"});

    CHECK_FALSE(alice.reject.has_value());
    CHECK(alice.account == 1);
    CHECK(bob.account == 2);
}

TEST_CASE("A new account has its name and no money") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});

    auto snapshot = t.exchange.account(1);

    REQUIRE(snapshot.has_value());
    CHECK(snapshot->id == 1);
    CHECK(snapshot->name == "alice");
    CHECK(snapshot->cash.total() == 0);
    CHECK(snapshot->shares.empty());
}

TEST_CASE("Any name is accepted, even an empty one, and names can repeat") {
    TestExchange t;

    CHECK_FALSE(t.exchange.openAccount(OpenAccount{""}).reject.has_value());
    CHECK_FALSE(t.exchange.openAccount(OpenAccount{"alice"}).reject.has_value());
    CHECK_FALSE(t.exchange.openAccount(OpenAccount{"alice"}).reject.has_value());
    CHECK(t.exchange.account(3).has_value());
}

TEST_CASE("Opening an account announces nothing") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});

    CHECK(t.events.empty());
}

TEST_CASE("An account number that was never given out has no account") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});

    CHECK_FALSE(t.exchange.account(2).has_value());
    CHECK_FALSE(t.exchange.account(0).has_value());
}

// ---------------------------------------------------------------------------------
// addSymbol

TEST_CASE("addSymbol starts an empty market") {
    TestExchange t;

    AdminResult result = t.exchange.addSymbol(AddSymbol{"ACME"});

    CHECK_FALSE(result.reject.has_value());
    auto markets = t.exchange.markets();
    REQUIRE(markets.size() == 1);
    CHECK(markets[0].symbol == "ACME");
    CHECK_FALSE(markets[0].lastPrice.has_value());
    CHECK_FALSE(markets[0].bestBid.has_value());
    CHECK_FALSE(markets[0].bestAsk.has_value());
    CHECK(markets[0].volume == 0);
}

TEST_CASE("addSymbol announces a public SymbolAdded") {
    TestExchange t;
    t.exchange.addSymbol(AddSymbol{"ACME"});

    REQUIRE(t.events.size() == 1);
    CHECK(t.events[0].seq == 1);
    CHECK_FALSE(t.events[0].audience.has_value());     // public
    REQUIRE(isKind<SymbolAdded>(t.events[0]));
    CHECK(bodyAs<SymbolAdded>(t.events[0]).symbol == "ACME");
}

TEST_CASE("Markets are listed in alphabetical order") {
    TestExchange t;
    t.exchange.addSymbol(AddSymbol{"ZZZ"});
    t.exchange.addSymbol(AddSymbol{"ACME"});
    t.exchange.addSymbol(AddSymbol{"MSFT"});

    auto markets = t.exchange.markets();

    REQUIRE(markets.size() == 3);
    CHECK(markets[0].symbol == "ACME");
    CHECK(markets[1].symbol == "MSFT");
    CHECK(markets[2].symbol == "ZZZ");
}

TEST_CASE("A symbol that already exists is refused and changes nothing") {
    TestExchange t;
    t.exchange.addSymbol(AddSymbol{"ACME"});

    AdminResult result = t.exchange.addSymbol(AddSymbol{"ACME"});

    REQUIRE(result.reject.has_value());
    CHECK(result.reject->reason == RejectReason::SYMBOL_EXISTS);
    CHECK(t.exchange.markets().size() == 1);
    CHECK(t.events.size() == 1);                       // only the first announcement
}

TEST_CASE("Symbols of 1 to 8 letters and digits are accepted") {
    TestExchange t;

    for (const char* symbol : {"A", "ACME", "A1B2", "12345678", "ABCDEFGH"}) {
        INFO("symbol = " << symbol);
        CHECK_FALSE(t.exchange.addSymbol(AddSymbol{symbol}).reject.has_value());
    }
}

TEST_CASE("Symbols that are empty, too long or use other characters are refused") {
    TestExchange t;

    for (const char* symbol : {"", "ABCDEFGHI", "acme", "AC ME", "AC-ME", "AC.ME"}) {
        INFO("symbol = '" << symbol << "'");
        AdminResult result = t.exchange.addSymbol(AddSymbol{symbol});
        REQUIRE(result.reject.has_value());
        CHECK(result.reject->reason == RejectReason::INVALID_SYMBOL);
    }
    CHECK(t.exchange.markets().empty());
    CHECK(t.events.empty());
}

// ---------------------------------------------------------------------------------
// depositCash

TEST_CASE("depositCash adds cash to the account") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});

    AdminResult result = t.exchange.depositCash(DepositCash{1, 200000});

    CHECK_FALSE(result.reject.has_value());
    CHECK(result.account == 1);
    auto snapshot = t.exchange.account(1);
    REQUIRE(snapshot.has_value());
    CHECK(snapshot->cash.available() == 200000);
    CHECK(snapshot->cash.reserved() == 0);
}

TEST_CASE("Deposits add up, and each account keeps its own cash") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.openAccount(OpenAccount{"bob"});

    t.exchange.depositCash(DepositCash{1, 1000});
    t.exchange.depositCash(DepositCash{1, 500});
    t.exchange.depositCash(DepositCash{2, 70});

    CHECK(t.exchange.account(1)->cash.total() == 1500);
    CHECK(t.exchange.account(2)->cash.total() == 70);
}

TEST_CASE("depositCash announces a private Deposited with no symbol") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.depositCash(DepositCash{1, 200000});

    REQUIRE(t.events.size() == 1);
    CHECK(t.events[0].audience == AccountId{1});       // only alice sees it
    REQUIRE(isKind<Deposited>(t.events[0]));
    CHECK_FALSE(bodyAs<Deposited>(t.events[0]).symbol.has_value());   // no symbol: cash
    CHECK(bodyAs<Deposited>(t.events[0]).amount == 200000);
}

TEST_CASE("depositCash to an account that does not exist is refused") {
    TestExchange t;

    AdminResult result = t.exchange.depositCash(DepositCash{7, 1000});

    REQUIRE(result.reject.has_value());
    CHECK(result.reject->reason == RejectReason::UNKNOWN_ACCOUNT);
    CHECK(t.events.empty());
}

TEST_CASE("depositCash of zero or a negative amount is refused") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});

    for (int64_t amount : {int64_t{0}, int64_t{-1}, int64_t{-1000}}) {
        INFO("amount = " << amount);
        AdminResult result = t.exchange.depositCash(DepositCash{1, amount});
        REQUIRE(result.reject.has_value());
        CHECK(result.reject->reason == RejectReason::INVALID_AMOUNT);
    }
    CHECK(t.exchange.account(1)->cash.total() == 0);
    CHECK(t.events.empty());
}

TEST_CASE("Cash can reach the supply limit but not pass it") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});

    CHECK_FALSE(t.exchange.depositCash(DepositCash{1, kMaxTotalSupply}).reject.has_value());

    AdminResult result = t.exchange.depositCash(DepositCash{1, 1});
    REQUIRE(result.reject.has_value());
    CHECK(result.reject->reason == RejectReason::INVALID_AMOUNT);
    CHECK(t.exchange.account(1)->cash.total() == kMaxTotalSupply);
}

TEST_CASE("The cash supply limit counts every account together") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.openAccount(OpenAccount{"bob"});
    t.exchange.depositCash(DepositCash{1, kMaxTotalSupply});

    AdminResult result = t.exchange.depositCash(DepositCash{2, 1});

    REQUIRE(result.reject.has_value());
    CHECK(result.reject->reason == RejectReason::INVALID_AMOUNT);
}

TEST_CASE("An enormous deposit is refused, not wrapped around") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.depositCash(DepositCash{1, 1000});

    AdminResult result =
        t.exchange.depositCash(DepositCash{1, std::numeric_limits<int64_t>::max()});

    REQUIRE(result.reject.has_value());
    CHECK(result.reject->reason == RejectReason::INVALID_AMOUNT);
    CHECK(t.exchange.account(1)->cash.total() == 1000);
}

// ---------------------------------------------------------------------------------
// depositShares

TEST_CASE("depositShares adds shares of that symbol to the account") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.addSymbol(AddSymbol{"ACME"});

    AdminResult result = t.exchange.depositShares(DepositShares{1, "ACME", 10});

    CHECK_FALSE(result.reject.has_value());
    CHECK(result.account == 1);
    auto snapshot = t.exchange.account(1);
    REQUIRE(snapshot.has_value());
    REQUIRE(snapshot->shares.count("ACME") == 1);
    CHECK(snapshot->shares.at("ACME").available() == 10);
    CHECK(snapshot->cash.total() == 0);                // cash is untouched
}

TEST_CASE("Shares of different symbols are kept separately") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.addSymbol(AddSymbol{"ACME"});
    t.exchange.addSymbol(AddSymbol{"MSFT"});

    t.exchange.depositShares(DepositShares{1, "ACME", 10});
    t.exchange.depositShares(DepositShares{1, "MSFT", 3});
    t.exchange.depositShares(DepositShares{1, "ACME", 5});

    auto snapshot = t.exchange.account(1);
    CHECK(snapshot->shares.at("ACME").total() == 15);
    CHECK(snapshot->shares.at("MSFT").total() == 3);
}

TEST_CASE("depositShares announces a private Deposited with the symbol") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.addSymbol(AddSymbol{"ACME"});
    t.events.clear();

    t.exchange.depositShares(DepositShares{1, "ACME", 10});

    REQUIRE(t.events.size() == 1);
    CHECK(t.events[0].audience == AccountId{1});
    REQUIRE(isKind<Deposited>(t.events[0]));
    CHECK(bodyAs<Deposited>(t.events[0]).symbol == Symbol{"ACME"});
    CHECK(bodyAs<Deposited>(t.events[0]).amount == 10);
}

TEST_CASE("depositShares to an account that does not exist is refused") {
    TestExchange t;
    t.exchange.addSymbol(AddSymbol{"ACME"});
    t.events.clear();

    AdminResult result = t.exchange.depositShares(DepositShares{7, "ACME", 10});

    REQUIRE(result.reject.has_value());
    CHECK(result.reject->reason == RejectReason::UNKNOWN_ACCOUNT);
    CHECK(t.events.empty());
}

TEST_CASE("depositShares of a symbol with no market is refused") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});

    AdminResult result = t.exchange.depositShares(DepositShares{1, "ACME", 10});

    REQUIRE(result.reject.has_value());
    CHECK(result.reject->reason == RejectReason::UNKNOWN_SYMBOL);
    CHECK(t.exchange.account(1)->shares.empty());
    CHECK(t.events.empty());
}

TEST_CASE("depositShares of zero or a negative amount is refused") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.addSymbol(AddSymbol{"ACME"});
    t.events.clear();

    for (int64_t amount : {int64_t{0}, int64_t{-1}, int64_t{-100}}) {
        INFO("amount = " << amount);
        AdminResult result = t.exchange.depositShares(DepositShares{1, "ACME", amount});
        REQUIRE(result.reject.has_value());
        CHECK(result.reject->reason == RejectReason::INVALID_AMOUNT);
    }
    CHECK(t.exchange.account(1)->shares.empty());
    CHECK(t.events.empty());
}

TEST_CASE("Shares can reach the supply limit but not pass it, for each symbol") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.openAccount(OpenAccount{"bob"});
    t.exchange.addSymbol(AddSymbol{"ACME"});
    t.exchange.addSymbol(AddSymbol{"MSFT"});
    t.exchange.depositShares(DepositShares{1, "ACME", kMaxTotalSupply});

    // Every account together counts, so Bob cannot add even one more ACME.
    AdminResult over = t.exchange.depositShares(DepositShares{2, "ACME", 1});
    REQUIRE(over.reject.has_value());
    CHECK(over.reject->reason == RejectReason::INVALID_AMOUNT);

    // The limit is for each symbol on its own, so MSFT is not affected.
    CHECK_FALSE(t.exchange.depositShares(DepositShares{2, "MSFT", 1}).reject.has_value());
}

TEST_CASE("An enormous share deposit is refused, not wrapped around") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.addSymbol(AddSymbol{"ACME"});
    t.exchange.depositShares(DepositShares{1, "ACME", 10});

    AdminResult result = t.exchange.depositShares(
        DepositShares{1, "ACME", std::numeric_limits<int64_t>::max()});

    REQUIRE(result.reject.has_value());
    CHECK(result.reject->reason == RejectReason::INVALID_AMOUNT);
    CHECK(t.exchange.account(1)->shares.at("ACME").total() == 10);
}

// ---------------------------------------------------------------------------------
// The order the checks are made in

TEST_CASE("Checks run in the order account, then symbol, then amount") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.addSymbol(AddSymbol{"ACME"});

    // Everything is wrong: the account is reported first.
    CHECK(t.exchange.depositShares(DepositShares{99, "ZZZ", -5}).reject->reason
          == RejectReason::UNKNOWN_ACCOUNT);
    // The account is fine: the symbol is reported next.
    CHECK(t.exchange.depositShares(DepositShares{1, "ZZZ", -5}).reject->reason
          == RejectReason::UNKNOWN_SYMBOL);
    // Only the amount is wrong.
    CHECK(t.exchange.depositShares(DepositShares{1, "ACME", -5}).reject->reason
          == RejectReason::INVALID_AMOUNT);

    // Cash has no symbol: the account comes first, then the amount.
    CHECK(t.exchange.depositCash(DepositCash{99, -5}).reject->reason
          == RejectReason::UNKNOWN_ACCOUNT);
    CHECK(t.exchange.depositCash(DepositCash{1, -5}).reject->reason
          == RejectReason::INVALID_AMOUNT);
}

// ---------------------------------------------------------------------------------
// setHalted

TEST_CASE("setHalted pauses and resumes trading") {
    TestExchange t;

    CHECK_FALSE(t.exchange.setHalted(SetHalted{true}).reject.has_value());
    CHECK(t.exchange.halted());

    CHECK_FALSE(t.exchange.setHalted(SetHalted{false}).reject.has_value());
    CHECK_FALSE(t.exchange.halted());
}

TEST_CASE("setHalted announces a public HaltChanged every time") {
    TestExchange t;

    t.exchange.setHalted(SetHalted{true});
    t.exchange.setHalted(SetHalted{true});             // nothing changed, still announced
    t.exchange.setHalted(SetHalted{false});

    REQUIRE(t.events.size() == 3);
    for (const Event& event : t.events) {
        CHECK_FALSE(event.audience.has_value());       // public
        CHECK(isKind<HaltChanged>(event));
    }
    CHECK(bodyAs<HaltChanged>(t.events[0]).halted == true);
    CHECK(bodyAs<HaltChanged>(t.events[1]).halted == true);
    CHECK(bodyAs<HaltChanged>(t.events[2]).halted == false);
}

TEST_CASE("Admin commands still work while trading is halted") {
    TestExchange t;
    t.exchange.setHalted(SetHalted{true});

    CHECK_FALSE(t.exchange.openAccount(OpenAccount{"alice"}).reject.has_value());
    CHECK_FALSE(t.exchange.addSymbol(AddSymbol{"ACME"}).reject.has_value());
    CHECK_FALSE(t.exchange.depositCash(DepositCash{1, 1000}).reject.has_value());
    CHECK_FALSE(t.exchange.depositShares(DepositShares{1, "ACME", 10}).reject.has_value());
}

// ---------------------------------------------------------------------------------
// Event numbers

TEST_CASE("Events are numbered 1, 2, 3 with no gaps, and refused commands use none") {
    TestExchange t;
    t.exchange.openAccount(OpenAccount{"alice"});
    t.exchange.addSymbol(AddSymbol{"ACME"});                  // event 1
    t.exchange.depositCash(DepositCash{1, 1000});             // event 2
    t.exchange.depositCash(DepositCash{1, -1});               // refused: no event
    t.exchange.addSymbol(AddSymbol{"ACME"});                  // refused: no event
    t.exchange.setHalted(SetHalted{true});                    // event 3

    REQUIRE(t.events.size() == 3);
    CHECK(t.events[0].seq == 1);
    CHECK(t.events[1].seq == 2);
    CHECK(t.events[2].seq == 3);
}

// ---------------------------------------------------------------------------------
// The books always add up

TEST_CASE("The invariant check passes after every kind of admin command") {
    TestExchange t;
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());

    t.exchange.openAccount(OpenAccount{"alice"});
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());

    t.exchange.addSymbol(AddSymbol{"ACME"});
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());

    t.exchange.depositCash(DepositCash{1, 200000});
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());

    t.exchange.depositShares(DepositShares{1, "ACME", 10});
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());

    t.exchange.depositCash(DepositCash{1, -1});               // refused
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());

    t.exchange.setHalted(SetHalted{true});
    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}

// ---------------------------------------------------------------------------------
// A whole story

TEST_CASE("Story: setting up a market for Alice and Bob") {
    TestExchange t;

    AdminResult alice = t.exchange.openAccount(OpenAccount{"alice"});
    AdminResult bob = t.exchange.openAccount(OpenAccount{"bob"});
    t.exchange.addSymbol(AddSymbol{"ACME"});
    t.exchange.depositCash(DepositCash{alice.account, 200000});        // 2,000.00
    t.exchange.depositShares(DepositShares{bob.account, "ACME", 10});
    AdminResult mistake = t.exchange.depositShares(DepositShares{alice.account, "ZZZ", 5});

    CHECK(mistake.reject->reason == RejectReason::UNKNOWN_SYMBOL);

    auto a = t.exchange.account(alice.account);
    auto b = t.exchange.account(bob.account);
    REQUIRE(a.has_value());
    REQUIRE(b.has_value());
    CHECK(a->cash.available() == 200000);
    CHECK(a->shares.empty());
    CHECK(b->cash.total() == 0);
    CHECK(b->shares.at("ACME").available() == 10);

    // Three announcements: the new market (public), and one private deposit each.
    REQUIRE(t.events.size() == 3);
    CHECK(isKind<SymbolAdded>(t.events[0]));
    CHECK_FALSE(t.events[0].audience.has_value());
    CHECK(t.events[1].audience == alice.account);
    CHECK(t.events[2].audience == bob.account);

    CHECK_FALSE(t.exchange.findBrokenInvariant().has_value());
}
