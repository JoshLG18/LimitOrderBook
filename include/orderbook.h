// ----- OrderBook: the matching engine --------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  src/main.cpp (the CLI), bench/benchmark.cpp, tests/tests.cpp and
//           tests/orderbook_additions_tests.cpp. The Exchange (docs/SPEC.md section
//           6) will own one per symbol.
//
// Function: Holds resting buy and sell orders by price level and matches incoming
//           limit and market orders with price-time priority, trading at the
//           resting order's price. Cancels by ID in O(1). Knows nothing about
//           accounts or money. depth, costToBuy and drainTrades give the Exchange
//           what it needs (docs/SPEC.md section 5).
// ---------------------------------------------------------------------------------

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>
#include "order.h"
#include "trade.h"
#include "analytics.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// Results of adding an order

// Why an order was accepted or rejected by addOrder
enum class AddStatus {
    ACCEPTED,
    INVALID_PRICE,    // limit order with a price <= 0
    INVALID_QUANTITY, // quantity <= 0
    DUPLICATE_ID      // an order with this ID is already resting on the book
};

// Outcome of addOrder
struct AddResult {
    AddStatus status = AddStatus::ACCEPTED;
    OrderStatus orderStatus = OrderStatus::PENDING; // final state of the incoming order
    int64_t filledQty = 0;
    int64_t remainingQty = 0; // rests on the book (limit) or is cancelled (market)

    bool accepted() const { return status == AddStatus::ACCEPTED; }
};

// ---------------------------------------------------------------------------------
// The order book

class OrderBook {
private:
    // -----------------------------------------------------------------------------
    // Private: storage and matching
    // Each price level is a FIFO list: time priority within a level, and list iterators stay
    // valid when other elements are erased, which is what makes cancellation O(1).
    using Level = std::list<Order>;
    using Bids = std::map<int64_t, Level, std::greater<int64_t>>; // best (highest) bid at begin()
    using Asks = std::map<int64_t, Level>;                       // best (lowest) ask at begin()

    // Where a resting order lives, so it can be found without scanning the book
    struct Locator {
        OrderSide side;
        int64_t price;
        Level::iterator it;
    };

    Bids bids; // buy orders
    Asks asks; // sell orders
    std::vector<Trade> trades; // stores the trades made
    std::unordered_map<int, Locator> orderIndex; // order ID -> location of the resting order

    // Does the incoming order's limit allow trading at levelPrice? Market orders accept any price.
    static bool crosses(const Order& incoming, int64_t levelPrice) {
        if (incoming.type == OrderType::MARKET) return true;

        return incoming.side == OrderSide::BUY ? levelPrice <= incoming.price
                                               : levelPrice >= incoming.price;
    }

    // Match the incoming order against the opposite side of the book, best price first.
    // Trades always execute at the resting (maker) order's price.
    template <typename Book>
    void sweep(Order& incoming, Book& opposite, std::chrono::high_resolution_clock::time_point start) {

        // loop through as long as the incoming has quantity and there are restings
        while (incoming.quantity > 0 && !opposite.empty()) {

            // get the best price level from the opposite side
            auto levelIt = opposite.begin(); // best price level (highest bid or lowest ask)
            const int64_t levelPrice = levelIt->first; // the price of the best resting order
            if (!crosses(incoming, levelPrice)) break; // incoming order's limit does not cross the best resting price

            Level& level = levelIt->second; // the list of resting orders at that price level
            Order& resting = level.front(); // the oldest resting order at that price level
            const int64_t tradeQty = std::min(incoming.quantity, resting.quantity); // set the trade quantity to the smaller of the two orders

            // record the trade and update the orders
            const bool incomingIsBuy = incoming.side == OrderSide::BUY;
            const auto end = std::chrono::high_resolution_clock::now();
            const auto latency = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();

            trades.push_back(Trade{
                incomingIsBuy ? incoming.id : resting.id,
                incomingIsBuy ? resting.id : incoming.id,
                tradeQty, levelPrice, latency,
                std::chrono::duration_cast<std::chrono::nanoseconds>(end.time_since_epoch())});

            analytics.recordTrade(trades.back());

            // update the orders' quantities and filled quantities
            incoming.quantity -= tradeQty;
            resting.quantity -= tradeQty;
            incoming.filledQty += tradeQty;
            resting.filledQty += tradeQty;

            // update the resting order's status and remove it from the book if fully filled
            if (resting.quantity == 0) {
                resting.status = OrderStatus::FILLED;

                orderIndex.erase(resting.id); // remove it from the index before erasing it from the book
                level.pop_front(); // remove the fully filled resting order from the price level

                if (level.empty()) opposite.erase(levelIt); // remove empty price levels
            } else {
                resting.status = OrderStatus::PARTIAL;
            }
        }
    }

