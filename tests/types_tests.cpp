// ----- Tests for the shared types and limits -------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Checks the properties docs/SPEC.md section 4 relies on: the aliases are
//           the types the spec says, and no price, order value or balance can
//           overflow int64_t. Most checks are static_asserts, so a bad limit fails
//           the build rather than a test run.
// ---------------------------------------------------------------------------------

#include <catch2/catch_all.hpp>
#include <limits>
#include <type_traits>

#include "order.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// Compile-time checks

namespace {
constexpr int64_t kInt64Max = std::numeric_limits<int64_t>::max();

// Aliases keep the types the spec says they are.
static_assert(std::is_same_v<Ticks, int64_t>);
static_assert(std::is_same_v<Quantity, int64_t>);
static_assert(std::is_same_v<SeqNo, uint64_t>);
static_assert(std::is_same_v<OrderId, decltype(Order::id)>, "OrderId must match the existing Order::id");
static_assert(std::is_signed_v<Ticks> && std::is_signed_v<Quantity>, "a negative balance must be representable so it can be detected");

// The largest order is worth kMaxPrice * kMaxQuantity ticks, which must fit.
static_assert(kMaxPrice > 0 && kMaxQuantity > 0);
static_assert(kMaxPrice <= kInt64Max / kMaxQuantity);

// No balance can overflow: the total supply caps every balance, and adding any two balances fits.
static_assert(kMaxTotalSupply > 0);
static_assert(kMaxTotalSupply <= kInt64Max / 2);

// One order's value never exceeds the whole supply, so a single order cannot be unaffordable by overflow alone.
static_assert(kMaxPrice * kMaxQuantity <= kMaxTotalSupply);

static_assert(kMaxOpenOrders > 0);
}  // namespace

// ---------------------------------------------------------------------------------
// Runtime checks

TEST_CASE("Limits have the values the spec states") {
    CHECK(kMaxPrice == 10'000'000);
    CHECK(fromTicks(kMaxPrice) == 100'000.0);   // 100,000.00
    CHECK(kMaxQuantity == 100'000);
    CHECK(kMaxTotalSupply == 1'000'000'000'000'000'000);
    CHECK(kMaxOpenOrders == 200);
}

TEST_CASE("The largest possible order value is 10^12 ticks") {
    CHECK(kMaxPrice * kMaxQuantity == 1'000'000'000'000);
}

TEST_CASE("Symbol is a string") {
    Symbol s = "ACME";
    CHECK(s.size() == 4);
}
