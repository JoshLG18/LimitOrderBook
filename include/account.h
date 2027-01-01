// ----- Balance, Account and OpenOrder: a trader's money and orders ---------------
// ---------------------------------------------------------------------------------
// Used by:  The Exchange will keep one Account per trader in a map, keyed by
//           account number, and one OpenOrder per live order in a table keyed by
//           order ID. It will use an Account to find a trader's balances when an
//           order is placed or a trade settles, and an OpenOrder to find who owns
//           an order when it trades or is cancelled. It will also ask an Account
//           whether a client order ID has been seen before, to recognise retries.
//           tests/balance_tests.cpp and tests/account_tests.cpp test them.
//
// Function: Balance tracks how much of ONE thing a trader has, either cash or the
//           shares of one symbol. The amount is split into two piles: available
//           (free to use) and reserved (promised to an open order). Money only
//           moves through four methods, so a money bug can only come from four
//           places. Account is everything the exchange knows about one trader:
//           their account number, name, cash Balance, one Balance per symbol for
//           shares, the IDs of their open orders, and their latest accepted orders,
//           kept so a retry can be answered again. OpenOrder is the label on one
//           live order: who owns it, how much is left and how much is reserved for
//           it. Account keeps records and never decides whether an order is valid.
// ---------------------------------------------------------------------------------

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include "messages.h"
#include "order.h"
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

// ---------------------------------------------------------------------------------
// OpenOrder

// The label on one live order: who owns it and what is set aside for it. The order
// book only knows an order's price and quantity, so this is how the exchange finds
// whose cash or shares to settle when the order trades or is cancelled.
struct OpenOrder {
    OrderId id;
    AccountId account;      // the owner
    Symbol symbol;
    OrderSide side;
    OrderType type;
    Ticks limitPrice;       // 0 for a market order
    Quantity original;      // the quantity when the order was placed
    Quantity remaining;     // how many shares are still to trade
    int64_t reserved;       // cash set aside for a buy, shares for a sell
};

// ---------------------------------------------------------------------------------
// Remembered orders

// How many accepted orders an account remembers. Older ones are forgotten first.
inline constexpr size_t kMaxRememberedOrders = 100;

// An accepted order and the reply it got, kept so that a retry can be answered with
// the same reply.
struct RememberedOrder {
    SubmitOrder request;
    SubmitResult result;
};

// ---------------------------------------------------------------------------------
// Account

class Account {
public:
    // -----------------------------------------------------------------------------
    // Public: creating an account

    // A new account starts with no cash, no shares and no open orders.
    Account(AccountId id, std::string name) : id_(id), name_(std::move(name)) {}

    // -----------------------------------------------------------------------------
    // Public: who the account belongs to

    // The account number, fixed when the account is created.
    AccountId id() const { return id_; }

    // A label for the trader, such as "alice".
    const std::string& name() const { return name_; }

    // -----------------------------------------------------------------------------
    // Public: the balances
    //
    // These hand back the Balance itself, so the exchange can call credit, reserve,
    // release and spendReserved on it. The Balance enforces the money rules.

    // The trader's cash.
    Balance& cash() { return cash_; }
    const Balance& cash() const { return cash_; }

    // The trader's shares of one symbol. The first time a symbol is asked for, an
    // empty Balance is created for it, so no set-up step is needed.
    Balance& shares(const Symbol& symbol) { return shares_[symbol]; }

    // Every symbol the trader has held shares of, in alphabetical order.
    const std::map<Symbol, Balance>& allShares() const { return shares_; }

    // -----------------------------------------------------------------------------
    // Public: open orders
    //
    // The account only keeps the IDs of its live orders. The details of each order
    // are kept by the exchange.

    // Note that an order of this trader's is now live.
    // Throws std::logic_error if that ID is already recorded.
    void addOpenOrder(OrderId id) {
        if (openOrders_.count(id) > 0) {
            throw std::logic_error("order is already recorded as open");
        }
        openOrders_.insert(id);
    }

    // Note that an order has finished or been cancelled.
    // Throws std::logic_error if that ID is not recorded.
    void removeOpenOrder(OrderId id) {
        if (openOrders_.count(id) == 0) {
            throw std::logic_error("order is not recorded as open");
        }
        openOrders_.erase(id);
    }

    // The IDs of the live orders, lowest first, which is oldest first.
    const std::set<OrderId>& openOrderIds() const { return openOrders_; }

    // How many live orders the trader has.
    size_t openOrderCount() const { return openOrders_.size(); }

    // -----------------------------------------------------------------------------
    // Public: remembering recent orders
    //
    // This is what makes a retry safe. If a reply gets lost, a trader cannot tell
    // whether their order went through, so they send it again with the same client
    // order ID and get the original reply back instead of a second order.

    // Store an accepted order and its reply under the order's client order ID. Once
    // kMaxRememberedOrders are stored, the oldest is forgotten to make room.
    // Rejected orders are not stored, so a trader can fix the problem and reuse
    // the ID.
    // Throws std::logic_error if that client order ID is already stored.
    void remember(const SubmitOrder& request, const SubmitResult& result) {
        if (findRemembered(request.clientOrderId).has_value()) {
            throw std::logic_error("client order ID is already remembered");
        }
        recentOrders_.push_back(RememberedOrder{request, result});
        if (recentOrders_.size() > kMaxRememberedOrders) {
            recentOrders_.pop_front();
        }
    }

    // The stored order and reply for a client order ID, or nothing if that ID is
    // not remembered.
    std::optional<RememberedOrder> findRemembered(
        const std::string& clientOrderId) const {
        for (const RememberedOrder& remembered : recentOrders_) {
            if (remembered.request.clientOrderId == clientOrderId) {
                return remembered;
            }
        }
        return std::nullopt;
    }

private:
    // -----------------------------------------------------------------------------
    // Private: the records

    AccountId id_;
    std::string name_;
    Balance cash_;
    std::map<Symbol, Balance> shares_;
    std::set<OrderId> openOrders_;
    std::deque<RememberedOrder> recentOrders_;   // oldest first
};
