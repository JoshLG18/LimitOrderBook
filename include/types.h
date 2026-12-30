#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// Names for the basic values used by the exchange.

using Ticks     = int64_t;      // price or cash; 100 ticks = 1.00
using Quantity  = int64_t;      // number of shares
using OrderId   = int;          // same type as the existing Order::id
using AccountId = int;
using SeqNo     = uint64_t;     // position of an event in the event stream
using Symbol    = std::string;  // 1-8 characters, A-Z and 0-9

inline constexpr Ticks    kMaxPrice       = 10'000'000;   // 100,000.00
inline constexpr Quantity kMaxQuantity    = 100'000;      // per order
inline constexpr int64_t  kMaxTotalSupply = 1'000'000'000'000'000'000;  // all cash, or all shares of one symbol
inline constexpr size_t   kMaxOpenOrders  = 200;          // per account

