# Mini Exchange: Design Spec

Status: **draft for review**. Section 14 lists the decisions still open.

**Contents**

1. [Goal](#1-goal)
2. [How the system works](#2-how-the-system-works)
3. [Class overview](#3-class-overview)
4. [Shared types](#4-shared-types)
5. [Order book](#5-order-book)
6. [Exchange core](#6-exchange-core)
7. [How an order is processed](#7-how-an-order-is-processed)
8. [Data structures and complexity](#8-data-structures-and-complexity)
9. [Invariants](#9-invariants)
10. [Daemon](#10-daemon)
11. [MCP service (later)](#11-mcp-service-later)
12. [Testing](#12-testing)
13. [Milestones and AI-assisted workflow](#13-milestones-and-ai-assisted-workflow)
14. [Open decisions](#14-open-decisions)

**How to read this**

- **To understand the system,** read sections 1 and 2. They contain no code.
- **To review the design,** add sections 3, 6, 7 and 9. Everything else depends on them.
- **To build a part of it,** use the section for that part as a reference.

Each technical section starts with a short explanation in plain terms.

---

## 1. Goal

Turn the existing `OrderBook` into a small simulated exchange where scripted bots and people trade against each other through a simple HTTP API. AI agents, connecting through MCP (Model Context Protocol), are planned for a later version (section 11). Nothing in the design stops them, because an agent would use the same HTTP API as everyone else.

It is finished when:

1. Two people, or two scripts, with separate accounts can trade with each other and with bots on one running exchange.
2. No sequence of requests can create or destroy cash or shares, or make a balance negative.
3. Replaying a recorded session reproduces exactly the same events.

**Not in scope:** real money or market data, short selling, margin, fees, order types beyond limit and market, changing a resting order (cancel and resubmit instead), running more than one exchange instance (the market lives in one process), a hosted public instance (anyone who wants one runs their own, see 10.5), AI agents and MCP (later, section 11), Windows support for the daemon.

### Terms

**Trading**

| Term | Meaning |
|---|---|
| Bid / ask | An offer to buy / an offer to sell |
| Limit order | "Buy or sell at this price or better." Waits in the book if it cannot trade yet. |
| Market order | "Buy or sell now at the best prices on offer." Never waits. |
| Resting order | An order waiting in the book |
| Fill | A trade that completes some or all of an order |
| Maker / taker | In a trade, the maker's order was already waiting and the taker's order just arrived |
| Tick | Smallest price step. 100 ticks = 1.00. |
| Reservation | Cash or shares set aside for an open order, so they cannot be spent twice |
| Settlement | Moving the cash and shares after a trade |

**Software**

| Term | Meaning |
|---|---|
| Daemon | A program that keeps running in the background, waiting for requests |
| MCP | Model Context Protocol, a standard way to give an AI agent tools it can call. Not in the first version. |
| HTTP | The protocol of the web: a client sends a request to a URL and gets one reply |
| API key | A secret string that proves which account a client is. Sent as a bearer token. |
| Command | A request that can change something (submit, cancel, deposit) |
| Query | A request that only reads something |
| Event | A record of something that happened (accepted, filled, cancelled) |
| Replay | Running a saved list of commands again to rebuild the same state |
| Invariant | A statement that must always be true, such as "no balance is negative" |

---

## 2. How the system works

### 2.1 The short version

One program, the **daemon**, runs the market. Traders connect to it and send orders. A trader can be a person or a simple bot (and later an AI agent), and all of them follow the same rules.

For every order, the daemon answers four questions:

1. **Who is this?** The API key sent with the request decides which account the order belongs to.
2. **Can they afford it?** If so, the cash or shares are set aside.
3. **Does it match anyone?** The order book looks for traders on the other side.
4. **Who gets what?** Cash and shares change hands, and both traders are told.

### 2.2 The parts

```
person (curl, REST app) ──┐
script ───────────────────┤ HTTP + JSON, API key on every request
                          ▼
          ┌──────────────── exchange daemon (C++) ────────────────┐
          │ HttpServer ──> BlockingQueue ──> Engine ──> Exchange  │
          │ worker pool    commands and      one thread   │       │
          │                queries                ▲       ▼       │
          │                   BotRunner ──────────┘   OrderBook   │
          │                                  │        per symbol  │
          │                                  ▼                    │
          │                        CommandLog, EventStore         │
          └───────────────────────────────────────────────────────┘
```

| Part | Think of it as | What it does |
|---|---|---|
| `HttpServer` | The front desk | Receives HTTP requests, checks who is calling, limits how fast each account can send |
| `BlockingQueue` | A single line of customers | Puts everyone's requests in one order |
| `Engine` | The one clerk serving that line | Takes the next request, finishes it, then takes another |
| `Exchange` | The rulebook and the accounts | Checks orders, sets money aside, settles trades |
| `OrderBook` | The matchmaker | Pairs buyers with sellers. Knows nothing about money or names. |
| `CommandLog` | The diary | Records every command, so the market can be rebuilt |
| `EventStore` | A mailbox for each trader | Keeps recent news about their orders until they collect it |
| `BotRunner` | Automatic traders | Keeps the market active |

The daemon is written in C++ and runs on one laptop. Anyone else who wants a market runs their own copy (section 10.5). People use `curl` or any REST app, and scripts can use any language. An MCP service for AI agents is planned for later (section 11).

### 2.3 Following one order

Bob is already offering to sell 4 ACME shares at 100.50. Alice is a trader with 2,000.00 in cash.

1. **Alice decides.** She wants to buy 10 ACME at no more than 101.00.
2. **Her client sends it.** Prices are whole ticks, so 101.00 is 10100. She sends `POST /orders` with her API key.
3. **The HTTP server checks.** The API key belongs to Alice and she is not sending too fast, so the request joins the queue.
4. **The engine takes it.** When the request reaches the front, the engine writes it to the log and passes it to the exchange.
5. **The exchange checks and reserves.** Ten shares at 101.00 could cost up to 1,010.00. Alice has enough, so that amount is set aside.
6. **The book matches.** Bob's price of 100.50 is within Alice's limit, so 4 shares trade at Bob's price. Nobody else is selling, so Alice's other 6 wait in the book.
7. **The exchange settles.** Alice gets 4 shares and Bob gets 402.00. Alice's order for 6 more keeps 606.00 set aside. She paid less than her limit, so the 2.00 she saved is available again.
8. **Everyone is told what they may know.** Alice gets her reply: 4 bought, 6 waiting. Bob's mailbox gets "sold 4 at 100.50". The public sees "4 ACME traded at 100.50", with no names.

Section 7 describes the same steps precisely, with every balance.

### 2.4 How a client takes part

A client does not have to watch the market continuously. A person at a prompt, a slow script or, later, an AI agent all work in turns, and a typical turn is:

1. `GET /events`: what happened to my orders since last time?
2. `GET /markets/{symbol}/depth` and `GET /account`: what are the prices, and what do I have?
3. Decide what to do.
4. `POST /orders` or `DELETE /orders/{id}`, or do nothing.

Two things follow from this:

- **Bots are kept slow,** about one action per second. Otherwise every price a person (or later an agent) read would be out of date before they could act.
- **Retrying is safe.** If a reply gets lost, the client cannot tell whether its order went through. Each order carries an ID chosen by the client, so sending it again returns the original answer and does not buy twice.

### 2.5 What happens after a crash

Every command is saved to the log before it is carried out. When the daemon restarts, it runs the whole log again from the beginning. The same commands in the same order always give the same result, so every order and balance comes back as it was.

This is also useful for debugging: any strange behaviour can be reproduced exactly from its log.

### 2.6 What keeps it correct

- **One at a time.** Only the engine's thread touches the market, so two orders can never interfere with each other.
- **Reserve first.** Money is set aside before an order reaches the book, so every trade can be paid for.
- **Whole numbers only.** Cash is counted in ticks, so there are no rounding errors.
- **Constant checking.** Tests send huge numbers of random orders and check after each one that no cash or shares have appeared or vanished.

### 2.7 Why it is built this way

**Why HTTP.** Every language and tool can speak it. One request gets one reply, which fits a client that works in turns. Retries are safe because of client order IDs. It works the same on a laptop and on a hosted server. The cost is a few headers per request, which is nothing next to a person or an agent that takes seconds to decide.

**Why MCP is left for later.** It adds a second program, written in Python because MCP has no official C++ SDK, and another set of things to build and test. It is not needed to trade, and it would add nothing the HTTP API cannot already do. Because an MCP service would only call that public API, adding it later changes nothing in the daemon.

**Why one engine thread.** All commands and queries pass through one queue to one thread. `Exchange` and `OrderBook` therefore need no locks, and the outcome depends only on command order.

---

## 3. Class overview

> **In plain terms:** this is the map of the code. `Exchange` is the centre. The classes inside it help it carry out commands. The other classes exist to bring it those commands.

Indentation shows ownership.

```
Exchange                        the whole market; the only class that moves money
├── Market (one per symbol)
│   ├── OrderBook               existing class; matches orders
│   └── recent TradePrints
├── Account (one per trader)
│   ├── Balance                 cash
│   ├── Balance (one per symbol) shares
│   ├── open order IDs
│   └── recent client order IDs
└── OpenOrder (one per live order)   who owns it and what it has reserved

Engine                          runs on its own thread
├── Exchange
├── CommandLog                  every command, written before it is applied
└── EventStore                  recent private events per account

HttpServer
├── token table                 token -> account
└── RateLimiters                one RateLimiter per account

BotRunner
└── Strategy (MarketMaker, RandomTrader)
```

| Class | Responsible for | Must not |
|---|---|---|
| `OrderBook` | Price-time priority matching | Know who owns an order |
| `Balance` | Available and reserved amounts of one asset | Go negative |
| `Account` | One trader's balances and order IDs | Decide whether an order is valid |
| `Exchange` | Validation, reservations, settlement, events | Do I/O, read a clock, use threads or floating point |
| `Engine` | Running commands one at a time, in order | Contain trading rules |
| `CommandLog` | Saving and reloading commands | Interpret them |
| `EventStore` | Letting a trader catch up on their events | Show one trader's events to another |
| `HttpServer` | Routes, token checks, per-account rate limits, waiting for the engine's answer | Touch `Exchange` directly |
| `Strategy` | Deciding what a bot does next | Have access other traders lack |

---

## 4. Shared types

> **In plain terms:** these are names for the basic values used everywhere. `Ticks price` says more than `int64_t price`. The limits stop anyone sending numbers large enough to break the arithmetic.

File: `include/types.h`

```cpp
#include <cstdint>
#include <string>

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
```

**Why these limits.** The largest order is worth `10^7 * 10^5 = 10^12` ticks, far inside `int64_t` (about `9.2 * 10^18`). Capping the total supply means no balance can overflow either, because trading never increases the total. The existing `Analytics::totalValueTicks` is a running sum, so it could overflow, but only after about 9 million trades of the maximum size.

**Why ticks and not `double`.** Money must add up exactly. This matches the existing book.

---

## 5. Order book

> **In plain terms:** this is your existing code. It already matches orders correctly, so matching stays as it is. It needs three new abilities: showing its contents, pricing a market buy in advance, and handing over its trades.

File: `include/orderbook.h` (existing). Matching does not change. These members are added:

```cpp
// Added to class OrderBook
struct DepthLevel { Ticks price; Quantity quantity; int orderCount; };
struct Depth      { std::vector<DepthLevel> bids, asks; };   // best price first
struct BuyQuote   { Quantity available; Ticks cost; };

OrderBook() = default;
OrderBook(const OrderBook&) = delete;
OrderBook& operator=(const OrderBook&) = delete;

Depth    depth(size_t levels) const;           // best `levels` prices on each side
BuyQuote costToBuy(Quantity wanted) const;     // walks the asks without changing them
void     drainTrades(std::vector<Trade>& out); // hands over trades since the last call
```

| Addition | Why |
|---|---|
| `depth` | The book can currently only print itself. Returns ticks, unlike `getBestBid`, which returns `double`. |
| `costToBuy` | A market buy has no price, so its cost must be known before matching |
| `drainTrades` | `trades` currently grows forever. This clears `out` and swaps the two vectors, so memory is reused. The CLI never calls it and behaves as before. |
| Copying disabled | `orderIndex` holds iterators into the book's own lists. A copied book's iterators would point into the *original*, so a cancel on the copy would corrupt memory. |

Existing data structures, unchanged:

| Data | Structure | Why |
|---|---|---|
| Bids, asks | `std::map<price, Level>` (bids sorted high to low) | Best price is always `begin()` |
| Orders at one price | `std::list<Order>` | First in, first out, and removing from the middle keeps other iterators valid |
| Order lookup | `std::unordered_map<id, Locator>` | Finds an order to cancel without scanning |

---

## 6. Exchange core

> **In plain terms:** this is the heart of the project. A trader sends a **command**, the `Exchange` changes some **balances** and **orders**, and it reports what happened as a **result** (the direct reply) and **events** (news for everyone affected). The subsections below cover each of those in turn, ending with the `Exchange` class that ties them together.

Files: `include/account.h`, `include/commands.h`, `include/events.h`, `include/exchange.h`, `src/exchange.cpp`

### 6.1 `Balance`

> **In plain terms:** a wallet with two pockets. Money in the *available* pocket can be used. Money in the *reserved* pocket is promised to an open order.

The amount of one asset, split into what can be used and what is set aside.

```cpp
class Balance {
public:
    int64_t available() const { return available_; }
    int64_t reserved()  const { return reserved_; }
    int64_t total()     const { return available_ + reserved_; }

    void credit(int64_t amount);         // available += amount
    bool reserve(int64_t amount);        // available -> reserved; false if not enough
    void release(int64_t amount);        // reserved -> available
    void spendReserved(int64_t amount);  // reserved -= amount; it now belongs to someone else

private:
    int64_t available_ = 0;
    int64_t reserved_  = 0;
};
```

Money can only move through these four methods, so there are only four places to check for mistakes. `reserve` can fail in normal use and returns `false`. Releasing or spending more than is reserved is a bug in the exchange, so those throw `std::logic_error`.

### 6.2 `Command`

> **In plain terms:** the full list of things anyone can ask the exchange to do. Each is a small struct holding the details of the request.

```cpp
#include <variant>

struct SubmitOrder {
    AccountId   account;
    std::string clientOrderId;   // chosen by the trader; makes retries safe
    Symbol      symbol;
    OrderSide   side;
    OrderType   type;
    Ticks       price;           // 0 for market orders
    Quantity    quantity;
    bool operator==(const SubmitOrder&) const = default;
};
struct CancelOrder   { AccountId account; OrderId order; };

// Admin only
struct AddSymbol     { Symbol symbol; };
struct OpenAccount   { std::string name; };
struct DepositCash   { AccountId account; Ticks amount; };
struct DepositShares { AccountId account; Symbol symbol; Quantity amount; };
struct SetHalted     { bool halted; };

using Command = std::variant<SubmitOrder, CancelOrder, AddSymbol, OpenAccount,
                             DepositCash, DepositShares, SetHalted>;
```

**Why a `std::variant`.** The set of commands is fixed and small. A variant can be logged and replayed as a plain value, and with `std::visit` the compiler reports any command that is not handled. A class hierarchy would need heap allocation and virtual methods for no gain.

### 6.3 Results

> **In plain terms:** the direct reply to whoever sent the command. It says either what happened or why it was refused.

```cpp
#include <optional>
#include <vector>

enum class RejectReason {
    UNKNOWN_ACCOUNT, UNKNOWN_SYMBOL, UNKNOWN_ORDER,
    INVALID_SYMBOL, INVALID_PRICE, INVALID_QUANTITY, INVALID_AMOUNT, INVALID_CLIENT_ID,
    INSUFFICIENT_CASH, INSUFFICIENT_SHARES, NO_LIQUIDITY,
    CLIENT_ID_REUSED, TOO_MANY_OPEN_ORDERS, SYMBOL_EXISTS, HALTED
};

struct Reject {
    RejectReason reason;
    int64_t required  = 0;   // set for INSUFFICIENT_*, so the error can say by how much
    int64_t available = 0;
};

struct Execution { Ticks price; Quantity quantity; };

struct SubmitResult {
    std::optional<Reject>  reject;
    OrderId                order = 0;
    OrderStatus            status = OrderStatus::PENDING;
    Quantity               filled = 0;
    Quantity               remaining = 0;       // resting (limit) or cancelled (market)
    std::vector<Execution> executions;
    bool                   duplicate = false;   // a retry; this is the original result
};
struct CancelResult { std::optional<Reject> reject; Quantity cancelled = 0; };
struct AdminResult  { std::optional<Reject> reject; AccountId account = 0; };

using CommandResult = std::variant<SubmitResult, CancelResult, AdminResult>;
```

Rejections are normal outcomes, so they are return values. Exceptions are only for bugs. `OrderStatus` is the existing enum.

### 6.4 `Event`

> **In plain terms:** a numbered news feed. Some items are private to one trader and others are public.

```cpp
enum class Liquidity    { MAKER, TAKER };
enum class CancelReason { REQUESTED, MARKET_REMAINDER };

struct OrderAccepted  { OrderId order; SubmitOrder request; };
struct OrderRejected  { SubmitOrder request; Reject reject; };
struct OrderFilled    { OrderId order; Symbol symbol; OrderSide side; Ticks price;
                        Quantity quantity; Quantity remaining; Liquidity liquidity; };
struct OrderCancelled { OrderId order; Symbol symbol; Quantity quantity; CancelReason reason; };
struct Deposited      { std::optional<Symbol> symbol; int64_t amount; };   // no symbol means cash
struct TradePrint     { Symbol symbol; Ticks price; Quantity quantity; OrderSide aggressor; };
struct SymbolAdded    { Symbol symbol; };
struct HaltChanged    { bool halted; };

struct Event {
    SeqNo seq;                          // 1, 2, 3, ... with no gaps
    std::optional<AccountId> audience;  // empty means public
    std::variant<OrderAccepted, OrderRejected, OrderFilled, OrderCancelled,
                 Deposited, TradePrint, SymbolAdded, HaltChanged> body;
};
```

| Event | Seen by |
|---|---|
| `OrderAccepted`, `OrderRejected`, `OrderCancelled`, `Deposited` | the account concerned |
| `OrderFilled` | one event for each side, each seen only by its own account |
| `TradePrint`, `SymbolAdded`, `HaltChanged` | everyone. Never contain account or order IDs. |

Events contain no wall-clock time or latency, because those differ between runs and would break replay. The daemon adds a time separately.

### 6.5 `OpenOrder` and `Account`

> **In plain terms:** an `Account` is everything the exchange knows about one trader. An `OpenOrder` is a label on each live order saying whose it is and how much is set aside for it.

```cpp
#include <deque>
#include <set>
#include <unordered_map>

struct OpenOrder {
    OrderId   id;
    AccountId account;
    Symbol    symbol;
    OrderSide side;
    OrderType type;
    Ticks     limitPrice;   // 0 for market orders
    Quantity  original;
    Quantity  remaining;
    int64_t   reserved;     // cash for a buy, shares for a sell
};

struct Account {
    AccountId   id;
    std::string name;
    Balance     cash;
    std::unordered_map<Symbol, Balance> shares;
    std::set<OrderId> openOrders;   // sorted, so listings are oldest first

    // Accepted orders by client order ID, for recognising retries. Limited to the latest 1,000.
    struct Remembered { SubmitOrder request; SubmitResult result; };
    std::unordered_map<std::string, Remembered> recentClientIds;
    std::deque<std::string> clientIdAge;   // oldest first, for eviction
};
```

`Order` and `OpenOrder` overlap on purpose. `Order` is what the book needs to match; `OpenOrder` is what the exchange needs to settle. Keeping them separate keeps ownership and money out of the book. Invariant 4 checks they agree.

### 6.6 `Exchange`

> **In plain terms:** the class that uses all of the above. Its public methods are either commands, which change things, or queries, which only look. The private methods are the steps of processing an order, described in section 7.

```cpp
#include <functional>
#include <map>

struct Market {
    OrderBook            book;
    std::optional<Ticks> lastPrice;
    Quantity             volume = 0;
    std::deque<TradePrint> recentTrades;   // latest 1,000
};

struct MarketSummary {
    Symbol symbol;
    std::optional<Ticks> lastPrice, bestBid, bestAsk;
    Quantity volume;
};
struct AccountSnapshot {
    AccountId id;
    std::string name;
    Balance cash;
    std::map<Symbol, Balance> shares;
};

class Exchange {
public:
    using EventHandler = std::function<void(const Event&)>;
    explicit Exchange(EventHandler onEvent);

    // Commands. apply() calls the matching method below; the log and replay use it.
    CommandResult apply(const Command& command);
    SubmitResult  submit(const SubmitOrder& request);
    CancelResult  cancel(const CancelOrder& request);
    AdminResult   addSymbol(const AddSymbol& request);
    AdminResult   openAccount(const OpenAccount& request);
    AdminResult   depositCash(const DepositCash& request);
    AdminResult   depositShares(const DepositShares& request);
    AdminResult   setHalted(const SetHalted& request);

    // Queries. Results are copies, so they stay valid after later commands.
    std::vector<MarketSummary>       markets() const;
    std::optional<OrderBook::Depth>  depth(const Symbol& symbol, size_t levels) const;
    std::vector<TradePrint>          recentTrades(const Symbol& symbol, size_t limit) const;
    std::optional<AccountSnapshot>   account(AccountId id) const;
    std::vector<OpenOrder>           openOrders(AccountId id) const;
    bool                             halted() const { return halted_; }

    // For tests: describes the first broken invariant, or returns nothing.
    std::optional<std::string> findBrokenInvariant() const;

private:
    std::optional<Reject> validate(const Account& account, const SubmitOrder& request) const;
    std::optional<Reject> reserveFor(Account& account, const SubmitOrder& request, int64_t& reserved);
    void settle(const Trade& trade, OrderId taker, const Symbol& symbol);
    void applyFill(OpenOrder& order, Ticks price, Quantity quantity);
    void closeOrder(OrderId id);        // releases what is left and forgets the order
    void remember(Account& account, const SubmitOrder& request, const SubmitResult& result);
    void emit(std::optional<AccountId> audience, decltype(Event::body) body);

    std::map<Symbol, Market>               markets_;
    std::unordered_map<AccountId, Account> accounts_;
    std::unordered_map<OrderId, OpenOrder> openOrders_;

    Ticks                                  totalCash_ = 0;     // sum of all deposits
    std::map<Symbol, Quantity>             totalShares_;

    std::vector<Trade> tradeBuffer_;    // reused for every order
    EventHandler       onEvent_;
    OrderId            nextOrderId_   = 1;
    AccountId          nextAccountId_ = 1;
    SeqNo              nextSeq_       = 1;
    bool               halted_        = false;
};
```

The event handler must not call back into `Exchange`, because it runs in the middle of a command.

---

## 7. How an order is processed

> **In plain terms:** check, reserve, match, settle. Anything that could go wrong is checked before anything is changed, so an order is either refused with no effect or handled completely.

### 7.1 `submit`

1. **Find the account.** If there is none: `UNKNOWN_ACCOUNT`.
2. **Check for a retry.** If the client order ID was used before:
   - with the same request, return the original result with `duplicate = true` and do nothing else;
   - with a different request, reject with `CLIENT_ID_REUSED`.
3. **Validate.** Halted, client order ID (1-64 printable characters, no spaces), symbol, quantity, price (limit orders), number of open orders.
4. **Reserve** (table below). If the balance is too small, reject.
5. **Record.** Assign the order ID, store an `OpenOrder`, emit `OrderAccepted`.
6. **Match.** Call `book.addOrder`, then `book.drainTrades`.
7. **Settle** each trade in order.
8. **Finish.** A limit remainder keeps resting with its reservation. A market remainder emits `OrderCancelled` and its reservation is released.
9. **Remember** the client order ID and return the result.

Every check comes before step 5, so a rejected order changes no balance or book. From step 5 onwards nothing can fail except through a bug.

Rejected orders are not remembered, so a trader can fix the problem and reuse the ID.

| Order | Reserved in step 4 |
|---|---|
| Limit buy | `price * quantity` cash |
| Market buy | the exact cost from `costToBuy(quantity)`. `NO_LIQUIDITY` if there are no asks. |
| Limit sell | `quantity` shares |
| Market sell | `quantity` shares. `NO_LIQUIDITY` if there are no bids. |

The market buy cost cannot change between steps 4 and 6, because only one thread changes the book.

### 7.2 `settle`

For a trade of `q` shares at price `p`:

| | Buyer | Seller |
|---|---|---|
| Cash | `spendReserved(p * q)`. For a limit buy, also `release((limit - p) * q)`. | `credit(p * q)` |
| Shares | `credit(q)` | `spendReserved(q)` |

Then reduce `remaining` and `reserved` on both `OpenOrder`s; emit `OrderFilled` to the maker, `OrderFilled` to the taker, and a public `TradePrint`; and close any order with nothing remaining.

### 7.3 `cancel`

1. Find the `OpenOrder`. If it does not exist **or belongs to someone else**, reject with `UNKNOWN_ORDER`. Using one reason for both avoids revealing other traders' order IDs.
2. Remove it from the book, release its reservation, emit `OrderCancelled`.

Cancelling works while the exchange is halted, so traders can always reduce their risk.

### 7.4 Worked example

Alice has 2,000.00 cash. Bob has 10 ACME shares.

| Step | Alice available | Alice reserved | Alice shares | Bob cash | Bob shares (available + reserved) |
|---|---|---|---|---|---|
| Start | 2,000.00 | 0.00 | 0 | 0.00 | 10 + 0 |
| Bob: limit sell 4 @ 100.50 | 2,000.00 | 0.00 | 0 | 0.00 | 6 + 4 |
| Alice: limit buy 10 @ 101.00, reserved | 990.00 | 1,010.00 | 0 | 0.00 | 6 + 4 |
| Trade: 4 @ 100.50 | 992.00 | 606.00 | 4 | 402.00 | 6 + 0 |
| Alice cancels the remaining 6 | 1,598.00 | 0.00 | 4 | 402.00 | 6 + 0 |

In the trade, 404.00 of Alice's reservation is used: 402.00 goes to Bob and 2.00 returns to her, because she traded at a better price than her limit. Total cash is 2,000.00 and total shares are 10 at every step.

### 7.5 Self-trades

An account may trade with itself in v1. Balances stay correct, but the trade adds to public volume. Blocking it means changing the matching loop, so it is deferred.

---

## 8. Data structures and complexity

> **In plain terms:** how the data is stored and how fast each operation is. In general, a hash map is used to *find* something quickly and a sorted map when *order* matters.

| Data | Structure | Why this one |
|---|---|---|
| Markets | `std::map<Symbol, Market>` | Few symbols, listed in the same order every time. Entries never move, which `OrderBook` needs because it cannot be copied. |
| Accounts | `std::unordered_map<AccountId, Account>` | Found by ID on every order |
| Open orders | `std::unordered_map<OrderId, OpenOrder>` | Found by ID for both sides of every trade |
| An account's order IDs | `std::set<OrderId>` | Sorted listing and cheap removal; at most 200 entries |
| Client order IDs | `unordered_map` + `deque` | Fast lookup, with the oldest removed first |
| Recent trades and events | `std::deque` | Add at the back and drop from the front in O(1) |
| Commands and events | `std::variant` | Fixed set of types, stored by value |
| Commands waiting | `BlockingQueue` (`deque` + mutex) | Simple and fast enough here. People take seconds to act. |

`P` = price levels, `T` = trades caused, `L` = levels viewed, `K` = orders in those levels. Hash lookups are average case.

| Operation | Cost |
|---|---|
| Submit an order that rests | O(log P) |
| Submit an order that trades | O(T), plus O(log P) for each level it empties |
| Submit a market buy | as above, doubled by the `costToBuy` walk |
| Cancel | O(log P) |
| View depth | O(L + K) |
| View account or open orders | O(size of the result) |

Costs from per-account sets are left out, as those are capped at 200 entries.

**Determinism rule.** Never let the iteration order of an `unordered_map` affect events or results, because it can differ between platforms. Use it for lookup only, or sort first.

---

## 9. Invariants

> **In plain terms:** the rules that must be true after every single command. If one breaks, there is a bug, even if everything looks fine from outside.

These define "correct". `findBrokenInvariant()` checks 1-5, and tests call it after every command in long random sequences.

1. **Conservation.** The sum of all accounts' cash equals `totalCash_`, and the same holds for each symbol's shares.
2. **No negatives.** No available or reserved amount is below zero.
3. **Reservations match.** Each account's reserved cash and shares equal the sum of `reserved` over its open orders. For a resting buy, `reserved == limitPrice * remaining`; for a resting sell, `reserved == remaining`.
4. **Exchange and book agree.** An order is in `openOrders_` exactly when it is resting in its book. Total quantities match.
5. **The book is not crossed.** The best bid is below the best ask when both exist.
6. **Determinism.** The same commands in the same order produce the same events.

---

## 10. Daemon

> **In plain terms:** the program around the exchange. It deals with the messy outside world (networks, files, threads, time) so that `Exchange` does not have to.

Files: `include/daemon/*.h`, `src/daemon/*.cpp`, `apps/exchanged.cpp`

### 10.1 Threads

| Thread | Count | Does |
|---|---|---|
| Engine | 1 | Everything involving `Exchange`, `CommandLog` and `EventStore` |
| HTTP workers | 8 | Each takes one request, queues it, waits up to 5 seconds for the answer and replies |
| Bots | 1 | Runs each strategy on a timer |

Only the queue and the rate limiters are shared between threads. A fixed pool of workers is simpler than asynchronous I/O and is enough for a few dozen traders. Requests beyond the pool wait in the HTTP library's own queue.

If the engine does not answer within 5 seconds the worker replies `TIMEOUT`, but the command is still in the queue and will be applied. The client finds out by retrying with the same client order ID.

### 10.2 Classes

```cpp
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <random>
#include <thread>

using WallTime = std::chrono::system_clock::time_point;

// Thread-safe queue with a maximum size.
template <typename T>
class BlockingQueue {
public:
    explicit BlockingQueue(size_t capacity) : capacity_(capacity) {}
    bool             tryPush(T item);   // false if full or closed
    std::optional<T> pop();             // waits; empty once closed and drained
    void             close();
private:
    std::mutex mutex_;
    std::condition_variable notEmpty_;
    std::deque<T> items_;
    size_t capacity_;
    bool closed_ = false;
};

// Append-only file, one JSON command per line.
class CommandLog {
public:
    struct Record { uint64_t number; WallTime time; Command command; };
    explicit CommandLog(const std::filesystem::path& path);
    std::vector<Record> readAll();       // removes an incomplete last line left by a crash
    Record append(const Command& command, WallTime time);  // flushed before returning
private:
    std::filesystem::path path_;
    std::ofstream out_;
    uint64_t nextNumber_ = 1;
};

// The latest private events for each account.
class EventStore {
public:
    struct Stored { Event event; WallTime time; };
    struct Page {
        std::vector<Stored> events;
        bool missed;   // some events after `after` are too old to return
        bool more;     // ask again from the last event returned
    };
    explicit EventStore(size_t perAccount = 10'000) : perAccount_(perAccount) {}
    void add(const Event& event, WallTime time);   // ignores public events
    Page after(AccountId account, SeqNo after, size_t limit) const;
private:
    struct History { std::deque<Stored> events; SeqNo lastDropped = 0; };
    std::unordered_map<AccountId, History> histories_;
    size_t perAccount_;
};

struct ListMarkets   {};
struct GetDepth      { Symbol symbol; size_t levels; };
struct GetTrades     { Symbol symbol; size_t limit; };
struct GetAccount    { AccountId account; };
struct GetOpenOrders { AccountId account; };
struct GetEvents     { AccountId account; SeqNo after; size_t limit; };
using Query = std::variant<ListMarkets, GetDepth, GetTrades, GetAccount, GetOpenOrders, GetEvents>;

using QueryResult = std::variant<std::vector<MarketSummary>, std::optional<OrderBook::Depth>,
                                 std::vector<TradePrint>, std::optional<AccountSnapshot>,
                                 std::vector<OpenOrder>, EventStore::Page>;
using Request  = std::variant<Command, Query>;
using Response = std::variant<CommandResult, QueryResult>;

// Owns the exchange and the only thread that touches it.
class Engine {
public:
    explicit Engine(const std::filesystem::path& logPath);   // replays any existing log
    ~Engine();                                               // stops and joins the thread
    std::optional<std::future<Response>> send(Request request);  // empty if the queue is full
private:
    struct Work { Request request; std::promise<Response> reply; };
    void run();
    Response handle(const Request& request);

    CommandLog          log_;
    EventStore          events_;
    WallTime            commandTime_{};   // time given to events from the current command
    Exchange            exchange_;
    BlockingQueue<Work> queue_{1024};
    std::thread         thread_;          // last, so it starts after everything else exists
};

// Token bucket: allows short bursts, limits the long-run rate.
class RateLimiter {
public:
    using Clock = std::chrono::steady_clock;
    RateLimiter(double perSecond, double burst) : perSecond_(perSecond), burst_(burst), tokens_(burst) {}
    bool allow(Clock::time_point now);
private:
    double perSecond_, burst_, tokens_;
    std::optional<Clock::time_point> last_;
};

// One limiter per account. Called from the HTTP worker threads, so it has its own lock.
class RateLimiters {
public:
    RateLimiters(double perSecond, double burst) : perSecond_(perSecond), burst_(burst) {}
    bool allow(AccountId account, RateLimiter::Clock::time_point now);
private:
    std::mutex mutex_;
    double perSecond_, burst_;
    std::unordered_map<AccountId, RateLimiter> limiters_;
};

// The HTTP front door. Every handler checks the token, turns the JSON body into a Request,
// gives it to the Engine, waits for the Response and turns that back into JSON.
// Built on a small HTTP library (decision 6); no other class knows which.
class HttpServer {
public:
    struct Options {
        std::string host = "127.0.0.1";    // only changed deliberately, see 10.5
        uint16_t    port = 8080;
        size_t      workers = 8;
        size_t      maxBodyBytes = 64 * 1024;
        std::chrono::milliseconds engineTimeout{5000};
    };
    HttpServer(Options options, Engine& engine, std::unordered_map<std::string, AccountId> tokens);
    ~HttpServer();
    void run();    // blocks until stop()
    void stop();
private:
    struct Impl;                      // holds the HTTP library's objects
    std::unique_ptr<Impl> impl_;
    Options options_;
    Engine& engine_;
    std::unordered_map<std::string, AccountId> tokens_;   // read only after startup
    RateLimiters limiters_{10, 20};
};

// What a bot sees: the same information any trader can request.
struct BotView {
    MarketSummary market;
    AccountSnapshot account;
    std::vector<OpenOrder> openOrders;
};

class Strategy {
public:
    virtual ~Strategy() = default;
    virtual std::vector<Command> onTick(const BotView& view, std::mt19937_64& rng) = 0;
};
class MarketMaker  : public Strategy { public: std::vector<Command> onTick(const BotView&, std::mt19937_64&) override; };
class RandomTrader : public Strategy { public: std::vector<Command> onTick(const BotView&, std::mt19937_64&) override; };
```

`Strategy` uses virtual methods, unlike commands and events, because new strategies should be easy to add without changing existing code.

**MarketMaker:** each tick, cancels its old quotes and places a buy just below and a sell just above a reference price (the last price, or a configured starting price). It shifts both quotes down when it holds too many shares and up when it holds too few.

**RandomTrader:** each tick, with some probability, sends a small random buy or sell near the current price.

### 10.3 Startup, logging and recovery

- **Config file** (JSON, never committed): host, port, log path, symbols, accounts with starting balances and API keys, bots. The `PORT` environment variable overrides the port.
- **API keys (first version).** The owner is the only administrator. To let someone trade, generate a long random key (for example `openssl rand -hex 32`), add an account for it to the config and give them the key. To revoke access, remove the key and restart. There is no sign-up, login page, OAuth or key rotation yet.
- **First start:** the log is empty, so the daemon turns the config into admin commands and logs them like any others.
- **Later starts:** the daemon replays the log to rebuild the market, and does not apply starting balances again.
- **Each command** is written and flushed to the log, then applied, then answered. If the write fails, the daemon stops instead of continuing without a record.
- **After a crash,** a trader may not know whether their last order went through. Retrying with the same client order ID gives the correct answer.
- Flushing protects against the daemon crashing, but not against power loss. That is acceptable for a simulation.
- Queries are not logged. Bot orders are logged like anyone else's, so replay does not need the bots to run.

`apps/replay.cpp` applies a log to a new `Exchange` and compares the events with those saved from the original run.

### 10.4 HTTP API

JSON over HTTP. Prices are whole numbers of ticks, so 100 ticks is 1.00. Every request except `GET /health` carries `Authorization: Bearer <api-key>`.

| Request | Does | Query |
|---|---|---|
| `GET /health` | Answers `{"ok":true}`. No key needed. A quick way to check the daemon is up. | |
| `GET /markets` | List symbols | `ListMarkets` |
| `GET /markets/{symbol}/depth?levels=5` | Price levels | `GetDepth` |
| `GET /markets/{symbol}/trades?limit=20` | Recent public trades | `GetTrades` |
| `GET /account` | The caller's balances | `GetAccount` |
| `GET /orders` | The caller's open orders | `GetOpenOrders` |
| `POST /orders` | Submit an order | `SubmitOrder` command |
| `DELETE /orders/{id}` | Cancel an order | `CancelOrder` command |
| `GET /events?after=0&limit=50` | The caller's events | `GetEvents` |

```
POST /orders
Authorization: Bearer ...
{"client_order_id":"a-17","symbol":"ACME","side":"buy","type":"limit","price":10100,"quantity":10}

200 {"order":42,"status":"partial","filled":4,"remaining":6,"executions":[{"price":10050,"quantity":4}],"duplicate":false}
```

```
POST /orders
{"client_order_id":"a-18","symbol":"ACME","side":"buy","type":"limit","price":10100,"quantity":900}

422 {"error":"INSUFFICIENT_CASH","required":9090000,"available":99200}
```

**Status codes.** The body's `error` field is what clients should act on.

| Code | Meaning |
|---|---|
| 200 | Done. For a command, `duplicate` says whether it was a retry. |
| 400 | `BAD_REQUEST`: malformed JSON, missing field or bad number |
| 401 | `BAD_TOKEN`: missing or unknown token |
| 413 | Body over 64 KB |
| 422 | The exchange refused it, with one of the `RejectReason` values |
| 429 | `RATE_LIMITED`, with a `Retry-After` header |
| 503 | `BUSY`: the queue is full |
| 504 | `TIMEOUT`: no answer in 5 seconds. A command may still be applied, so retry it with the same `client_order_id`. |

400, 401, 413, 429, 503 and 504 are produced before a request reaches `Exchange` (or without waiting for it), so they are not logged and create no events.

- The account always comes from the API key. A request cannot name another account.
- Admin commands are not available over HTTP. They come only from the config file and the daemon's own console.
- The daemon speaks plain HTTP, which is fine on a home network you trust. See 10.5 for what that means for API keys.

### 10.5 Running it locally

> **In plain terms:** this is a test project. It runs on your own computer and you send requests from the same machine. Anyone else who wants it runs their own copy, on their laptop or their own server.

- **Start it** with `exchanged --config config.json`.
- **Default:** the daemon binds to `127.0.0.1`, so only programs on the same machine can reach it. Requests come from `curl`, scripts or any HTTP client on that machine.
- **Each copy is its own market,** with its own config, API keys and command log. There is nothing shared between copies and nothing to sign up for.
- **Reaching it from another device** is possible by setting `host` to `0.0.0.0`, but this is not a goal. The daemon speaks plain HTTP, so API keys would cross the network unencrypted. Only do it on a network you trust, and never forward the port to the internet.
- **Running it on a server** needs a long-running process (not short-lived serverless functions), a disk that survives restarts for the log, exactly one instance (the log has a single writer), and HTTPS in front. Nothing in the project depends on that, and none of it is built.
- **Data.** The command log is a file on disk. If the process stops, restarting it replays the log, so nothing is lost.

---

## 11. MCP service (later)

> **Not part of the first version.** The first version is bots and people using the HTTP API in section 10.4. This section keeps the design for when AI agents are added, so nothing has to be rethought. Milestones 0-5 do not depend on it.
>
> **In plain terms:** the AI agent's trading screen and keyboard. It has eight tools: six to look and two to act. It is a small separate program that turns each tool call into a request to the daemon's HTTP API.

Files: `mcp/server.py`, `mcp/client.py`, `mcp/money.py`

| Module | Contents |
|---|---|
| `money.py` | `parse_price("101.50") -> 10150` and `format_price(10150) -> "101.50"`, using `Decimal` |
| `client.py` | `ExchangeClient`: one method per API call, built on `httpx`, taking the token as an argument |
| `server.py` | One function per tool, plus error messages |

**Transport.** The service runs over MCP's Streamable HTTP transport, so one shared instance serves many agents. Each agent connects with its own bearer token. The service forwards that token to the daemon, keeps no tokens of its own and holds no per-agent state, so the daemon decides which account a call belongs to. The same tools can also run over stdio for local use, with the token read from an environment variable. How each MCP client supplies a token to a remote server varies, and is checked at milestone 4 (decision 8).

**Timeouts.** Reads may be retried once automatically. A timed-out command is not retried by the service. It returns an error telling the agent to check `get_my_events` or resubmit with the same `client_order_id`.

### Tools

| Tool | Arguments | Returns |
|---|---|---|
| `list_symbols` | none | symbols, last price, best bid and ask, volume, halted or not |
| `get_order_book` | `symbol`, `levels` (default 5, max 20) | price, quantity and order count per level |
| `get_recent_trades` | `symbol`, `limit` (default 20, max 100) | public trades, newest first |
| `get_account` | none | available and reserved cash and shares |
| `get_open_orders` | none | open orders with remaining quantity |
| `get_my_events` | `after_seq`, `limit` (default 50, max 200) | the account's events, and whether any were missed |
| `place_order` | `client_order_id`, `symbol`, `side`, `type`, `quantity`, `limit_price` | order ID, status, executions |
| `cancel_order` | `order_id` | quantity cancelled |

### Rules for the tools

- **Prices are decimal strings** such as `"101.50"`. More than two decimals is an error. Ticks stay internal, since an agent could easily read 10150 as a price of 10,150.
- **Errors say what to do next.** For example: `INSUFFICIENT_CASH: this order needs 90900.00 but only 992.00 is available. Reduce the quantity or price, or cancel an open order.`
- **Results are small,** so a call cannot flood an agent's context.
- **Agents poll.** An agent acts only when it is running, so `get_my_events` lets it catch up since its last turn.
- **Logs go to stderr,** and never contain tokens. In stdio mode, stdout must contain nothing but MCP messages.

### Safety and fairness

- The daemon enforces every limit. The MCP service and the agent's prompt are not trusted to.
- The token is passed only to the daemon and never appears in a tool result or a log. Each call uses the token of the connection it came from, so one agent can never act as another.
- No text written by one trader is shown to another, so one agent cannot inject instructions into another through the market. Client order IDs are returned only to their owner.
- Bots act once per second by default. An AI agent takes seconds to decide, and faster bots would make every price it reads out of date.

---

## 12. Testing

> **In plain terms:** small tests show that each part works, and large random tests look for situations nobody thought of.

| Level | What is tested |
|---|---|
| `Balance` | Each method, exact limits, and errors on misuse |
| `OrderBook` additions | `depth` ordering and totals; `costToBuy` equals what a market buy then pays; `drainTrades` returns each trade once |
| `Exchange` examples | Section 7.4 step by step, and every `RejectReason` |
| `Exchange` random | 100,000 random commands per seed, checking invariants 1-5 after each |
| Second implementation | Random orders give the same trades from `OrderBook` and from a deliberately simple version that scans a plain list |
| Replay | Same log, same events. Also with the last line cut short. |
| Daemon | Malformed JSON, oversized bodies, missing or wrong tokens, rate limiting, timeouts, disconnecting mid-request, many clients at once |
| MCP service (later) | Price conversion, error messages, timeouts, each tool against a real daemon over HTTP, and two agents with different tokens on one service never seeing each other's data |

Cases that are easy to miss:

- A buy that fills at several prices, all better than its limit
- A market buy for more shares than are on offer
- A market buy that can afford the first price level but not the second
- Two orders that together cost more than the account has
- An account trading with itself
- Cancelling an order that is partly filled, already filled, or someone else's
- A retry after the original order has filled
- A sell of shares already reserved by another sell

Checks run locally with `scripts/check.sh`, which builds and tests with and without the address and undefined-behaviour sanitizers, and with the thread sanitizer for the daemon. There is no hosted CI.

---

## 13. Milestones and AI-assisted workflow

### File layout

```
include/   order.h  trade.h  orderbook.h  analytics.h          existing
           types.h  account.h  commands.h  events.h  exchange.h
           daemon/
src/       main.cpp (existing CLI)  exchange.cpp  daemon/
apps/      exchanged.cpp  replay.cpp
scripts/   check.sh
mcp/       later: server.py  client.py  money.py
tests/     tests.cpp (existing)  exchange_tests.cpp  daemon_tests.cpp
docs/      SPEC.md
```

### Milestones

Each milestone is one review and leaves the project working.

| # | Deliverable | Done when |
|---|---|---|
| 0 | `scripts/check.sh` and `AGENTS.md` | One local command builds and runs the tests with and without sanitizers, and is run before every commit |
| 1a | `types.h` and the `OrderBook` additions | New tests pass; the benchmark is no slower than normal variation |
| 1b | `Balance`, `Account`, `Exchange` | Every example in section 7 passes; invariants 1-5 hold in the random tests |
| 2 | `CommandLog` and `replay` | A recorded session replays to identical events |
| 3 | `Engine`, `HttpServer` | Two clients using `curl` trade with each other; malformed requests are survived; thread sanitizer is clean |
| 4 | Bots | A market runs unattended for an hour with all invariants intact |
| 5 | Playable demo | Two people using `curl` (or a small script) trade in a market with bots, and a report shows each account's profit and loss |

Later: MCP service and an AI agent demo (section 11), live display, self-trade prevention, turn-based mode for repeatable agent comparisons, flat tick-indexed book.

### Workflow

This spec is the source of truth. AI writes much of the code; a person owns the design and decides what is correct. For each milestone:

1. **Agree the interface.** Write the headers and get them reviewed before any implementation.
2. **Write tests first**, from this spec and not from the implementation.
3. **Implement** in small commits until the tests pass.
4. **Review.** A person reads the diff, and a fresh AI session that did not write the code reviews it against this spec.
5. **Update this spec** in the same branch if the design changed.

Rules for coding agents, to go in `AGENTS.md`:

- Never weaken, skip or delete a test to make it pass. If a test looks wrong, stop and explain why.
- Do not change matching behaviour unless the task says so.
- No floating point, I/O, clocks or threads in `Exchange`.
- Ask before adding a dependency.
- Run the full build and tests before saying a task is done, and report failures as they are.
- Rerun the benchmark after any `OrderBook` change and report before and after.

`submit`, `settle` and `Balance` deserve the closest human review, because every money bug would be there.

**Example task prompt**

> Implement milestone 1b from `docs/SPEC.md`. Start with the headers only, then stop for review. Do not implement anything from later milestones.

---

## 14. Open decisions

| # | Question | Default in this spec | Decide by |
|---|---|---|---|
| 1 | MCP service language | Python with the official SDK | When MCP is added |
| 2 | Continuous or turn-based market | Continuous with slow bots; turn-based later | Milestone 5 |
| 3 | What traders trade on | Order book only. With no news or underlying value, prices are just supply and demand. Simulated news or a hidden fair value would make trader behaviour more interesting. | Milestone 5 |
| 4 | C++ JSON library | nlohmann/json, used only in the daemon and log | Milestone 2 |
| 5 | Self-trades | Allowed | After milestone 1b |
| 6 | C++ HTTP library | `cpp-httplib`: one header, built-in thread pool. Heavier options (Boost.Beast, Drogon) only if it proves too slow. | Before milestone 3 |
| 7 | Where it is hosted | Decided: it runs locally and anyone else runs their own copy (10.5). No hosted instance. | Closed |
| 8 | How agents authenticate to the MCP service | The same API key, as a bearer token in a header. OAuth and self-service keys only if the project is opened to other people. | When MCP is added |
