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
#include <variant>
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
    CommandResult apply(const Command& command) {
        if (const auto* submitOrder = std::get_if<SubmitOrder>(&command)) {
            return submit(*submitOrder);
        }
        if (const auto* cancelOrder = std::get_if<CancelOrder>(&command)) {
            return cancel(*cancelOrder);
        }
        if (const auto* openAccountCommand = std::get_if<OpenAccount>(&command)) {
            return openAccount(*openAccountCommand);
        }
        if (const auto* depositCashCommand = std::get_if<DepositCash>(&command)) {
            return depositCash(*depositCashCommand);
        }
        if (const auto* depositSharesCommand =
                std::get_if<DepositShares>(&command)) {
            return depositShares(*depositSharesCommand);
        }
        if (const auto* addSymbolCommand = std::get_if<AddSymbol>(&command)) {
            return addSymbol(*addSymbolCommand);
        }
        if (const auto* setHaltedCommand = std::get_if<SetHalted>(&command)) {
            return setHalted(*setHaltedCommand);
        }
        throw std::logic_error("apply was given a command it does not handle");
    }

    // Place an order: check it, set money aside, match it, settle the trades.
    SubmitResult submit(const SubmitOrder& request) {
        // Who is asking?
        Account* account = findAccount(request.account);
        if (account == nullptr) {
            // There is nobody to tell, so no event is announced.
            SubmitResult result;
            result.reject = Reject{RejectReason::UNKNOWN_ACCOUNT};
            return result;
        }

        // Have they sent this before?
        std::optional<RememberedOrder> seen =
            account->findRemembered(request.clientOrderId);
        if (seen.has_value()) {
            if (!(seen->request == request)) {
                return refuseOrder(request, Reject{RejectReason::CLIENT_ID_REUSED});
            }
            SubmitResult original = seen->result;       // a retry: answer again
            original.duplicate = true;
            return original;
        }

        // Is the order allowed, and can the trader afford it?
        std::optional<Reject> problem = validate(*account, request);
        if (problem.has_value()) return refuseOrder(request, *problem);

        int64_t reserved = 0;
        problem = reserveFor(*account, request, reserved);
        if (problem.has_value()) return refuseOrder(request, *problem);

        // From here on the order is accepted, and nothing can fail except a bug.
        // Record it.
        const OrderId id = nextOrderId_;
        ++nextOrderId_;
        openOrders_.emplace(
            id, OpenOrder{id, request.account, request.symbol, request.side,
                          request.type, request.price, request.quantity,
                          request.quantity, reserved});
        account->addOpenOrder(id);
        emit(request.account, OrderAccepted{id, request});

        // Match it against the book.
        Market& market = markets_.at(request.symbol);
        const Order order(id, request.side, request.price, request.quantity,
                          request.type);
        const AddResult added = market.book.addOrder(order);
        if (!added.accepted()) {
            throw std::logic_error("the order book refused a validated order");
        }
        market.book.drainTrades(tradeBuffer_);

        // Settle each trade: move the cash and shares, and announce it.
        SubmitResult result;
        for (const Trade& trade : tradeBuffer_) {
            settle(trade, id, request.symbol);
            result.executions.push_back(Execution{trade.price, trade.quantity});
        }

        // A market order never rests. Whatever the book could not trade is
        // cancelled, and closing the order releases anything still set aside.
        if (request.type == OrderType::MARKET && added.remainingQty > 0) {
            emit(request.account,
                 OrderCancelled{id, request.symbol, added.remainingQty,
                                CancelReason::MARKET_REMAINDER});
            closeOrder(id);
        }

        // Reply, and remember the order so that a retry can be answered again.
        result.order = id;
        result.status = added.orderStatus;
        result.filled = added.filledQty;
        result.remaining = added.remainingQty;
        account->remember(request, result);
        return result;
    }

    // Cancel a resting order and release what was set aside for it.
    CancelResult cancel(const CancelOrder& request) {
        if (findAccount(request.account) == nullptr) {
            return cancelRefusal(RejectReason::UNKNOWN_ACCOUNT);
        }

        // An order that is missing and an order that belongs to someone else get
        // the same reason, so a trader cannot find out which order numbers are in
        // use.
        if (openOrders_.count(request.order) == 0) {
            return cancelRefusal(RejectReason::UNKNOWN_ORDER);
        }
        const OpenOrder& order = openOrders_.at(request.order);
        if (order.account != request.account) {
            return cancelRefusal(RejectReason::UNKNOWN_ORDER);
        }

        // Take it out of the book. Every open order is resting there, so this
        // cannot fail except through a bug.
        if (!markets_.at(order.symbol).book.cancelOrder(request.order)) {
            throw std::logic_error("an open order was not in the order book");
        }

        // Tell the trader, then release what was set aside and forget the order.
        // This is done in this order because closing the order erases it.
        const Quantity cancelled = order.remaining;
        emit(request.account, OrderCancelled{request.order, order.symbol, cancelled,
                                             CancelReason::REQUESTED});
        closeOrder(request.order);

        CancelResult result;
        result.cancelled = cancelled;
        return result;
    }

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
                                          size_t levels) const {
        if (markets_.count(symbol) == 0) return std::nullopt;
        return markets_.at(symbol).book.depth(levels);
    }

    // The latest public trades in a market, newest first.
    std::vector<TradePrint> recentTrades(const Symbol& symbol, size_t limit) const {
        std::vector<TradePrint> trades;
        if (markets_.count(symbol) == 0) return trades;

        const std::deque<TradePrint>& all = markets_.at(symbol).recentTrades;
        for (size_t i = all.size(); i > 0 && trades.size() < limit; --i) {
            trades.push_back(all[i - 1]);       // the newest is at the back
        }
        return trades;
    }

    // One account's balances, or nothing if there is no such account.
    std::optional<AccountSnapshot> account(AccountId id) const {
        const Account* found = findAccount(id);
        if (found == nullptr) return std::nullopt;
        return AccountSnapshot{found->id(), found->name(), found->cash(),
                               found->allShares()};
    }

    // One account's live orders, lowest order ID first.
    std::vector<OpenOrder> openOrders(AccountId id) const {
        std::vector<OpenOrder> orders;
        const Account* account = findAccount(id);
        if (account == nullptr) return orders;

        for (OrderId orderId : account->openOrderIds()) {
            orders.push_back(openOrders_.at(orderId));
        }
        return orders;
    }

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

        // Every open order belongs to an account that lists it, and what is set
        // aside for the orders adds up to what the account has reserved.
        std::map<AccountId, Ticks> cashReservedForOrders;
        std::map<std::pair<AccountId, Symbol>, Quantity> sharesReservedForOrders;
        for (const auto& [orderId, order] : openOrders_) {
            const std::string which = "order " + std::to_string(orderId);

            const Account* owner = findAccount(order.account);
            if (owner == nullptr) {
                return which + " belongs to an account that does not exist";
            }
            if (owner->openOrderIds().count(orderId) == 0) {
                return which + " is not in its account's list of open orders";
            }
            if (order.type == OrderType::MARKET) {
                return which + " is a market order, which never rests";
            }
            if (order.remaining < 1 || order.remaining > order.original) {
                return which + " has " + std::to_string(order.remaining) +
                       " left, which is not between 1 and its original quantity";
            }
            if (order.type == OrderType::LIMIT) {
                const int64_t expected = (order.side == OrderSide::BUY)
                                             ? order.limitPrice * order.remaining
                                             : order.remaining;
                if (order.reserved != expected) {
                    return which + " has " + std::to_string(order.reserved) +
                           " set aside but should have " + std::to_string(expected);
                }
            }
            if (order.side == OrderSide::BUY) {
                cashReservedForOrders[order.account] += order.reserved;
            } else {
                const auto key = std::make_pair(order.account, order.symbol);
                sharesReservedForOrders[key] += order.reserved;
            }
        }

        // Every open order is resting in its market's book, and the book holds
        // nothing else.
        std::map<Symbol, size_t> openOrdersInMarket;
        for (const auto& [orderId, order] : openOrders_) {
            if (markets_.count(order.symbol) == 0) {
                return "order " + std::to_string(orderId) +
                       " is in a market that does not exist";
            }
            if (!markets_.at(order.symbol).book.hasOrder(orderId)) {
                return "order " + std::to_string(orderId) +
                       " is open but not in the order book";
            }
            ++openOrdersInMarket[order.symbol];
        }
        for (const auto& [symbol, market] : markets_) {
            if (market.book.restingOrderCount() != openOrdersInMarket[symbol]) {
                return "the " + symbol + " order book holds " +
                       std::to_string(market.book.restingOrderCount()) +
                       " orders but " + std::to_string(openOrdersInMarket[symbol]) +
                       " are open";
            }
        }
        // Nothing in a book can trade: the best buy is below the best sell.
        for (const auto& [symbol, market] : markets_) {
            const OrderBook::Depth top = market.book.depth(1);
            if (!top.bids.empty() && !top.asks.empty() &&
                top.bids.front().price >= top.asks.front().price) {
                return "the " + symbol + " book is crossed: the best buy is " +
                       std::to_string(top.bids.front().price) +
                       " and the best sell is " +
                       std::to_string(top.asks.front().price);
            }
        }

        for (const auto& [id, account] : accounts_) {
            const std::string who = "account " + std::to_string(id);

            for (OrderId orderId : account.openOrderIds()) {
                if (openOrders_.count(orderId) == 0) {
                    return who + " lists order " + std::to_string(orderId) +
                           ", which does not exist";
                }
            }
            if (account.cash().reserved() != cashReservedForOrders[id]) {
                return who + " has " + std::to_string(account.cash().reserved()) +
                       " cash reserved but its orders account for " +
                       std::to_string(cashReservedForOrders[id]);
            }
            for (const auto& [symbol, balance] : account.allShares()) {
                const Quantity forOrders = sharesReservedForOrders[{id, symbol}];
                if (balance.reserved() != forOrders) {
                    return who + " has " + std::to_string(balance.reserved()) +
                           " " + symbol + " shares reserved but its orders " +
                           "account for " + std::to_string(forOrders);
                }
            }
        }
        return std::nullopt;
    }

