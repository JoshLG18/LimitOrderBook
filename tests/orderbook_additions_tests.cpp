#include <catch2/catch_all.hpp>
#include <type_traits>

#include "orderbook.h"

// Tests for the members added to OrderBook for the exchange (docs/SPEC.md section 5).

// orderIndex holds iterators into the book's own lists. A copy would keep pointing into the
// original, so cancelling on the copy would corrupt memory. Copying must not compile.
static_assert(!std::is_copy_constructible_v<OrderBook>);
static_assert(!std::is_copy_assignable_v<OrderBook>);
static_assert(std::is_default_constructible_v<OrderBook>);

TEST_CASE("OrderBook can still be created and used after copying is disabled") {
    OrderBook book;
    auto result = book.addOrder(Order(1, OrderSide::BUY, toTicks(100.0), 5, OrderType::LIMIT));
    CHECK(result.accepted());
    CHECK(book.hasOrder(1));
}
