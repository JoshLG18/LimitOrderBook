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

namespace {
Order limit(int id, OrderSide side, double price, int64_t qty) {
    return Order(id, side, toTicks(price), qty, OrderType::LIMIT);
}
Order market(int id, OrderSide side, int64_t qty) {
    return Order(id, side, 0, qty, OrderType::MARKET);
}
constexpr auto BUY = OrderSide::BUY;
constexpr auto SELL = OrderSide::SELL;
}  // namespace

// ---------------------------------------------------------------------------
// drainTrades
// ---------------------------------------------------------------------------

TEST_CASE("drainTrades hands over each trade exactly once, in order") {
    OrderBook book;
    book.addOrder(limit(1, SELL, 101.0, 5));
    book.addOrder(limit(2, SELL, 102.0, 5));
    book.addOrder(limit(3, BUY, 102.0, 7));   // trades 5 @ 101.00, then 2 @ 102.00

    std::vector<Trade> out;
    book.drainTrades(out);
    REQUIRE(out.size() == 2);
    CHECK(out[0].sellOrderID == 1);
    CHECK(out[0].quantity == 5);
    CHECK(out[0].price == toTicks(101.0));
    CHECK(out[1].sellOrderID == 2);
    CHECK(out[1].quantity == 2);
    CHECK(out[1].price == toTicks(102.0));

    book.drainTrades(out);   // nothing new has happened
    CHECK(out.empty());
}

TEST_CASE("drainTrades only returns trades made since the previous call") {
    OrderBook book;
    book.addOrder(limit(1, SELL, 101.0, 5));
    book.addOrder(limit(2, BUY, 101.0, 2));
    std::vector<Trade> out;
    book.drainTrades(out);
    REQUIRE(out.size() == 1);

    book.addOrder(limit(3, BUY, 101.0, 3));   // fills the rest of order 1
    book.drainTrades(out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].buyOrderID == 3);
    CHECK(out[0].quantity == 3);
}

TEST_CASE("drainTrades clears whatever was already in the output vector") {
    OrderBook book;
    std::vector<Trade> out(3);   // junk from an earlier use
    book.drainTrades(out);
    CHECK(out.empty());
}

TEST_CASE("drainTrades leaves the book and its statistics alone") {
    OrderBook book;
    book.addOrder(limit(1, SELL, 101.0, 5));
    book.addOrder(limit(2, BUY, 101.0, 2));
    const auto volumeBefore = book.analytics.totalVolume;
    const auto restingBefore = book.restingOrderCount();

    std::vector<Trade> out;
    book.drainTrades(out);

    CHECK(book.analytics.totalVolume == volumeBefore);
    CHECK(book.restingOrderCount() == restingBefore);
    CHECK(book.hasOrder(1));
    CHECK(book.getTrades().empty());   // the book no longer holds them
}
