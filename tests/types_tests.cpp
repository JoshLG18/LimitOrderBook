#include <catch2/catch_all.hpp>
#include <limits>
#include <type_traits>

#include "order.h"
#include "types.h"

// These are the properties section 4 of docs/SPEC.md relies on. They are compile-time checks,
// so a change to a limit that breaks the arithmetic fails the build, not a test run.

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
