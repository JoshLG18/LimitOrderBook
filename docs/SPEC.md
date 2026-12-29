# Mini Exchange: Design Spec

Status: **draft**. Section 10 lists the decisions still open.

## 1. Goal

Turn the existing `OrderBook` into a small simulated exchange where AI agents, scripted bots and people trade against each other. AI agents connect through MCP (Model Context Protocol).

It is finished when:

1. Two AI agents with separate accounts can trade with each other and with bots on one running exchange.
2. No sequence of requests can create or destroy cash or shares, or make a balance negative.
3. Replaying a recorded session reproduces exactly the same events.

**Not in scope:** real money or market data, short selling, margin, fees, order types beyond limit and market, multiple machines.

## 2. Architecture

```
AI agent A ──stdio── MCP adapter A ──┐
AI agent B ──stdio── MCP adapter B ──┤ TCP, localhost only
person ───── terminal client ────────┤ one JSON message per line
                                     ▼
                   ┌───────── exchange daemon (C++) ──────────┐
                   │ Gateway ──> Queue ──> Exchange ──> Books │
                   │ I/O         one       accounts,  one per │
                   │ threads     order     risk       symbol  │
                   │               ▲          │               │
                   │             bots         └─> events, log │
                   └──────────────────────────────────────────┘
```

| Component | Language | Job |
|---|---|---|
| `OrderBook` | C++ | Matching only. Knows nothing about accounts or networking. |
| `Exchange` | C++ | Accounts, reservations, order ownership, events. No I/O, threads or clocks. |
| Daemon | C++ | Sockets, login, rate limits, command queue, log, bots. |
| MCP adapter | Python | Turns MCP tool calls into daemon requests. No trading logic or stored state. |

**Why the adapter is a separate process.** With MCP's stdio transport, each AI client launches its own server process. An exchange inside that process would give every agent a private market. The daemon holds the one shared market, and each agent gets its own small adapter.

**Why the adapter is Python.** MCP has official SDKs for Python and several other languages, but not C++. Hand-writing the protocol in C++ would mean tracking spec changes for no benefit to the exchange.

**Why one matching thread.** All commands pass through one queue, so the exchange and books need no locks and the outcome depends only on command order.

## 3. Exchange core

### Types

- Prices and cash are `int64_t` ticks (100 ticks = 1.00). There is no floating point in the core.
- Limits: price at most 100,000,000 ticks, quantity at most 1,000,000. This keeps `price * quantity` well inside `int64_t`.
- The exchange assigns order IDs, starting at 1 and never reusing them.

### Commands

| Command | Fields |
|---|---|
| `Submit` | account, client order ID, symbol, side, type, price, quantity |
| `Cancel` | account, order ID |
| `OpenAccount`, `Deposit`, `AddSymbol`, `Halt`, `Resume` | admin only |

### Events

Every event has an increasing sequence number.

| Event | Visible to |
|---|---|
| `Accepted`, `Rejected`, `Cancelled` | the account that sent the command |
| `Fill` (order ID, price, quantity, maker or taker) | each account in the trade, one event each |
| `TradePrint` (symbol, price, quantity, aggressor side) | everyone, without account IDs |

### Reservations

Each account has *available* and *reserved* amounts for cash and for each symbol.

| Step | Buyer | Seller |
|---|---|---|
| Limit order accepted | reserve `limit price * quantity` cash | reserve `quantity` shares |
| Fill at price `p` | release `limit price * filled`, pay `p * filled`, receive shares | give up reserved shares, receive `p * filled` cash |
| Cancelled | release what is still reserved | release what is still reserved |

A market buy has no limit price. Before matching, the exchange calculates the exact cost of the quantity available to buy, up to the quantity requested, and rejects the order if the account cannot pay it. Nothing can change between the check and the match because there is one thread.

### Rules

- A repeated client order ID from the same account returns the original result and does not place a second order. AI agents retry after timeouts, so this prevents double orders.
- Only an order's owner can cancel it. Another account gets the same `UNKNOWN_ORDER` error as for an ID that does not exist.
- An account may trade with itself in v1. Balances are unaffected, but it can inflate volume. Blocking it means changing the matching loop, so it is deferred.
- A halted exchange rejects new orders but still accepts cancels.

### Reject reasons

`UNKNOWN_SYMBOL`, `INVALID_PRICE`, `INVALID_QUANTITY`, `INSUFFICIENT_CASH`, `INSUFFICIENT_SHARES`, `NO_LIQUIDITY`, `UNKNOWN_ORDER`, `HALTED`, `RATE_LIMITED`

### Changes needed in `OrderBook`

1. `depth(n)`: total quantity at the best `n` prices on each side. Read-only.
2. `costToBuy(quantity)`: cost and available quantity for a market buy. Read-only.
3. A way to hand trades to the caller without keeping them forever. The `trades` vector grows without limit, which a long-running daemon cannot allow. Needed by milestone 3; until then the exchange reads new entries from `getTrades()`.

## 4. Invariants

These define "correct". Tests check them after every command in long random sequences.

1. Total cash and total shares per symbol change only through admin deposits.
2. No available or reserved amount is ever negative.
3. An account's reserved amounts equal the sum required by its open orders.
4. An order is open in `Exchange` exactly when it is resting in its `OrderBook`.
5. The best bid is below the best ask whenever both exist.
6. The same commands in the same order produce the same events.

