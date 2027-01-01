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
#include <stdexcept>
#include <string>
#include <utility>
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
    explicit Exchange(EventHandler onEvent) : onEvent_(std::move(onEvent)) {
        if (!onEvent_) {
            throw std::logic_error("the exchange needs an event handler");
        }
    }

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

    // Create an account with the next account number. Any name is accepted.
    AdminResult openAccount(const OpenAccount& request) {
        const AccountId id = nextAccountId_;
        ++nextAccountId_;
        accounts_.emplace(id, Account(id, request.name));

        AdminResult result;
        result.account = id;
        return result;
    }

    // Give an account cash. Refused if the account is unknown, or if the amount
    // is not positive or would take all the cash in the exchange over the supply
    // limit.
    AdminResult depositCash(const DepositCash& request) {
        Account* account = findAccount(request.account);
        if (account == nullptr) return refusal(RejectReason::UNKNOWN_ACCOUNT);
        if (!depositAllowed(request.amount, totalCash_)) {
            return refusal(RejectReason::INVALID_AMOUNT);
        }

        account->cash().credit(request.amount);
        totalCash_ += request.amount;
        emit(request.account, Deposited{std::nullopt, request.amount});

        AdminResult result;
        result.account = request.account;
        return result;
    }

    // Give an account shares of one symbol. Refused if the account or the symbol
    // is unknown, or if the amount is not positive or would take all the shares of
    // that symbol over the supply limit.
    AdminResult depositShares(const DepositShares& request) {
        Account* account = findAccount(request.account);
        if (account == nullptr) return refusal(RejectReason::UNKNOWN_ACCOUNT);
        if (markets_.count(request.symbol) == 0) {
            return refusal(RejectReason::UNKNOWN_SYMBOL);
        }
        if (!depositAllowed(request.amount, totalShares_.at(request.symbol))) {
            return refusal(RejectReason::INVALID_AMOUNT);
        }

        account->shares(request.symbol).credit(request.amount);
        totalShares_.at(request.symbol) += request.amount;
        emit(request.account, Deposited{request.symbol, request.amount});

        AdminResult result;
        result.account = request.account;
        return result;
    }

    // Start a market. Refused if the symbol is not 1 to 8 letters and digits, or if
    // the market already exists.
    AdminResult addSymbol(const AddSymbol& request) {
        if (!isValidSymbol(request.symbol)) {
            return refusal(RejectReason::INVALID_SYMBOL);
        }
        if (markets_.count(request.symbol) > 0) {
            return refusal(RejectReason::SYMBOL_EXISTS);
        }

        markets_.try_emplace(request.symbol);       // an empty market
        totalShares_[request.symbol] = 0;
        emit(std::nullopt, SymbolAdded{request.symbol});
        return AdminResult{};
    }

    // Pause or resume trading. Announces the change every time, even if the state
    // was already that way.
    AdminResult setHalted(const SetHalted& request) {
        halted_ = request.halted;
        emit(std::nullopt, HaltChanged{halted_});
        return AdminResult{};
    }

    // -----------------------------------------------------------------------------
    // Public: queries, which only look
    //
    // Each returns a copy, so the answer stays valid after later commands.

    // One line for each market, in alphabetical order of symbol.
    std::vector<MarketSummary> markets() const {
        std::vector<MarketSummary> summaries;
        for (const auto& [symbol, market] : markets_) {
            MarketSummary summary{symbol, market.lastPrice, std::nullopt,
                                  std::nullopt, market.volume};

            OrderBook::Depth top = market.book.depth(1);
            if (!top.bids.empty()) summary.bestBid = top.bids.front().price;
            if (!top.asks.empty()) summary.bestAsk = top.asks.front().price;

            summaries.push_back(summary);
        }
        return summaries;
    }

    // The best price levels on each side of a market, or nothing if the symbol is
    // unknown.
    std::optional<OrderBook::Depth> depth(const Symbol& symbol,
                                          size_t levels) const;

    // The latest public trades in a market, newest first.
    std::vector<TradePrint> recentTrades(const Symbol& symbol, size_t limit) const;

    // One account's balances, or nothing if there is no such account.
    std::optional<AccountSnapshot> account(AccountId id) const {
        const Account* found = findAccount(id);
        if (found == nullptr) return std::nullopt;
        return AccountSnapshot{found->id(), found->name(), found->cash(),
                               found->allShares()};
    }

    // One account's live orders, lowest order ID first.
    std::vector<OpenOrder> openOrders(AccountId id) const;

    // Whether trading is paused.
    bool halted() const { return halted_; }

    // -----------------------------------------------------------------------------
    // Public: for tests

    // Checks that every rule about the books still holds, for example that no
    // balance is negative and that all the cash ever deposited is still accounted
    // for. Describes the first rule that is broken, or returns nothing if all hold.
    std::optional<std::string> findBrokenInvariant() const {
        Ticks cashInAccounts = 0;
        std::map<Symbol, Quantity> sharesInAccounts;

        for (const auto& [id, account] : accounts_) {
            const std::string who = "account " + std::to_string(id);

            const Balance& cash = account.cash();
            if (cash.available() < 0 || cash.reserved() < 0) {
                return who + " has negative cash";
            }
            cashInAccounts += cash.total();

            for (const auto& [symbol, balance] : account.allShares()) {
                if (balance.available() < 0 || balance.reserved() < 0) {
                    return who + " has negative " + symbol + " shares";
                }
                sharesInAccounts[symbol] += balance.total();
            }
        }

        // Cash and shares only enter through deposits, so the totals must agree.
        if (cashInAccounts != totalCash_) {
            return "the accounts hold " + std::to_string(cashInAccounts) +
                   " in cash but " + std::to_string(totalCash_) + " was deposited";
        }
        for (const auto& [symbol, held] : sharesInAccounts) {
            const Quantity deposited =
                totalShares_.count(symbol) > 0 ? totalShares_.at(symbol) : 0;
            if (held != deposited) {
                return "the accounts hold " + std::to_string(held) + " " + symbol +
                       " shares but " + std::to_string(deposited) +
                       " were deposited";
            }
        }
        for (const auto& [symbol, deposited] : totalShares_) {
            if (sharesInAccounts.count(symbol) == 0 && deposited != 0) {
                return "no account holds the " + std::to_string(deposited) + " " +
                       symbol + " shares that were deposited";
            }
        }
        return std::nullopt;
    }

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
    void emit(std::optional<AccountId> audience, EventBody body) {
        Event event{nextSeq_, audience, std::move(body)};
        ++nextSeq_;
        onEvent_(event);
    }

    // -----------------------------------------------------------------------------
    // Private: small helpers

    // The account with that number, or nothing if there is none.
    Account* findAccount(AccountId id) {
        if (accounts_.count(id) == 0) return nullptr;
        return &accounts_.at(id);
    }
    const Account* findAccount(AccountId id) const {
        if (accounts_.count(id) == 0) return nullptr;
        return &accounts_.at(id);
    }

    // A reply for an admin command that was refused.
    static AdminResult refusal(RejectReason reason) {
        AdminResult result;
        result.reject = Reject{reason};
        return result;
    }

    // Is this deposit allowed? It must be positive, and must not take the total
    // held in the exchange over the supply limit. It is written as a subtraction so
    // that an enormous amount cannot overflow.
    static bool depositAllowed(int64_t amount, int64_t alreadyDeposited) {
        return amount > 0 && amount <= kMaxTotalSupply - alreadyDeposited;
    }

    // A symbol is 1 to kMaxSymbolLength characters, each a capital letter or a
    // digit.
    static bool isValidSymbol(const Symbol& symbol) {
        if (symbol.empty() || symbol.size() > kMaxSymbolLength) return false;
        for (char c : symbol) {
            const bool isLetter = c >= 'A' && c <= 'Z';
            const bool isDigit = c >= '0' && c <= '9';
            if (!isLetter && !isDigit) return false;
        }
        return true;
    }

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
