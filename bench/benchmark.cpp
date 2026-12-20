// Throughput benchmark: replays a deterministic pseudo-random order flow through the book.
//   ./build/benchmark [num_orders]

#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <random>
#include <vector>
#include "orderbook.h"

int main(int argc, char** argv) {
    const int n = argc > 1 ? std::atoi(argv[1]) : 1'000'000;
    if (n <= 0) { std::cerr << "usage: benchmark [num_orders]\n"; return 1; }

    // Pre-generate the flow so RNG cost is not measured. Prices cluster around 100.00 so
    // a realistic share of orders cross the spread; ~10% of operations are cancels.
    std::mt19937_64 rng(42);
    std::normal_distribution<double> priceDist(100.0, 0.5);
    std::uniform_int_distribution<int> qtyDist(1, 100);
    std::uniform_int_distribution<int> pct(0, 99);

    struct Op { bool cancel; Order order; };
    std::vector<Op> ops;
    ops.reserve(n);
    for (int id = 1; id <= n; ++id) {
        if (id > 10 && pct(rng) < 10) {
            int target = std::uniform_int_distribution<int>(1, id - 1)(rng);
            ops.push_back({true, Order(target, OrderSide::BUY, 1, 1, OrderType::LIMIT)});
        } else {
            OrderSide side = pct(rng) < 50 ? OrderSide::BUY : OrderSide::SELL;
            OrderType type = pct(rng) < 5 ? OrderType::MARKET : OrderType::LIMIT;
            ops.push_back({false, Order(id, side, toTicks(priceDist(rng)), qtyDist(rng), type)});
        }
    }

    OrderBook book;
    auto start = std::chrono::steady_clock::now();
    for (auto& op : ops) {
        if (op.cancel) book.cancelOrder(op.order.id);
        else book.addOrder(op.order);
    }
    auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    std::cout << std::fixed << std::setprecision(0)
              << "operations:  " << n << "\n"
              << "trades:      " << book.getTrades().size() << "\n"
              << "resting:     " << book.restingOrderCount() << "\n"
              << std::setprecision(3) << "elapsed:     " << elapsed << " s\n"
              << std::setprecision(0) << "throughput:  " << n / elapsed << " ops/s\n"
              << "avg per op:  " << elapsed / n * 1e9 << " ns\n";
    return 0;
}
