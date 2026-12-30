// ----- Tests for the members added to OrderBook ----------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Covers what docs/SPEC.md section 5 adds to include/orderbook.h: copying
//           disabled, drainTrades, depth and costToBuy. The existing matching tests
//           stay in tests/tests.cpp.
// ---------------------------------------------------------------------------------

#include <catch2/catch_all.hpp>
#include <type_traits>

#include "orderbook.h"

// ---------------------------------------------------------------------------------
// Copying is disabled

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

// ---------------------------------------------------------------------------------
// Helpers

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

// ---------------------------------------------------------------------------------
// drainTrades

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

// ---------------------------------------------------------------------------------
// depth

namespace {
// bids: 100.00 x5 (two orders), 99.00 x5, 98.00 x1     asks: 101.00 x4, 102.00 x7 (two orders)
void fillSampleBook(OrderBook& book) {
    book.addOrder(limit(1, BUY, 100.0, 3));
    book.addOrder(limit(2, BUY, 100.0, 2));
    book.addOrder(limit(3, BUY, 99.0, 5));
    book.addOrder(limit(4, BUY, 98.0, 1));
    book.addOrder(limit(5, SELL, 101.0, 4));
    book.addOrder(limit(6, SELL, 102.0, 6));
    book.addOrder(limit(7, SELL, 102.0, 1));
}
}  // namespace

TEST_CASE("depth lists levels best price first, with totals and order counts") {
    OrderBook book;
    fillSampleBook(book);

    auto d = book.depth(10);
    REQUIRE(d.bids.size() == 3);
    CHECK(d.bids[0].price == toTicks(100.0));   // highest bid first
    CHECK(d.bids[0].quantity == 5);
    CHECK(d.bids[0].orderCount == 2);
    CHECK(d.bids[1].price == toTicks(99.0));
    CHECK(d.bids[1].quantity == 5);
    CHECK(d.bids[1].orderCount == 1);
    CHECK(d.bids[2].price == toTicks(98.0));
    CHECK(d.bids[2].quantity == 1);

    REQUIRE(d.asks.size() == 2);
    CHECK(d.asks[0].price == toTicks(101.0));   // lowest ask first
    CHECK(d.asks[0].quantity == 4);
    CHECK(d.asks[0].orderCount == 1);
    CHECK(d.asks[1].price == toTicks(102.0));
    CHECK(d.asks[1].quantity == 7);
    CHECK(d.asks[1].orderCount == 2);
}

TEST_CASE("depth returns only the best N levels on each side") {
    OrderBook book;
    fillSampleBook(book);

    auto d = book.depth(2);
    REQUIRE(d.bids.size() == 2);
    CHECK(d.bids[0].price == toTicks(100.0));
    CHECK(d.bids[1].price == toTicks(99.0));
    CHECK(d.asks.size() == 2);   // there are only two ask levels

    auto one = book.depth(1);
    CHECK(one.bids.size() == 1);
    CHECK(one.asks.size() == 1);
}

TEST_CASE("depth of an empty book, or of zero levels, is empty") {
    OrderBook book;
    CHECK(book.depth(5).bids.empty());
    CHECK(book.depth(5).asks.empty());

    fillSampleBook(book);
    CHECK(book.depth(0).bids.empty());
    CHECK(book.depth(0).asks.empty());
}

TEST_CASE("depth shows the remaining quantity after a partial fill") {
    OrderBook book;
    fillSampleBook(book);
    book.addOrder(limit(8, BUY, 101.0, 3));   // takes 3 of the 4 at 101.00

    auto d = book.depth(5);
    REQUIRE(!d.asks.empty());
    CHECK(d.asks[0].price == toTicks(101.0));
    CHECK(d.asks[0].quantity == 1);
    CHECK(d.asks[0].orderCount == 1);
}

TEST_CASE("depth drops a level when its last order is filled or cancelled") {
    OrderBook book;
    fillSampleBook(book);
    book.addOrder(limit(8, BUY, 101.0, 4));   // clears the 101.00 level
    CHECK(book.depth(5).asks[0].price == toTicks(102.0));

    book.cancelOrder(4);                      // the only order at 98.00
    CHECK(book.depth(5).bids.size() == 2);
}

TEST_CASE("depth does not change the book") {
    OrderBook book;
    fillSampleBook(book);
    const auto before = book.restingOrderCount();
    book.depth(5);
    CHECK(book.restingOrderCount() == before);
    CHECK(book.getTrades().empty());
}

// ---------------------------------------------------------------------------------
// costToBuy

namespace {
// asks: 101.00 x5 (id 1), 101.00 x5 (id 2), 102.00 x10 (id 3), 105.00 x3 (id 4)
void fillAsks(OrderBook& book) {
    book.addOrder(limit(1, SELL, 101.0, 5));
    book.addOrder(limit(2, SELL, 101.0, 5));
    book.addOrder(limit(3, SELL, 102.0, 10));
    book.addOrder(limit(4, SELL, 105.0, 3));
}
}  // namespace

TEST_CASE("costToBuy within the first level") {
    OrderBook book;
    fillAsks(book);
    auto q = book.costToBuy(7);
    CHECK(q.available == 7);
    CHECK(q.cost == 7 * toTicks(101.0));
}

TEST_CASE("costToBuy across several levels pays each level's own price") {
    OrderBook book;
    fillAsks(book);
    auto q = book.costToBuy(12);   // 10 @ 101.00 and 2 @ 102.00
    CHECK(q.available == 12);
    CHECK(q.cost == 10 * toTicks(101.0) + 2 * toTicks(102.0));
}

TEST_CASE("costToBuy for more than is on offer reports what is available") {
    OrderBook book;
    fillAsks(book);
    auto q = book.costToBuy(1000);   // only 23 shares are for sale
    CHECK(q.available == 23);
    CHECK(q.cost == 10 * toTicks(101.0) + 10 * toTicks(102.0) + 3 * toTicks(105.0));
}

TEST_CASE("costToBuy with nothing to buy") {
    OrderBook empty;
    CHECK(empty.costToBuy(5).available == 0);
    CHECK(empty.costToBuy(5).cost == 0);

    OrderBook book;
    fillAsks(book);
    CHECK(book.costToBuy(0).available == 0);
    CHECK(book.costToBuy(0).cost == 0);
    CHECK(book.costToBuy(-3).available == 0);
    CHECK(book.costToBuy(-3).cost == 0);
}

TEST_CASE("costToBuy ignores the bids") {
    OrderBook book;
    book.addOrder(limit(1, BUY, 99.0, 50));
    CHECK(book.costToBuy(5).available == 0);
}

TEST_CASE("costToBuy does not change the book") {
    OrderBook book;
    fillAsks(book);
    const auto before = book.restingOrderCount();
    book.costToBuy(12);
    CHECK(book.restingOrderCount() == before);
    CHECK(book.getTrades().empty());
    CHECK(book.depth(5).asks[0].quantity == 10);   // level 101.00 untouched
}

TEST_CASE("costToBuy equals what a real market buy then pays") {
    for (Quantity wanted = 1; wanted <= 30; ++wanted) {
        OrderBook quoted;
        fillAsks(quoted);
        const auto q = quoted.costToBuy(wanted);

        OrderBook real;
        fillAsks(real);
        const auto result = real.addOrder(market(99, BUY, wanted));
        std::vector<Trade> trades;
        real.drainTrades(trades);

        Ticks paid = 0;
        for (const Trade& t : trades) paid += t.price * t.quantity;

        INFO("wanted = " << wanted);
        CHECK(q.available == result.filledQty);
        CHECK(q.cost == paid);
    }
}
