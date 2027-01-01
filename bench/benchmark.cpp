// ----- Single-threaded throughput and latency benchmark --------------------------
// ---------------------------------------------------------------------------------
// Used by:  built as the `benchmark` target in CMakeLists.txt and run by hand
//           (build/benchmark). AGENTS.md requires rerunning it after any OrderBook
//           change.
//
// Function: Generates a fixed-seed workload before any timing starts (70% limit
//           orders, 10% market orders, 20% cancellations, 1,000,000 operations).
//           Each run uses a fresh OrderBook and makes two passes over the same
//           operations: pass A measures throughput (one clock read around the whole
//           loop), pass B measures latency (a clock read around each operation).
//           Console output is suppressed while timing, because the book's own cout
//           calls hit a failed stream.
// ---------------------------------------------------------------------------------

#include "orderbook.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <random>
#include <vector>

namespace {

// ---------------------------------------------------------------------------------
// Settings and types

constexpr std::size_t kNumOps = 1'000'000;
constexpr int kRuns = 5;
constexpr uint64_t kSeed = 42;

enum class Kind : uint8_t { Limit, Market, Cancel };

struct Op {
    Kind kind;
    int cancelId;  // valid for Cancel
    Order order;   // valid for Limit/Market
};

// ---------------------------------------------------------------------------------
// Generating the workload

struct Mix { std::size_t limit = 0, market = 0, cancel = 0; };

std::vector<Op> generate(Mix& mix) {
    std::mt19937_64 rng(kSeed);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    std::uniform_int_distribution<int64_t> qty(1, 100);
    std::normal_distribution<double> offset(0.0, 25.0);  // ticks around mid
    constexpr int64_t kMid = 10000;                      // 100.00

    std::vector<Op> ops;
    ops.reserve(kNumOps);
    std::vector<int> limitIds;  // every limit order issued so far (cancel targets)
    limitIds.reserve(kNumOps);
    int nextId = 1;

    for (std::size_t i = 0; i < kNumOps; ++i) {
        double r = unit(rng);
        OrderSide side = unit(rng) < 0.5 ? OrderSide::BUY : OrderSide::SELL;
        if (r < 0.20 && !limitIds.empty()) {
            std::uniform_int_distribution<std::size_t> pick(0, limitIds.size() - 1);
            ops.push_back({Kind::Cancel, limitIds[pick(rng)], Order(0, side, 0, 0, OrderType::LIMIT)});
            ++mix.cancel;
        } else if (r < 0.30) {
            ops.push_back({Kind::Market, 0, Order(nextId++, side, 0, qty(rng), OrderType::MARKET)});
            ++mix.market;
        } else {
            // Bias passive: buys centred just below mid, sells just above; tails cross the spread.
            double skew = side == OrderSide::BUY ? -5.0 : 5.0;
            int64_t px = std::max<int64_t>(1, kMid + std::llround(skew + offset(rng)));
            int id = nextId++;
            limitIds.push_back(id);
            ops.push_back({Kind::Limit, 0, Order(id, side, px, qty(rng), OrderType::LIMIT)});
            ++mix.limit;
        }
    }
    return ops;
}

// ---------------------------------------------------------------------------------
// Running the workload

inline void apply(OrderBook& book, const Op& op) {
    switch (op.kind) {
        case Kind::Limit:
        case Kind::Market: book.addOrder(op.order); break;
        case Kind::Cancel: book.cancelOrder(op.cancelId); break;
    }
}

struct RunResult {
    double ordersPerSec;
    double p50Ns;
    double p99Ns;
    int64_t trades;
};

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];  // kRuns is odd
}

RunResult runOnce(const std::vector<Op>& ops, std::vector<uint32_t>& lat) {
    using clock = std::chrono::steady_clock;
    RunResult res{};

    std::cout.setstate(std::ios::badbit);  // keep console output out of the timed sections

    {   // pass A: throughput
        OrderBook book;
        auto t0 = clock::now();
        for (const Op& op : ops) apply(book, op);
        auto t1 = clock::now();
        double secs = std::chrono::duration<double>(t1 - t0).count();
        res.ordersPerSec = static_cast<double>(ops.size()) / secs;
        res.trades = book.analytics.totalTrades;
    }
    {   // pass B: per-operation latency
        OrderBook book;
        for (std::size_t i = 0; i < ops.size(); ++i) {
            auto t0 = clock::now();
            apply(book, ops[i]);
            auto t1 = clock::now();
            lat[i] = static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        }
    }

    std::cout.clear();

    std::sort(lat.begin(), lat.end());
    res.p50Ns = lat[lat.size() * 50 / 100];
    res.p99Ns = lat[lat.size() * 99 / 100];
    return res;
}

// ---------------------------------------------------------------------------------
// Timer overhead

// Cost of one back-to-back clock read pair, to show how much of the latency figures is timer overhead.
double timerOverheadNs() {
    using clock = std::chrono::steady_clock;
    std::vector<uint32_t> d(100000);
    for (auto& x : d) {
        auto t0 = clock::now();
        auto t1 = clock::now();
        x = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    }
    std::sort(d.begin(), d.end());
    return d[d.size() / 2];
}

}  // namespace

// ---------------------------------------------------------------------------------
// Main

int main() {
#ifndef NDEBUG
    std::printf("WARNING: not built in Release mode; numbers are not meaningful.\n");
#endif
    Mix mix;
    std::vector<Op> ops = generate(mix);  // generated before any timing
    std::vector<uint32_t> lat(ops.size());

    std::printf("ops=%zu seed=%llu limit=%zu market=%zu cancel=%zu\n", ops.size(),
                static_cast<unsigned long long>(kSeed), mix.limit, mix.market, mix.cancel);

    runOnce(ops, lat);  // untimed warm-up (page faults, caches, allocator)

    std::vector<double> tput, p50, p99;
    int64_t trades = 0;
    for (int i = 0; i < kRuns; ++i) {
        RunResult r = runOnce(ops, lat);
        std::printf("run %d: %.0f orders/s  p50=%.0f ns  p99=%.0f ns  trades=%lld\n", i + 1,
                    r.ordersPerSec, r.p50Ns, r.p99Ns, static_cast<long long>(r.trades));
        tput.push_back(r.ordersPerSec);
        p50.push_back(r.p50Ns);
        p99.push_back(r.p99Ns);
        trades = r.trades;
    }
    std::printf("median of %d runs: %.0f orders/s  p50=%.0f ns  p99=%.0f ns\n", kRuns,
                median(tput), median(p50), median(p99));
    std::printf("trades per run=%lld  timer overhead (median back-to-back now() pair)=%.0f ns\n",
                static_cast<long long>(trades), timerOverheadNs());
    return 0;
}