Wall-clock timestamps and latency are excluded from events, because they would break invariant 6.

## 5. Daemon protocol

One JSON object per line over TCP, bound to `127.0.0.1`. The first message must log in:

```json
{"op":"login","token":"..."}
{"op":"submit","client_id":"a-17","symbol":"ACME","side":"buy","type":"limit","price":10100,"qty":10}
{"ok":true,"order_id":42,"status":"PARTIAL","filled":4,"remaining":6,"fills":[{"price":10050,"qty":4}]}
```

- The account comes from the token. Requests never contain an account ID.
- Malformed or oversized lines (over 64 KB) get an error, never a crash.
- Commands are written to the log before they are applied. Tokens are never logged.

## 6. MCP tools

| Tool | Arguments | Returns |
|---|---|---|
| `list_symbols` | none | symbols, last price, best bid and ask, halted or not |
| `get_order_book` | `symbol`, `levels` (default 5) | price and quantity per level |
| `get_recent_trades` | `symbol`, `limit` | public trades |
| `get_account` | none | available and reserved cash and shares |
| `get_open_orders` | none | open orders with remaining quantity |
| `get_my_events` | `after_seq` | the account's events since that number |
| `place_order` | `client_order_id`, `symbol`, `side`, `type`, `quantity`, `limit_price` | status, order ID, fills |
| `cancel_order` | `order_id` | quantity cancelled |

Rules for designing the tools:

- **Prices are decimal strings** such as `"101.50"`. The adapter converts them exactly and rejects more than two decimals. Ticks stay internal, since an agent could easily mistake 10150 for a price of 10,150.
- **Errors say what to do next.** For example: `INSUFFICIENT_CASH: order needs 1010.00, available 640.00`.
- **Results are small.** Depth and history have maximum sizes, so a call cannot flood an agent's context.
- **Agents poll.** An agent acts only when it is running, so `get_my_events` lets it catch up on fills since its last turn.
- **No admin tools.** Agents cannot create money, open accounts or halt the market.
- The adapter logs to stderr only. In stdio mode, stdout must contain nothing but MCP messages.

## 7. Agent safety and fairness

- The daemon enforces every limit. The adapter and the agent's prompt are not trusted to.
- Each account has a rate limit and a maximum number of open orders.
- The adapter reads its token from an environment variable and never returns it in a tool result.
- No text written by one trader is ever shown to another, so one agent cannot inject instructions into another through the market. Client order IDs are returned only to their owner.
- Bots act on a configurable timer (default once per second). An AI agent takes seconds to decide, and faster bots would make every price it reads out of date.

## 8. Milestones

Each milestone is one branch and one review, and leaves the project working.

| # | Deliverable | Done when |
|---|---|---|
| 0 | CI and `AGENTS.md` | Every push builds and runs the tests, including with address and undefined-behaviour sanitizers |
| 1 | `Exchange` core and the two read-only `OrderBook` methods | Invariants 1-5 hold over 100,000 random commands on several fixed seeds |
| 2 | Command log and replay tool | A recorded session replays to identical events |
| 3 | Daemon, terminal client, bounded trade history | Two terminals trade with each other; malformed input is survived; thread sanitizer is clean |
| 4 | MCP adapter | An agent can read the market, trade, and see its fills using only the tools |
| 5 | Bots: one market maker, one random trader | A market runs unattended for an hour with all invariants intact |
| 6 | Agent demo | Two AI agents trade in one market, and a report shows each one's profit and loss |

Later: live display, self-trade prevention, turn-based mode for repeatable agent comparisons, flat tick-indexed book.

## 9. AI-assisted development workflow

The spec and invariants are the source of truth. AI writes much of the code; a person owns the design and decides what is correct.

For each milestone:

1. **Agree the interface.** Write the header and get it reviewed before any implementation.
2. **Write tests first**, from this spec and not from the implementation.
3. **Implement** in small commits until the tests pass.
4. **Review.** A person reads the diff, and a fresh AI session with no memory of writing the code reviews it against this spec.
5. **Update this spec** if the design changed, in the same branch.

Rules for coding agents, to go in `AGENTS.md`:

- Never weaken, skip or delete a test to make it pass. If a test looks wrong, stop and explain why.
- Do not change matching behaviour unless the task says so.
- No floating point, I/O, clocks or threads in `Exchange`.
- Ask before adding a dependency.
- Run the full build and tests before saying a task is done, and report failures as they are.
- Rerun the benchmark after any `OrderBook` change and report before and after.

Matching, reservations and settlement deserve the closest human review. As an extra check, tests compare `OrderBook` with a deliberately simple second implementation that scans a plain list of orders. An error has to be made in both to go unnoticed.

**Example task prompt**

> Implement milestone 1 from `docs/SPEC.md`. Start with `include/exchange.h` containing the interface only, then stop for review. Do not implement anything from later milestones.

## 10. Open decisions

| # | Question | Default in this spec |
|---|---|---|
| 1 | MCP adapter language | Python with the official SDK |
| 2 | Continuous or turn-based market | Continuous with slow bots; turn-based later |
| 3 | What agents trade on | Order book only. With no news or underlying value, prices are just supply and demand. Simulated news or a hidden fair value would make agent behaviour more interesting. |
| 4 | C++ JSON library | nlohmann/json, used only in the daemon and log |
