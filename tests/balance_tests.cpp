// ----- Tests for Balance ---------------------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Checks how a Balance moves money between its two piles, available and
//           reserved. Each test is a small story with exact numbers. All amounts are
//           whole numbers: ticks for cash (100 ticks = 1.00) and shares for stock.
// ---------------------------------------------------------------------------------

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <limits>
#include <random>
#include <stdexcept>

#include "account.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// A new Balance

TEST_CASE("A new balance is empty") {
    Balance b;
    CHECK(b.available() == 0);
    CHECK(b.reserved() == 0);
    CHECK(b.total() == 0);
}

// ---------------------------------------------------------------------------------
// credit: money arrives

TEST_CASE("credit adds to available") {
    Balance b;
    b.credit(1000);
    CHECK(b.available() == 1000);
    CHECK(b.reserved() == 0);

    b.credit(500);
    CHECK(b.available() == 1500);
    CHECK(b.total() == 1500);
}

TEST_CASE("credit leaves the reserved pile alone") {
    Balance b;
    b.credit(1000);
    b.reserve(400);
    b.credit(100);
    CHECK(b.available() == 700);
    CHECK(b.reserved() == 400);
}

TEST_CASE("credit of zero does nothing") {
    Balance b;
    b.credit(1000);
    b.credit(0);
    CHECK(b.available() == 1000);
    CHECK(b.total() == 1000);
}

TEST_CASE("credit of a negative amount is a bug and changes nothing") {
    Balance b;
    b.credit(1000);
    CHECK_THROWS_AS(b.credit(-1), std::logic_error);
    CHECK(b.available() == 1000);
    CHECK(b.total() == 1000);
}

TEST_CASE("credit can reach the supply limit but not pass it") {
    Balance b;
    b.credit(kMaxTotalSupply);
    CHECK(b.total() == kMaxTotalSupply);

    CHECK_THROWS_AS(b.credit(1), std::logic_error);
    CHECK(b.total() == kMaxTotalSupply);
}

TEST_CASE("The supply limit counts the reserved pile too") {
    Balance b;
    b.credit(kMaxTotalSupply - 100);
    b.reserve(50);                       // part of it is now reserved, the total is the same

    CHECK_THROWS_AS(b.credit(101), std::logic_error);
    b.credit(100);
    CHECK(b.total() == kMaxTotalSupply);
}

TEST_CASE("credit of an enormous amount is refused, not wrapped around") {
    Balance b;
    b.credit(1000);
    CHECK_THROWS_AS(b.credit(std::numeric_limits<int64_t>::max()), std::logic_error);
    CHECK(b.total() == 1000);
}

// ---------------------------------------------------------------------------------
// reserve: set money aside

TEST_CASE("reserve moves money from available to reserved") {
    Balance b;
    b.credit(1500);

    CHECK(b.reserve(1010) == true);
    CHECK(b.available() == 490);
    CHECK(b.reserved() == 1010);
    CHECK(b.total() == 1500);
}

TEST_CASE("reserve can set aside everything that is available") {
    Balance b;
    b.credit(1000);

    CHECK(b.reserve(1000) == true);
    CHECK(b.available() == 0);
    CHECK(b.reserved() == 1000);
}

TEST_CASE("reserve says no when there is not enough, and changes nothing") {
    Balance b;
    b.credit(490);

    CHECK(b.reserve(491) == false);
    CHECK(b.available() == 490);
    CHECK(b.reserved() == 0);
}

TEST_CASE("reserve of zero succeeds and changes nothing") {
    Balance b;
    b.credit(1000);

    CHECK(b.reserve(0) == true);
    CHECK(b.available() == 1000);
    CHECK(b.reserved() == 0);
}

TEST_CASE("reserve of a negative amount is a bug and changes nothing") {
    Balance b;
    b.credit(1000);

    CHECK_THROWS_AS(b.reserve(-1), std::logic_error);
    CHECK(b.available() == 1000);
    CHECK(b.reserved() == 0);
}

TEST_CASE("The same money cannot be reserved twice") {
    Balance b;
    b.credit(1000);

    CHECK(b.reserve(800) == true);    // first order
    CHECK(b.reserve(800) == false);   // second order: only 200 is left
    CHECK(b.available() == 200);
    CHECK(b.reserved() == 800);
}

// ---------------------------------------------------------------------------------
// release: cancel a promise

TEST_CASE("release moves money from reserved back to available") {
    Balance b;
    b.credit(1500);
    b.reserve(1010);

    b.release(10);
    CHECK(b.available() == 500);
    CHECK(b.reserved() == 1000);
    CHECK(b.total() == 1500);
}

TEST_CASE("release can free everything that is reserved") {
    Balance b;
    b.credit(1500);
    b.reserve(1010);

    b.release(1010);
    CHECK(b.available() == 1500);
    CHECK(b.reserved() == 0);
}

TEST_CASE("release of more than is reserved is a bug and changes nothing") {
    Balance b;
    b.credit(1500);
    b.reserve(1010);

    CHECK_THROWS_AS(b.release(1011), std::logic_error);
    CHECK(b.available() == 490);
    CHECK(b.reserved() == 1010);
}

