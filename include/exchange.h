// ----- Exchange: the rules, the accounts and the money ---------------------------
// ---------------------------------------------------------------------------------
// Used by:  The Engine will own one Exchange and give it each command in turn
//           through apply(), and will answer trader queries from it. The command
//           log replay will rebuild an Exchange by applying saved commands. The
//           tests will drive it directly.
//
// Function: Carries out every command. It checks that an order is allowed, sets
//           aside the cash or shares for it, has the OrderBook match it, settles
//           each trade by moving cash and shares between the two traders, and
//           announces what happened as events. It is the only class that changes
//           anyone's money, and only through Balance. It does no I/O, reads no
//           clock, starts no threads and uses no floating point, so the same
//           commands in the same order always give the same result.
// ---------------------------------------------------------------------------------

#pragma once

#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "account.h"
#include "messages.h"
#include "orderbook.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// Market

// Everything the exchange keeps for one symbol.
struct Market {
    OrderBook book;
    std::optional<Ticks> lastPrice;          // empty until the first trade
    Quantity volume = 0;                     // total shares traded
    std::deque<TradePrint> recentTrades;     // the latest 1,000, oldest first
};

// ---------------------------------------------------------------------------------
// Copies handed back by queries

// A one-line view of a market.
struct MarketSummary {
    Symbol symbol;
    std::optional<Ticks> lastPrice;
    std::optional<Ticks> bestBid;
    std::optional<Ticks> bestAsk;
    Quantity volume;
};

// A view of one account's money.
struct AccountSnapshot {
    AccountId id;
    std::string name;
    Balance cash;
    std::map<Symbol, Balance> shares;
};

// ---------------------------------------------------------------------------------
// Exchange

class Exchange {
public:
    // -----------------------------------------------------------------------------
    // Public: creating an exchange

    // Called once for every event the exchange announces. The exchange does not
    // know where the events go. The function must not call back into the Exchange,
    // because it runs in the middle of a command.
    using EventHandler = std::function<void(const Event&)>;

    // A new exchange has no accounts, no markets and trading is not halted.
    explicit Exchange(EventHandler onEvent);

    // -----------------------------------------------------------------------------
    // Public: commands, which change things
    //
    // Each returns the reply for that command. A refused command is a normal reply
    // carrying a reason, and changes nothing.

    // Carries out any command by calling the matching method below. The command log
    // and replay use this, because they hold commands as data.
    CommandResult apply(const Command& command);

    // Place an order: check it, set money aside, match it, settle the trades.
    SubmitResult submit(const SubmitOrder& request);

    // Cancel a resting order and release what was set aside for it.
    CancelResult cancel(const CancelOrder& request);

    // Administrator commands.
    AdminResult openAccount(const OpenAccount& request);
    AdminResult depositCash(const DepositCash& request);
    AdminResult depositShares(const DepositShares& request);
    AdminResult addSymbol(const AddSymbol& request);
    AdminResult setHalted(const SetHalted& request);

    // -----------------------------------------------------------------------------
    // Public: queries, which only look
    //
    // Each returns a copy, so the answer stays valid after later commands.

    // One line for each market, in alphabetical order of symbol.
    std::vector<MarketSummary> markets() const;

    // The best price levels on each side of a market, or nothing if the symbol is
    // unknown.
    std::optional<OrderBook::Depth> depth(const Symbol& symbol,
                                          size_t levels) const;

    // The latest public trades in a market, newest first.
    std::vector<TradePrint> recentTrades(const Symbol& symbol, size_t limit) const;

    // One account's balances, or nothing if there is no such account.
    std::optional<AccountSnapshot> account(AccountId id) const;

    // One account's live orders, lowest order ID first.
    std::vector<OpenOrder> openOrders(AccountId id) const;

    // Whether trading is paused.
    bool halted() const { return halted_; }

    // -----------------------------------------------------------------------------
    // Public: for tests

    // Checks that every rule about the books still holds, for example that no
    // balance is negative and that all the cash ever deposited is still accounted
    // for. Describes the first rule that is broken, or returns nothing if all hold.
    std::optional<std::string> findBrokenInvariant() const;

private:
    // -----------------------------------------------------------------------------
    // Private: the steps of placing an order, in the order they happen

    // Is the order allowed? Returns the reason if not.
    std::optional<Reject> validate(const Account& account,
                                   const SubmitOrder& request) const;

    // Set aside the cash (a buy) or shares (a sell) the order needs. Returns the
    // reason if there is not enough, and sets `reserved` to the amount set aside.
    std::optional<Reject> reserveFor(Account& account, const SubmitOrder& request,
                                     int64_t& reserved);

    // Move cash and shares between the two traders of one trade, and announce it.
    // `taker` is the order that arrived and caused the trade.
    void settle(const Trade& trade, OrderId taker, const Symbol& symbol);

    // Reduce an order's remaining and reserved amounts after a trade.
    void applyFill(OpenOrder& order, Ticks price, Quantity quantity);

    // Release whatever is still set aside for an order and forget the order.
    void closeOrder(OrderId id);

    // Tell the event function. An empty audience means the event is public.
    void emit(std::optional<AccountId> audience, EventBody body);

    // -----------------------------------------------------------------------------
    // Private: what the exchange keeps

    std::map<Symbol, Market> markets_;
    std::map<AccountId, Account> accounts_;
    std::map<OrderId, OpenOrder> openOrders_;

    // Everything ever deposited. Nothing else creates cash or shares, so these let
    // the invariant check prove none appeared or vanished.
    Ticks totalCash_ = 0;
    std::map<Symbol, Quantity> totalShares_;

    std::vector<Trade> tradeBuffer_;    // reused for every order
    EventHandler onEvent_;

    OrderId nextOrderId_ = 1;
    AccountId nextAccountId_ = 1;
    SeqNo nextSeq_ = 1;
    bool halted_ = false;
};