    template <typename Book>
    void rest(Order& order, Book& book) {
        Level& level = book[order.price]; // creates the price level in the book if it does not exist
        level.push_back(order); // add the order to the end of the list at that price
        orderIndex[order.id] = Locator{order.side, order.price, std::prev(level.end())}; // store the order's location in the index
    }

    template <typename Book>
    void printSide(const Book& book) const {
        std::cout << "-------------------------" << std::endl;
        for (const auto& [price, level] : book) {
            int64_t totalVolume = 0;
            for (const Order& o : level) totalVolume += o.quantity;
            std::cout << "Price: " << fromTicks(price) << " Quantity: " << totalVolume << std::endl;
        }
        std::cout << "-------------------------" << std::endl;
    }

public:
    // -----------------------------------------------------------------------------
    // Public: construction and queries
    Analytics analytics;

    // orderIndex holds iterators into this book's own lists. A copy's iterators would point into
    // the original, so cancelling on the copy would corrupt memory. Copying is therefore disabled.
    OrderBook() = default;
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    // best prices are empty when that side of the book has no orders
    std::optional<double> getBestBid() const {
        if (bids.empty()) return std::nullopt;
        return fromTicks(bids.begin()->first);
    }
    std::optional<double> getBestAsk() const {
        if (asks.empty()) return std::nullopt;
        return fromTicks(asks.begin()->first);
    }

    const std::vector<Trade>& getTrades() const { return trades; }

    bool hasOrder(int orderId) const { return orderIndex.count(orderId) > 0; }
    size_t restingOrderCount() const { return orderIndex.size(); }

    // -----------------------------------------------------------------------------
    // Public: adding and cancelling orders
    // Add an order to the book. Invalid orders are rejected and leave the book untouched.
    // Limit orders match first and any remainder rests; a market order's unfilled remainder is cancelled.
    AddResult addOrder(Order order) {
        auto start = std::chrono::high_resolution_clock::now();

        // validate the order being added
        AddResult result;
        if (order.quantity <= 0) result.status = AddStatus::INVALID_QUANTITY;
        else if (order.type == OrderType::LIMIT && order.price <= 0) result.status = AddStatus::INVALID_PRICE;
        else if (orderIndex.count(order.id)) result.status = AddStatus::DUPLICATE_ID;
        if (!result.accepted()) return result;

        analytics.recordOrder(order.side);

        // depending on the side of the incoming order, sweep opposing trades
        if (order.side == OrderSide::BUY) sweep(order, asks, start);
        else sweep(order, bids, start);

        // if the order is not full filled, either rest it (limit) or cancel it (market)
        if (order.quantity > 0) {
            if (order.type == OrderType::LIMIT) {
                order.status = order.filledQty > 0 ? OrderStatus::PARTIAL : OrderStatus::PENDING;
                if (order.side == OrderSide::BUY) rest(order, bids);
                else rest(order, asks);

            } else {
                order.status = OrderStatus::CANCELLED; // market orders never rest
            }
        } else {
            order.status = OrderStatus::FILLED;
        }

        // fill in the result to return to the caller
        result.orderStatus = order.status;
        result.filledQty = order.filledQty;
        result.remainingQty = order.quantity;

        return result;
    }

