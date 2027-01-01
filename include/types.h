// ----- Shared types and limits for the mini exchange -----------------------------
// ---------------------------------------------------------------------------------
// Used by:  include/orderbook.h uses Ticks and Quantity. The account, command and
//           exchange headers (docs/SPEC.md sections 6-7) will use all of it.
//           tests/types_tests.cpp checks that the limits cannot overflow.
//
// Function: Gives plain values meaningful names (`Ticks price`, not `int64_t
//           price`) and fixes the size limits that keep every price, balance and
//           total inside int64_t. docs/SPEC.md section 4 explains why each limit
//           has the value it has.
// ---------------------------------------------------------------------------------

#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// ---------------------------------------------------------------------------------
// Types

using Ticks     = int64_t;      // price or cash; 100 ticks = 1.00
using Quantity  = int64_t;      // number of shares
using OrderId   = int;          // same type as the existing Order::id
using AccountId = int;
using SeqNo     = uint64_t;     // position of an event in the event stream
using Symbol    = std::string;  // 1-8 characters, A-Z and 0-9

// ---------------------------------------------------------------------------------
// Limits

inline constexpr Ticks    kMaxPrice       = 10'000'000;   // 100,000.00
inline constexpr Quantity kMaxQuantity    = 100'000;      // per order
inline constexpr int64_t  kMaxTotalSupply = 1'000'000'000'000'000'000;  // all cash, or all shares of one symbol
inline constexpr size_t   kMaxOpenOrders  = 200;          // per account
inline constexpr size_t   kMaxSymbolLength = 8;          // characters in a symbol
inline constexpr size_t   kMaxClientIdLength = 64;        // characters in a client order ID
inline constexpr size_t   kMaxRecentTrades   = 1000;      // public trades kept per market