TEST_CASE("release of zero does nothing") {
    Balance b;
    b.credit(1500);
    b.reserve(1010);

    b.release(0);
    CHECK(b.available() == 490);
    CHECK(b.reserved() == 1010);
}

TEST_CASE("release of a negative amount is a bug and changes nothing") {
    Balance b;
    b.credit(1500);
    b.reserve(1010);

    CHECK_THROWS_AS(b.release(-1), std::logic_error);
    CHECK(b.available() == 490);
    CHECK(b.reserved() == 1010);
}

// ---------------------------------------------------------------------------------
// spendReserved: the money leaves

TEST_CASE("spendReserved takes money out of reserved and it is gone") {
    Balance b;
    b.credit(1500);
    b.reserve(1010);

    b.spendReserved(402);
    CHECK(b.available() == 490);     // untouched
    CHECK(b.reserved() == 608);
    CHECK(b.total() == 1098);        // 402 has left
}

TEST_CASE("spendReserved can spend everything that is reserved") {
    Balance b;
    b.credit(1500);
    b.reserve(1010);

    b.spendReserved(1010);
    CHECK(b.reserved() == 0);
    CHECK(b.total() == 490);
}

TEST_CASE("spendReserved of more than is reserved is a bug and changes nothing") {
    Balance b;
    b.credit(1500);
    b.reserve(1010);

    CHECK_THROWS_AS(b.spendReserved(1011), std::logic_error);
    CHECK(b.available() == 490);
    CHECK(b.reserved() == 1010);
}

TEST_CASE("spendReserved cannot touch available money") {
    Balance b;
    b.credit(1000);                  // nothing reserved

    CHECK_THROWS_AS(b.spendReserved(1), std::logic_error);
    CHECK(b.available() == 1000);
}

TEST_CASE("spendReserved of zero does nothing") {
    Balance b;
    b.credit(1500);
    b.reserve(1010);

    b.spendReserved(0);
    CHECK(b.reserved() == 1010);
    CHECK(b.total() == 1500);
}

TEST_CASE("spendReserved of a negative amount is a bug and changes nothing") {
    Balance b;
    b.credit(1500);
    b.reserve(1010);

    CHECK_THROWS_AS(b.spendReserved(-1), std::logic_error);
    CHECK(b.reserved() == 1010);
    CHECK(b.total() == 1500);
}

// ---------------------------------------------------------------------------------
// Whole stories

TEST_CASE("Story: Alice buys 10 shares at up to 101.00 and 4 trade at 100.50") {
    Balance alice;                   // cash, in ticks: 100 ticks = 1.00

    alice.credit(200000);            // she starts with 2,000.00
    CHECK(alice.available() == 200000);
    CHECK(alice.reserved() == 0);

    alice.reserve(101000);           // her order could cost up to 1,010.00
    CHECK(alice.available() == 99000);
    CHECK(alice.reserved() == 101000);

    alice.spendReserved(40200);      // 4 shares traded at 100.50 = 402.00
    CHECK(alice.available() == 99000);
    CHECK(alice.reserved() == 60800);

    alice.release(200);              // she paid less than her limit: 2.00 comes back
    CHECK(alice.available() == 99200);
    CHECK(alice.reserved() == 60600);

    alice.release(60600);            // she cancels the other 6 shares
    CHECK(alice.available() == 159800);
    CHECK(alice.reserved() == 0);
    CHECK(alice.total() == 159800);  // 2,000.00 minus the 402.00 she spent
}

TEST_CASE("Story: a trade moves money between two traders without creating any") {
    Balance aliceCash, bobCash;
    aliceCash.credit(200000);
    bobCash.credit(50000);
    aliceCash.reserve(101000);

    const int64_t totalBefore = aliceCash.total() + bobCash.total();

    aliceCash.spendReserved(40200);  // Alice pays 402.00
    bobCash.credit(40200);           // Bob receives 402.00

    CHECK(aliceCash.total() + bobCash.total() == totalBefore);
    CHECK(aliceCash.total() == 159800);
    CHECK(bobCash.total() == 90200);
}

TEST_CASE("Story: shares work the same way as cash") {
    Balance bobShares;
    bobShares.credit(10);            // Bob owns 10 shares
    CHECK(bobShares.reserve(4) == true);    // he offers 4 for sale
    CHECK(bobShares.reserve(7) == false);   // he cannot also offer 7 more

    bobShares.spendReserved(4);      // the 4 sell
    CHECK(bobShares.available() == 6);
    CHECK(bobShares.reserved() == 0);
}

// ---------------------------------------------------------------------------------
// Many random moves

TEST_CASE("Reserving and releasing never change the total, and neither pile goes negative") {
    Balance b;
    b.credit(1000);
    std::mt19937_64 rng(1);

    for (int i = 0; i < 10000; ++i) {
        const int64_t amount = static_cast<int64_t>(rng() % 300);
        if (rng() % 2 == 0) {
            b.reserve(amount);
        } else if (amount <= b.reserved()) {
            b.release(amount);
        }
        REQUIRE(b.total() == 1000);
        REQUIRE(b.available() >= 0);
        REQUIRE(b.reserved() >= 0);
    }
}
