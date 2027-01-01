// ----- Balance: one asset, split into available and reserved ---------------------
// ---------------------------------------------------------------------------------
// Used by:  Account (added to this file next) will hold one Balance for cash and
//           one Balance per symbol for shares. The Exchange will move money
//           through it when an order is placed, when a trade settles and when an
//           order is cancelled. tests/balance_tests.cpp will test it.
//
// Function: Tracks how much of ONE thing a trader has, either cash or the shares of
//           one symbol. The amount is split into two piles: available (free to use)
//           and reserved (promised to an open order). Money only moves through four
//           methods, so a money bug can only come from four places.
// ---------------------------------------------------------------------------------

#pragma once

#include <cstdint>
#include <stdexcept>

#include "types.h"

// ---------------------------------------------------------------------------------
// Balance

class Balance {
public:
    // -----------------------------------------------------------------------------
    // Public: reading the amounts

    // Free to use right now.
    int64_t available() const { return available_; }

    // Promised to open orders. It still belongs to the trader but cannot be spent.
    int64_t reserved() const { return reserved_; }

    // Both piles added together.
    int64_t total() const { return available_ + reserved_; }

    // -----------------------------------------------------------------------------
    // Public: the four ways to change the amounts

    // Money arrives: available += amount.
    // Used for deposits and for money received from a trade.
    // Throws std::logic_error if total() would go above kMaxTotalSupply (types.h).
    void credit(int64_t amount) {
        requireNotNegative(amount);
        // total() never exceeds the limit, so this subtraction cannot overflow
        if (amount > kMaxTotalSupply - total()) {
            throw std::logic_error("credit would go over the supply limit");
        }
        available_ += amount;
    }

    // Set money aside for an open order: available -> reserved.
    // Returns false, and changes nothing, if amount is more than available.
    // This is the only method that can fail in normal use.
    bool reserve(int64_t amount) {
        requireNotNegative(amount);
        if (amount > available_) return false;
        available_ -= amount;
        reserved_ += amount;
        return true;
    }

    // Cancel a promise: reserved -> available.
    // Used when an order is cancelled, or trades at a better price than its limit.
    // Throws std::logic_error if amount is more than reserved.
    void release(int64_t amount) {
        requireNotNegative(amount);
        if (amount > reserved_) {
            throw std::logic_error("cannot release more than is reserved");
        }
        reserved_ -= amount;
        available_ += amount;
    }

    // The reserved money leaves for good, because a trade happened.
    // reserved -= amount.
    // The other side of the trade receives it with credit().
    // Throws std::logic_error if amount is more than reserved.
    void spendReserved(int64_t amount) {
        requireNotNegative(amount);
        if (amount > reserved_) {
            throw std::logic_error("cannot spend more than is reserved");
        }
        reserved_ -= amount;
    }

private:
    // -----------------------------------------------------------------------------
    // Private: the two piles. Only the four methods above change them.

    int64_t available_ = 0;
    int64_t reserved_  = 0;

    // A negative amount can only come from a mistake elsewhere in the exchange.
    static void requireNotNegative(int64_t amount) {
        if (amount < 0) throw std::logic_error("amount must not be negative");
    }
};