    // Cancel a resting order by ID in O(1). 
    // Returns false if there is no such resting order.
    bool cancelOrder(int orderId) {
        auto indexIt = orderIndex.find(orderId); // find the order in the index returning the iterator to the map entry
        if (indexIt == orderIndex.end()) return false; // not found

        // erase the order from the book and the index
        const Locator loc = indexIt->second; // copy the locator that is the value in the map entry
        auto cancelFrom = [&](auto& book) {
            auto levelIt = book.find(loc.price); // creates an iterator to the price level in the book

            loc.it->status = OrderStatus::CANCELLED; // mark the order as cancelled in the book
            levelIt->second.erase(loc.it); // erase the order from the level
            if (levelIt->second.empty()) book.erase(levelIt); // remove the price level if empty
        };

        // cancel the order from the appropriate side of the book
        if (loc.side == OrderSide::BUY) cancelFrom(bids);
        else cancelFrom(asks);

        // erase the order from the index
        orderIndex.erase(indexIt);

        return true;
    }

    // -----------------------------------------------------------------------------
    // Public: printing
    // create a function to show the current state of the order book
    void showOrderBook() const {
        std::cout << "\nCurrent Order Book:" << std::endl;
        std::cout << "-------------------------" << std::endl;

        std::cout << "\nBids:" << std::endl;
        printSide(bids);

        std::cout << "\nAsks:" << std::endl;
        printSide(asks);
    }

    // function to show all the trades made
    void showTrades() const {
        std::cout << "\nTrades made: " << std::endl;
        std::cout << "-------------------------" << std::endl;
        for (const Trade& t : trades) {
            std::cout << "Buy ID: " << t.buyOrderID
                << " Sell ID: " << t.sellOrderID
                << " Price: " << fromTicks(t.price)
                << " Quantity: " << t.quantity
                << " Latency: " << t.latencyNs << std::endl;
        }
    }

    // -----------------------------------------------------------------------------
    // Public: additions for the exchange (docs/SPEC.md section 5)

    // One price level as seen from outside: the total remaining quantity of all orders resting there.
    struct DepthLevel { Ticks price; Quantity quantity; int orderCount; };
    struct Depth      { std::vector<DepthLevel> bids, asks; };   // best price first on both sides

    // The best `levels` prices on each side, as data (showOrderBook only prints).
    // Costs O(levels + orders in those levels). Does not change the book.
    Depth depth(size_t levels) const {
        Depth d;

        // loop through the bids and asks adding up the total quantity at each price level until we reach the requested number of levels
        for (const auto& [price, level] : bids) {
            if (d.bids.size() == levels) break;
            Quantity total = 0;
            for (const Order& o : level) total += o.quantity;
            d.bids.push_back(DepthLevel{price, total, static_cast<int>(level.size())});
        }

        for (const auto& [price, level] : asks) {
            if (d.asks.size() == levels) break;
            Quantity total = 0;
            for (const Order& o : level) total += o.quantity;
            d.asks.push_back(DepthLevel{price, total, static_cast<int>(level.size())});
        }

        return d;
    }

    // What a market buy of `wanted` shares would get right now: how many shares are for sale
    // (up to `wanted`) and what they would cost in total, each at its own level's price.
    // A market order has no limit price, so the exchange needs this to reserve enough cash first.
    // Walks the asks best price first without changing them. Assumes the limits in types.h, which
    // keep price * quantity far below the int64_t maximum.
    struct BuyQuote { Quantity available; Ticks cost; };

    BuyQuote costToBuy(Quantity wanted) const {
        BuyQuote quote{0, 0}; 

        for (const auto& [price, level] : asks) {
            for (const Order& resting : level) {
                if (quote.available >= wanted) return quote;
                const Quantity take = std::min(wanted - quote.available, resting.quantity);
                quote.available += take;
                quote.cost += take * price;
            }
        }
        
        return quote;
    }

    // Hand over the trades made since the last call, oldest first, and forget them here.
    // `out` is cleared first. Swapping (rather than copying) reuses the vectors' memory.
    // Analytics have already counted these trades, so draining does not change them.
    void drainTrades(std::vector<Trade>& out) {
        out.clear();
        out.swap(trades);
    }
};
