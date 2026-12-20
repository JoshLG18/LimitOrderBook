#ifndef ANALYTICS_H
#define ANALYTICS_H

#include "trade.h"
#include "order.h"
#include <iostream>
#include <optional>

class Analytics {
public:
    int64_t totalTrades = 0;
    int64_t totalVolume = 0;
    int64_t buyOrders = 0;
    int64_t sellOrders = 0;
    int64_t totalLatencyNs = 0;
    int64_t totalValueTicks = 0; // sum of price * quantity in ticks

    void recordTrade(const Trade& trade) {
        totalTrades++;
        totalVolume += trade.quantity;
        totalLatencyNs += trade.latencyNs;
        totalValueTicks += trade.price * trade.quantity;
    }

    void recordOrder(OrderSide side) {
        if (side == OrderSide::BUY) buyOrders++;
        else sellOrders++;
    }

    // spread is only defined when both sides of the book are populated
    std::optional<double> getSpread(std::optional<double> bestBid, std::optional<double> bestAsk) const {
        if (!bestBid || !bestAsk) return std::nullopt;
        return *bestAsk - *bestBid;
    }

    double getVWAP() const {
        if (totalVolume == 0) return 0.0;
        // divide in floating point so sub-tick VWAPs are not truncated
        return static_cast<double>(totalValueTicks) / static_cast<double>(totalVolume) / TICK_DIVISOR;
    }

    double getAvgLatencyUs() const {
        if (totalTrades == 0) return 0.0;
        return static_cast<double>(totalLatencyNs) / static_cast<double>(totalTrades) / 1000.0; // ns -> us
    }

    void displaySummary(std::optional<double> bestBid, std::optional<double> bestAsk) const {
        std::cout << "\nSummary: " << std::endl;
        std::cout << "-------------------------" << std::endl;
        std::cout << "Total Trades:     " << totalTrades << std::endl;
        std::cout << "Total Volume:     " << totalVolume << std::endl;
        std::cout << "Buy Orders:       " << buyOrders << std::endl;
        std::cout << "Sell Orders:      " << sellOrders << std::endl;
        std::cout << "VWAP:             " << getVWAP() << std::endl;
        std::cout << "Avg Latency:      " << getAvgLatencyUs() << " us" << std::endl;
        std::cout << "Bid-Ask Spread:   ";
        if (auto spread = getSpread(bestBid, bestAsk)) std::cout << *spread << std::endl;
        else std::cout << "n/a" << std::endl;
    }
};

#endif
