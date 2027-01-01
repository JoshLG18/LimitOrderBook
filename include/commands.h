// ----- Commands: every request the exchange accepts ------------------------------
// ---------------------------------------------------------------------------------
// Used by:  The HTTP server will build a SubmitOrder or CancelOrder from each
//           trader's request. The admin commands will come from the config file and
//           the daemon's own console, never from the network. The Exchange will
//           carry out each command, and the command log will save every command
//           before it runs, so that replaying the log repeats them in order.
//
// Function: One small record for each kind of request. They are plain data with no
//           behaviour, so a command can be saved to a file and read back unchanged.
//           Command is "exactly one of these seven".
// ---------------------------------------------------------------------------------

#pragma once

#include <string>
#include <variant>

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
