// ----- Messages: what goes into the exchange and what comes back -----------------
// ---------------------------------------------------------------------------------
// Used by:  The HTTP server will build a SubmitOrder or CancelOrder from each
//           trader's request and turn the reply back into JSON. The admin commands
//           will come from the config file and the daemon's own console, never from
//           the network. The Exchange will carry out each command and return its
//           result, and the command log will save every command before it runs, so
//           that replaying the log repeats them in order.
//
// Function: One small record for each kind of request (a command) and for each kind
//           of reply (a result). They are plain data with no behaviour, so a
//           command can be saved to a file and read back unchanged. Command is
//           "exactly one of the seven requests", and CommandResult is "exactly one
//           of the three replies". A refused request is a normal reply, not an
//           error.
// ---------------------------------------------------------------------------------

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "order.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// Commands a trader can send

// Place an order.
struct SubmitOrder {
    // Whose order it is. The HTTP server fills this in from the trader's API key,
    // so a trader can never claim to be someone else.
    AccountId account;

    // Chosen by the trader, for example "a-17". Sending the same one again is a
    // retry, and gets the original answer back instead of placing a second order.
    std::string clientOrderId;

    Symbol symbol;
    OrderSide side;        // BUY or SELL
    OrderType type;        // LIMIT or MARKET
    Ticks price;           // the limit price in ticks, or 0 for a market order
    Quantity quantity;     // how many shares

    // Lets the exchange tell a genuine retry from a different order that reuses
    // an ID.
    bool operator==(const SubmitOrder&) const = default;
};

// Cancel an order that is still resting in the book.
struct CancelOrder {
    AccountId account;     // must be the trader who placed the order
    OrderId order;
};

// ---------------------------------------------------------------------------------
// Commands only the administrator can send

// Create an account. The exchange chooses its account number.
struct OpenAccount {
    std::string name;
};

// Give an account cash.
struct DepositCash {
    AccountId account;
    Ticks amount;
};

// Give an account shares of one symbol.
struct DepositShares {
    AccountId account;
    Symbol symbol;
    Quantity amount;
};

// Start a market for a symbol.
struct AddSymbol {
    Symbol symbol;
};

// Pause or resume all trading.
struct SetHalted {
    bool halted;
};

// ---------------------------------------------------------------------------------
// Command

// Exactly one of the seven requests above.
using Command = std::variant<SubmitOrder, CancelOrder, OpenAccount,
                             DepositCash, DepositShares, AddSymbol, SetHalted>;

// ---------------------------------------------------------------------------------
// Why a command was refused

// A refusal is a normal outcome, for example a trader who cannot afford an
// order, so it comes back as a value. Exceptions are kept for bugs.
enum class RejectReason {
    UNKNOWN_ACCOUNT,         // there is no account with that number
    UNKNOWN_SYMBOL,          // there is no market for that symbol
    UNKNOWN_ORDER,           // no such open order, or it belongs to someone else

    INVALID_SYMBOL,          // not 1 to 8 characters of A-Z and 0-9
    INVALID_PRICE,           // a limit order's price is outside the allowed range
    INVALID_QUANTITY,        // the quantity is outside the allowed range
    INVALID_AMOUNT,          // a deposit amount is not allowed
    INVALID_CLIENT_ID,       // not 1 to 64 printable characters without spaces

    INSUFFICIENT_CASH,       // not enough available cash to set aside
    INSUFFICIENT_SHARES,     // not enough available shares to set aside
    NO_LIQUIDITY,            // a market order with no one to trade with

    CLIENT_ID_REUSED,        // that client order ID was used for a different order
    TOO_MANY_OPEN_ORDERS,    // the trader is already at the limit of open orders
    SYMBOL_EXISTS,           // a market for that symbol already exists
    HALTED                   // trading is paused, so new orders are refused
};

// A refusal: the reason and, for the INSUFFICIENT_ reasons, how much was needed
// and how much was available, so the message can say by how much.
struct Reject {
    RejectReason reason;
    int64_t required  = 0;
    int64_t available = 0;
};

// ---------------------------------------------------------------------------------
// Replies

// One trade that an order took part in.
struct Execution {
    Ticks price;
    Quantity quantity;
};

// The reply to a SubmitOrder.
struct SubmitResult {
    std::optional<Reject> reject;   // empty if the order was accepted
    OrderId order = 0;              // the exchange's ID for the order
    OrderStatus status = OrderStatus::PENDING;
    Quantity filled = 0;            // how many shares traded straight away
    Quantity remaining = 0;         // still resting (limit) or cancelled (market)
    std::vector<Execution> executions;   // each trade, in the order it happened
    bool duplicate = false;         // true for a retry: this is the original reply
};

// The reply to a CancelOrder.
struct CancelResult {
    std::optional<Reject> reject;   // empty if the order was cancelled
    Quantity cancelled = 0;         // how many shares were still resting
};

// The reply to any admin command.
struct AdminResult {
    std::optional<Reject> reject;   // empty if it worked
    AccountId account = 0;          // the new account number, for OpenAccount
};

// ---------------------------------------------------------------------------------
// CommandResult

// Exactly one of the three replies above.
using CommandResult = std::variant<SubmitResult, CancelResult, AdminResult>;
