# Limit Order Book (C++)

A limit order book and matching engine in modern C++ (C++20), built to replicate core matching engine behaviour found in electronic exchanges and systematic trading infrastructure.

---

## Overview

An order book is the fundamental data structure of any exchange or trading venue. It maintains a record of all outstanding buy (bid) and sell (ask) orders, matches them when prices cross, and produces a trade record. This implementation prioritises correctness first, then performance (see [Benchmark](#benchmark)), using design decisions typical of production trading systems.

---

## Features

- Limit and market order support
- Price-time priority matching (FIFO within each price level)
- Trades execute at the **resting (maker) order's price**, as on a real exchange
- O(1) order cancellation by ID (hash index straight to the order's position in its price level)
- Fixed-point integer price representation (eliminates floating-point map key bugs)
- Input validation: rejects non-positive prices/quantities and duplicate order IDs
- Order status tracking: `PENDING`, `PARTIAL`, `FILLED`, `CANCELLED`
- Nanosecond-resolution timestamps on orders and trades
- Analytics: VWAP, average match latency, bid-ask spread, volume
- Header-only engine, Catch2 unit tests and a throughput benchmark

---

## How Matching Works

Every incoming order goes through the same steps (`OrderBook::addOrder`):

1. **Validate.** Reject it if the quantity is <= 0, a limit price is <= 0, or its ID is already resting on the book.
2. **Sweep the opposite side.** A buy looks at the lowest asks, a sell at the highest bids. While the best opposite price is acceptable (`ask <= buy limit`, `bid >= sell limit`; a market order accepts any price) it trades `min(incoming qty, resting qty)` at the **resting order's price**, then moves on to the next order or price level.
3. **Rest or finish.** A limit order's unfilled remainder rests at the back of its price level's queue (the lowest time priority at that price). A market order's remainder is cancelled: a market order never rests.

### Worked example

```
Book before:   asks: 101.00 x 5 [id 1], 101.00 x 5 [id 2], 102.00 x 10 [id 3]
               bids: 100.00 x 8 [id 4]

Incoming:      BUY LIMIT id=5, price 101.00, qty 12

  trade 1:  5 @ 101.00  vs id 1   (oldest at the best price: time priority)
  trade 2:  5 @ 101.00  vs id 2
  next ask is 102.00 > 101.00 limit -> stop sweeping
  2 left over -> rests as a bid at 101.00

Book after:    asks: 102.00 x 10 [id 3]
               bids: 101.00 x 2 [id 5], 100.00 x 8 [id 4]
```

Because trades print at the *resting* price, an aggressive order can get a better price than its limit: a buy limited at 105.00 that meets a resting ask at 100.00 trades at 100.00. This is called price improvement.

---

## Design Decisions

### Fixed-point integer prices

Prices are stored as `int64_t` ticks rather than `double`. Floating-point values are unsuitable as `std::map` keys because rounding errors mean two logically equal prices may compare as unequal (`0.29 * 100` is `28.999999999999996`). A `TICK_DIVISOR` of 100 gives two decimal places of precision (e.g. £100.50 → 10050 ticks).

```cpp
static constexpr int64_t TICK_DIVISOR = 100;

inline int64_t toTicks(double price) {
    return static_cast<int64_t>(std::llround(price * TICK_DIVISOR));
}

inline double fromTicks(int64_t ticks) {
    return static_cast<double>(ticks) / TICK_DIVISOR;
}
```

All internal arithmetic (matching, VWAP numerator) is done in integer ticks; conversion to `double` happens only at the edges, for display and ratios.

### O(1) order cancellation

Each price level is a `std::list<Order>` (FIFO). An `unordered_map` index stores, for every resting order, its side, its price **and a list iterator pointing at the order itself**. `std::list` iterators stay valid when other elements are inserted or erased, so cancelling is a hash lookup, one `map::find` for the level and one `list::erase`, with no scan of the queue.

```
cancelOrder(id)  →  orderIndex lookup:   O(1)
                 →  price level lookup:  O(log P)   (P = number of price levels)
                 →  list::erase(it):     O(1)
```

A `std::queue` per level cannot erase from the middle, so cancelling meant popping and rebuilding the whole queue (O(k) in the orders at that price). Choosing the container for the operation you need is the main idea here.

### Bid and ask storage

| Structure | Container                                             | Rationale                       |
| --------- | ----------------------------------------------------- | ------------------------------- |
| Bids      | `std::map<int64_t, std::list<Order>, std::greater<>>` | Best (highest) bid at `begin()` |
| Asks      | `std::map<int64_t, std::list<Order>>`                 | Best (lowest) ask at `begin()`  |

Ordering the bid map with `std::greater` means the best price is `begin()` on both sides, so one templated `sweep` function serves buys and sells instead of duplicating the matching loop per side.

### Complexity summary

P = number of price levels on the book.

| Operation           | Complexity                                                                   |
| ------------------- | ---------------------------------------------------------------------------- |
| Add limit order     | O(log P) to rest, plus O(1) per trade and O(log P) per level it fully clears |
| Add market order    | O(1) per trade, plus O(log P) per level it fully clears                      |
| Cancel order        | O(log P)                                                                     |
| Best bid / best ask | O(1)                                                                         |

### Trade-offs and next steps

A `std::map` is cache-unfriendly: every level is a separate heap node, and so is every `std::list` element. Production engines often use a flat array of levels indexed by tick (O(1) price lookup, contiguous memory) and pooled order storage. That trades flexibility (a bounded price range) for speed. The benchmark below is the baseline to measure such changes against.

Duplicate-ID checking only covers orders currently resting on the book, so an ID can be reused once its order has filled or been cancelled.

---

## Project Structure

```
LimitOrderBook/
├── src/
│   └── main.cpp          # Interactive CLI
├── include/
│   ├── order.h           # Order class, fixed-point helpers, OrderStatus
│   ├── trade.h           # Trade struct
│   ├── orderbook.h       # Core matching engine
│   └── analytics.h       # VWAP, latency, spread tracking
├── bench/
│   └── benchmark.cpp     # Single-threaded throughput / latency benchmark
├── tests/
│   └── tests.cpp         # Catch2 unit tests
├── CMakeLists.txt
└── README.md
```

---

## Build Instructions

### Prerequisites

- CMake 3.15+
- Clang++ or G++ with C++20 support
- [Catch2](https://github.com/catchorg/Catch2) v3, needed for the tests only (e.g. `apt install catch2`, `brew install catch2`, or via [vcpkg](https://github.com/microsoft/vcpkg))

### Build

```bash
cmake -B build                   # add -DCMAKE_TOOLCHAIN_FILE=/path/to/vcpkg/scripts/buildsystems/vcpkg.cmake if using vcpkg
cmake --build build
# no Catch2? build everything except the tests:
cmake -B build -DBUILD_TESTS=OFF
```

Builds default to `Release`. Pass `-DCMAKE_BUILD_TYPE=Debug` for debugging.

### Run

```bash
./build/main                     # interactive CLI
./build/benchmark                # throughput benchmark
ctest --test-dir build           # unit tests (or ./build/tests)
```

---

## Usage

The interactive CLI accepts the following actions:

```
1. Add order       — specify ID, side (BUY/SELL), type (LIMIT/MARKET), price, quantity
2. Cancel order    — cancel a resting limit order by ID
3. Show book       — display current bids and asks with aggregate volume per level
4. Show trades     — display all matched trades with price, quantity, and latency
5. Show analytics  — display VWAP, average match latency, spread, and order counts
6. Quit
```

Invalid input is rejected with a message rather than crashing or looping.

### Example sequence

```
Add LIMIT BUY  id=1 price=100.50 qty=10   → rests on bid
Add LIMIT SELL id=2 price=101.00 qty=5    → rests on ask
Add LIMIT SELL id=3 price=100.50 qty=10   → crosses bid, triggers match
Show trades                                → Trade at 100.50, qty=10, latency=~400ns
```

---

## Tests

```bash
ctest --test-dir build --output-on-failure
```

| Area              | What is checked                                                                    |
| ----------------- | ---------------------------------------------------------------------------------- |
| Matching          | Full match, no match across a spread, partial fills (resting and incoming)         |
| Execution price   | Trades print at the resting order's price for both buys and sells                  |
| Priority          | Time priority within a level, price priority across levels, multi-level sweeps     |
| Cancel            | Removal, unknown/filled IDs, cancelling mid-queue keeps others' priority           |
| Market orders     | Buy and sell sweeps, empty book, remainder is cancelled and never rests            |
| Validation        | Zero/negative quantity, non-positive price, duplicate IDs; rejected orders ignored |
| Fixed-point/stats | `toTicks` rounding, VWAP not truncated, spread undefined on a one-sided book       |

---

## Benchmark

Single-threaded, 1,000,000 operations generated up front from a fixed seed (`std::mt19937_64`, seed 42): 70% limit orders, 10% market orders, 20% cancellations (700,363 / 99,904 / 199,733). Limit prices are normally distributed (σ = 25 ticks) around 100.00, so a share of them cross the spread; each run produces 626,294 trades. Cancels target a random previously issued limit order ID, so some hit orders that have already filled.

Each run uses a fresh book and two passes over the same operations: one for throughput (clock read around the whole loop) and one for latency (clock read around each operation). The book no longer prints during `cancelOrder`; `std::cout` is additionally put into a failed state while timing as a guard. One untimed warm-up run is followed by 5 timed runs; the figures below are the median of those 5.

**Results** (Apple M6, 12 cores; Apple clang 21.0.0; macOS, Darwin 27.0.0; `-O3 -DNDEBUG`):

| Metric                | Median of 5 runs |
| --------------------- | ---------------- |
| Throughput            | 17.2 M orders/s  |
| Latency p50           | 42 ns            |
| Latency p99           | 167 ns           |

Per-run range: 17.08–17.26 M orders/s; p50 42 ns and p99 167 ns in every run.

Caveats:
- Latency covers one `addOrder` / `cancelOrder` call (cancellations included) and uses `std::chrono::steady_clock`, whose tick on this machine is ~42 ns, so latencies are quantised to multiples of ~42 ns. The p50 is one clock tick, i.e. "under about 83 ns", not a precise 42 ns; p99 is four ticks.
- Results come from one machine, one synthetic workload and no CPU pinning. Treat them as indicative, not as exchange-realistic.

**Reproduce:**

```bash
cmake -B build -DBUILD_TESTS=OFF    # Release by default; Catch2 not needed
cmake --build build --target benchmark
./build/benchmark
```

Numbers above were measured on the code as merged from PR #1 (the earlier pre-merge baseline on the same machine was ~4.5 M orders/s with p99 ≈ 5.6 µs).

---

## Roadmap

- [x] Input validation (reject non-positive prices, quantities and duplicate IDs)
- [ ] File-based order feed (CSV replay mode)
- [ ] Order book snapshot at point in time
- [ ] Flat tick-indexed price levels (compare against the `std::map` baseline)