private:
    // -----------------------------------------------------------------------------
    // Private: the steps of placing an order, in the order they happen

    // Is the order allowed? Returns the reason if not.
    std::optional<Reject> validate(const Account& account,
                                   const SubmitOrder& request) const {
        if (halted_) return Reject{RejectReason::HALTED};

        if (!isValidClientId(request.clientOrderId)) {
            return Reject{RejectReason::INVALID_CLIENT_ID};
        }

        if (!isValidSymbol(request.symbol)) {
            return Reject{RejectReason::INVALID_SYMBOL};
        }
        if (markets_.count(request.symbol) == 0) {
            return Reject{RejectReason::UNKNOWN_SYMBOL};
        }

        if (request.quantity < 1 || request.quantity > kMaxQuantity) {
            return Reject{RejectReason::INVALID_QUANTITY};
        }

        if (request.type == OrderType::LIMIT) {
            if (request.price < 1 || request.price > kMaxPrice) {
                return Reject{RejectReason::INVALID_PRICE};
            }
        } else if (request.price != 0) {
            return Reject{RejectReason::INVALID_PRICE};   // a market has no price
        }

        if (account.openOrderCount() >= kMaxOpenOrders) {
            return Reject{RejectReason::TOO_MANY_OPEN_ORDERS};
        }
        return std::nullopt;
    }

    // Set aside the cash (a buy) or shares (a sell) the order needs. Returns the
    // reason if there is not enough, and sets `reserved` to the amount set aside.
    std::optional<Reject> reserveFor(Account& account, const SubmitOrder& request,
                                     int64_t& reserved) {
        const OrderBook& book = markets_.at(request.symbol).book;
        const bool isMarket = (request.type == OrderType::MARKET);

        if (request.side == OrderSide::BUY) {
            // A limit buy can cost at most its price for every share. A market
            // buy has no price, so it sets aside exactly what the shares on offer
            // would cost.
            int64_t needed = request.price * request.quantity;
            if (isMarket) {
                const OrderBook::BuyQuote quote = book.costToBuy(request.quantity);
                if (quote.available == 0) return Reject{RejectReason::NO_LIQUIDITY};
                needed = quote.cost;
            }
            if (!account.cash().reserve(needed)) {
                return Reject{RejectReason::INSUFFICIENT_CASH, needed,
                              account.cash().available()};
            }
            reserved = needed;
        } else {
            // There must be someone to sell to. This is checked before the trader's
            // own shares.
            if (isMarket && book.depth(1).bids.empty()) {
                return Reject{RejectReason::NO_LIQUIDITY};
            }

            // Look before asking for the balance: asking creates an empty one, and
            // a refused order must leave the account exactly as it was.
            const std::map<Symbol, Balance>& held = account.allShares();
            int64_t available = 0;
            if (held.count(request.symbol) > 0) {
                available = held.at(request.symbol).available();
            }
            if (available < request.quantity) {
                return Reject{RejectReason::INSUFFICIENT_SHARES, request.quantity,
                              available};
            }
            account.shares(request.symbol).reserve(request.quantity);
            reserved = request.quantity;
        }
        return std::nullopt;
    }

    // Move cash and shares between the two traders of one trade, and announce it.
    // `taker` is the order that arrived and caused the trade.
    void settle(const Trade& trade, OrderId taker, const Symbol& symbol) {
        OpenOrder& buy = openOrders_.at(trade.buyOrderID);
        OpenOrder& sell = openOrders_.at(trade.sellOrderID);
        Account& buyer = accounts_.at(buy.account);
        Account& seller = accounts_.at(sell.account);
        const Ticks price = trade.price;
        const Quantity quantity = trade.quantity;

        // The cash moves from the buyer to the seller. A limit buy reserved its own
        // limit price for every share, so the buyer gets back the difference if the
        // trade was at a better price.
        buyer.cash().spendReserved(price * quantity);
        if (buy.type == OrderType::LIMIT) {
            buyer.cash().release((buy.limitPrice - price) * quantity);
        }
        seller.cash().credit(price * quantity);

        // The shares move from the seller to the buyer.
        seller.shares(symbol).spendReserved(quantity);
        buyer.shares(symbol).credit(quantity);

        applyFill(buy, price, quantity);
        applyFill(sell, price, quantity);

        // Announce it: the maker (the order that was waiting), the taker (the order
        // that arrived), and then everyone.
        const bool takerIsBuyer = (trade.buyOrderID == taker);
        const OpenOrder& maker = takerIsBuyer ? sell : buy;
        const OpenOrder& arrived = takerIsBuyer ? buy : sell;
        emit(maker.account,
             OrderFilled{maker.id, symbol, maker.side, price, quantity,
                         maker.remaining, Liquidity::MAKER});
        emit(arrived.account, OrderFilled{arrived.id, symbol, arrived.side, price,
                                          quantity, arrived.remaining,
                                          Liquidity::TAKER});
        const TradePrint print{symbol, price, quantity, arrived.side};
        emit(std::nullopt, print);

        // Update the market.
        Market& market = markets_.at(symbol);
        market.lastPrice = price;
        market.volume += quantity;
        market.recentTrades.push_back(print);
        if (market.recentTrades.size() > kMaxRecentTrades) {
            market.recentTrades.pop_front();
        }

        // Close any order with nothing left. This is done last, because closing an
        // order removes it, and `buy` and `sell` refer to the orders themselves.
        const bool buyDone = (buy.remaining == 0);
        const bool sellDone = (sell.remaining == 0);
        if (buyDone) closeOrder(trade.buyOrderID);
        if (sellDone) closeOrder(trade.sellOrderID);
    }

    // Reduce an order's remaining and reserved amounts after a trade.
    void applyFill(OpenOrder& order, Ticks price, Quantity quantity) {
        order.remaining -= quantity;

        // How much of the reservation this fill used up.
        if (order.side == OrderSide::SELL) {
            order.reserved -= quantity;                   // shares
        } else if (order.type == OrderType::LIMIT) {
            // A limit buy reserved its limit price for every share: the price paid
            // plus the difference handed back.
            order.reserved -= order.limitPrice * quantity;
        } else {
            // A market buy reserved exactly what it cost.
            order.reserved -= price * quantity;
        }
    }

    // Release whatever is still set aside for an order and forget the order.
    void closeOrder(OrderId id) {
        const OpenOrder& order = openOrders_.at(id);
        Account& owner = accounts_.at(order.account);

        if (order.side == OrderSide::BUY) {
            owner.cash().release(order.reserved);
        } else {
            owner.shares(order.symbol).release(order.reserved);
        }
        owner.removeOpenOrder(id);
        openOrders_.erase(id);
    }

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

    // A reply for an order that was refused. The trader is told with a private
    // OrderRejected, and nothing else changes.
    SubmitResult refuseOrder(const SubmitOrder& request, Reject reject) {
        emit(request.account, OrderRejected{request, reject});

        SubmitResult result;
        result.reject = reject;
        return result;
    }

    // A reply for a cancel that was refused. A cancel has no order request to put
    // in an OrderRejected, so nothing is announced.
    static CancelResult cancelRefusal(RejectReason reason) {
        CancelResult result;
        result.reject = Reject{reason};
        return result;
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

    // A client order ID is 1 to kMaxClientIdLength printable characters, with no
    // spaces. The printable characters run from '!' to '~' in the ASCII table.
    static bool isValidClientId(const std::string& id) {
        if (id.empty() || id.size() > kMaxClientIdLength) return false;
        for (char c : id) {
            if (c < '!' || c > '~') return false;
        }
        return true;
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
