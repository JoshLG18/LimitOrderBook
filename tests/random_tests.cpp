// ----- Random tests for Exchange -------------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  ctest, through the `tests` target in CMakeLists.txt (run by
//           scripts/check.sh).
//
// Function: Looks for situations nobody thought of. It sends the Exchange a long
//           stream of random commands from a fixed seed, some valid and some
//           deliberately wrong, and after every single one checks that the books
//           still add up. If any command could ever create or lose cash or shares,
//           leave a reservation behind, or leave a book out of step with the open
//           orders, the test stops and prints the seed, the step and the command,
//           so the run can be repeated exactly. It also checks that running the
//           same seed twice gives identical events and balances, which is what
//           replaying a saved log relies on. Amounts are whole numbers: ticks for
//           cash (100 ticks = 1.00) and shares for stock.
// ---------------------------------------------------------------------------------

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "exchange.h"
#include "messages.h"
#include "test_exchange.h"
#include "types.h"

// ---------------------------------------------------------------------------------
// Settings

namespace {

constexpr size_t kTraders = 5;                  // accounts 1 to 5
constexpr Ticks kStartingCash = 1'000'000;      // 10,000.00 each
constexpr Quantity kStartingShares = 200;       // of each symbol, each
constexpr size_t kStepsPerSeed = 100'000;

// Prices stay within 20 ticks of the middle, so orders cross and trade all
// the time.
constexpr Ticks kMiddlePrice = 10000;
constexpr Ticks kPriceSpread = 20;

// ---------------------------------------------------------------------------------
// Describing a command in words, for failure messages

std::string sideName(OrderSide side) {
    return side == OrderSide::BUY ? "BUY" : "SELL";
}

std::string typeName(OrderType type) {
    return type == OrderType::LIMIT ? "LIMIT" : "MARKET";
}

std::string describe(const Command& command) {
    if (const auto* c = std::get_if<SubmitOrder>(&command)) {
        return "SubmitOrder{account " + std::to_string(c->account) +
               ", client ID '" + c->clientOrderId + "', " + c->symbol + " " +
               sideName(c->side) + " " + typeName(c->type) + ", price " +
               std::to_string(c->price) + ", quantity " +
               std::to_string(c->quantity) + "}";
    }
    if (const auto* c = std::get_if<CancelOrder>(&command)) {
        return "CancelOrder{account " + std::to_string(c->account) +
               ", order " + std::to_string(c->order) + "}";
    }
    if (const auto* c = std::get_if<OpenAccount>(&command)) {
        return "OpenAccount{'" + c->name + "'}";
    }
    if (const auto* c = std::get_if<DepositCash>(&command)) {
        return "DepositCash{account " + std::to_string(c->account) +
               ", amount " + std::to_string(c->amount) + "}";
    }
    if (const auto* c = std::get_if<DepositShares>(&command)) {
        return "DepositShares{account " + std::to_string(c->account) + ", " +
               c->symbol + ", amount " + std::to_string(c->amount) + "}";
    }
    if (const auto* c = std::get_if<AddSymbol>(&command)) {
        return "AddSymbol{'" + c->symbol + "'}";
    }
    if (const auto* c = std::get_if<SetHalted>(&command)) {
        return std::string("SetHalted{") + (c->halted ? "true" : "false") + "}";
    }
    return "an unknown command";
}

// ---------------------------------------------------------------------------------
// What a run did, so two runs can be compared

struct Summary {
    // A fingerprint of every event, in order, and how many there were.
    uint64_t eventHash = 0;
    size_t eventCount = 0;

    // Where every account ended up: available and reserved.
    std::map<AccountId, std::pair<Ticks, Ticks>> cash;
    std::map<std::pair<AccountId, Symbol>, std::pair<Quantity, Quantity>> shares;

    // Counts, to show that a run really exercised the exchange.
    size_t ordersAccepted = 0;
    size_t retriesAnswered = 0;
    size_t refusals = 0;
    size_t fills = 0;
    size_t requestedCancels = 0;     // a trader cancelled a resting order
    size_t marketRemainders = 0;     // a market order's leftover was cancelled
    size_t haltChanges = 0;
};

// ---------------------------------------------------------------------------------
// One run of random commands

class RandomDay {
public:
    explicit RandomDay(uint64_t seed) : seed_(seed), rng_(seed) {}

    // Set up the market, then send `steps` random commands, checking the books
    // after each one.
    void run(size_t steps) {
        setUp();
        for (size_t i = 0; i < steps; ++i) send(nextCommand());
        checkNothingWasCreatedOrLost();
    }

    Summary summary() const {
        Summary result = summary_;
        result.eventHash = hash_;
        for (AccountId id = 1; id <= static_cast<AccountId>(kTraders); ++id) {
            auto account = t_.exchange.account(id);
            result.cash[id] = {account->cash.available(), account->cash.reserved()};
            for (const auto& [symbol, balance] : account->shares) {
                result.shares[{id, symbol}] = {balance.available(),
                                               balance.reserved()};
            }
        }
        return result;
    }

private:
    // -----------------------------------------------------------------------------
    // Setting up

    void setUp() {
        send(AddSymbol{"ACME"});
        send(AddSymbol{"MSFT"});
        for (size_t i = 0; i < kTraders; ++i) {
            const AccountId id = static_cast<AccountId>(i + 1);
            send(OpenAccount{"trader" + std::to_string(id)});
            send(DepositCash{id, kStartingCash});
            send(DepositShares{id, "ACME", kStartingShares});
            send(DepositShares{id, "MSFT", kStartingShares});
        }
    }

    // -----------------------------------------------------------------------------
    // Small random choices

    // A random number from 0 up to, but not including, n.
    uint64_t pick(uint64_t n) { return rng_() % n; }

    AccountId randomTrader() { return static_cast<AccountId>(pick(kTraders) + 1); }
    Symbol randomSymbol() { return pick(2) == 0 ? "ACME" : "MSFT"; }
    OrderSide randomSide() {
        return pick(2) == 0 ? OrderSide::BUY : OrderSide::SELL;
    }
    Ticks randomPrice() {
        const Ticks offset = static_cast<Ticks>(pick(2 * kPriceSpread + 1));
        return kMiddlePrice - kPriceSpread + offset;
    }
    std::string freshClientId() { return "r-" + std::to_string(step_); }

    // One of the last 50 orders that were sent.
    SubmitOrder recentOrder() {
        const size_t recent = sent_.size() < 50 ? sent_.size() : 50;
        return sent_[sent_.size() - 1 - pick(recent)];
    }

    // -----------------------------------------------------------------------------
    // Picking the next command

    Command nextCommand() {
        // Trading does not stay paused for long.
        if (t_.exchange.halted() && pick(100) < 15) return SetHalted{false};

        const uint64_t roll = pick(100);
        if (roll < 45) return randomLimitOrder();
        if (roll < 60) return randomMarketOrder();
        if (roll < 80) return randomCancel();
        if (roll < 85) return randomDeposit();
        if (roll < 87) return SetHalted{!t_.exchange.halted()};
        return somethingWrong();
    }

    // An ordinary limit order in the usual price range.
    SubmitOrder ordinaryLimitOrder() {
        const Quantity quantity = static_cast<Quantity>(pick(20) + 1);
        return SubmitOrder{randomTrader(), freshClientId(), randomSymbol(),
                           randomSide(), OrderType::LIMIT, randomPrice(), quantity};
    }

    SubmitOrder randomLimitOrder() {
        SubmitOrder order = ordinaryLimitOrder();
        sent_.push_back(order);
        return order;
    }

    SubmitOrder randomMarketOrder() {
        const Quantity quantity = static_cast<Quantity>(pick(30) + 1);
        SubmitOrder order{randomTrader(), freshClientId(), randomSymbol(),
                          randomSide(), OrderType::MARKET, 0, quantity};
        sent_.push_back(order);
        return order;
    }

    // Mostly a trader cancelling one of their own orders that is open right now,
    // sometimes someone else trying to cancel it, sometimes an order number from
    // nowhere.
    Command randomCancel() {
        const AccountId owner = randomTrader();
        const std::vector<OpenOrder> open = t_.exchange.openOrders(owner);
        const uint64_t roll = pick(10);

        if (!open.empty() && roll < 7) {
            return CancelOrder{owner, open[pick(open.size())].id};    // their own
        }
        if (!open.empty() && roll < 9) {
            AccountId other = randomTrader();
            if (other == owner) {
                other = owner % static_cast<AccountId>(kTraders) + 1;
            }
            return CancelOrder{other, open[pick(open.size())].id};    // not theirs
        }
        return CancelOrder{owner, nonsenseOrderNumber()};
    }

    OrderId nonsenseOrderNumber() {
        return static_cast<OrderId>(pick(placed_.size() + 20) + 1);
    }

    Command randomDeposit() {
        if (pick(2) == 0) {
            const Ticks amount = static_cast<Ticks>(pick(200000) + 1);
            return DepositCash{randomTrader(), amount};
        }
        const Quantity amount = static_cast<Quantity>(pick(100) + 1);
        return DepositShares{randomTrader(), randomSymbol(), amount};
    }

    // -----------------------------------------------------------------------------
    // Picking a command that is wrong, or a retry. Each kind of mistake is a small
    // function of its own.

    Command somethingWrong() {
        switch (pick(13)) {
            case 0:  return orderFromNoSuchAccount();
            case 1:  return orderInNoSuchMarket();
            case 2:  return orderWithBadlyFormedSymbol();
            case 3:  return orderWithBadQuantity();
            case 4:  return orderWithBadPrice();
            case 5:  return marketOrderWithAPrice();
            case 6:  return orderWithBadClientId();
            case 7:  return badCashDeposit();
            case 8:  return badShareDeposit();
            case 9:  return retryOfAnEarlierOrder();
            case 10: return reuseOfAnEarlierClientId();
            case 11: return addASymbolThatIsWrongOrExists();
            default: return CancelOrder{randomTrader(), 1'000'000};
        }
    }

    SubmitOrder orderFromNoSuchAccount() {
        SubmitOrder order = ordinaryLimitOrder();
        order.account = 99;
        return order;
    }

    SubmitOrder orderInNoSuchMarket() {
        SubmitOrder order = ordinaryLimitOrder();
        order.symbol = "ZZZ";
        return order;
    }

    SubmitOrder orderWithBadlyFormedSymbol() {
        SubmitOrder order = ordinaryLimitOrder();
        order.symbol = "acme";
        return order;
    }

    SubmitOrder orderWithBadQuantity() {
        const Quantity bad[] = {0, -3, kMaxQuantity + 1};
        SubmitOrder order = ordinaryLimitOrder();
        order.quantity = bad[pick(3)];
        return order;
    }

    SubmitOrder orderWithBadPrice() {
        const Ticks bad[] = {0, -1, kMaxPrice + 1};
        SubmitOrder order = ordinaryLimitOrder();
        order.price = bad[pick(3)];
        return order;
    }

    // A market order must have price 0, and this one keeps its limit price.
    SubmitOrder marketOrderWithAPrice() {
        SubmitOrder order = ordinaryLimitOrder();
        order.type = OrderType::MARKET;
        return order;
    }

    SubmitOrder orderWithBadClientId() {
        const std::string bad[] = {"", "a b", std::string(65, 'x')};
        SubmitOrder order = ordinaryLimitOrder();
        order.clientOrderId = bad[pick(3)];
        return order;
    }

    // Zero or negative, or to an account that does not exist.
    Command badCashDeposit() {
        const Ticks amount = static_cast<Ticks>(pick(3)) - 2;        // -2, -1 or 0
        const AccountId account = pick(2) == 0 ? randomTrader() : AccountId{99};
        return DepositCash{account, amount};
    }

    // Zero or negative, or a symbol that has no market.
    Command badShareDeposit() {
        const Quantity amount = static_cast<Quantity>(pick(3)) - 2;  // -2, -1 or 0
        const Symbol symbol = pick(2) == 0 ? "ZZZ" : "ACME";
        return DepositShares{randomTrader(), symbol, amount};
    }

    // Exactly the same request as one sent recently.
    Command retryOfAnEarlierOrder() {
        if (sent_.empty()) return SetHalted{t_.exchange.halted()};
        return recentOrder();
    }

    // The same client order ID as one sent recently, for a different order.
    Command reuseOfAnEarlierClientId() {
        if (sent_.empty()) return SetHalted{t_.exchange.halted()};
        SubmitOrder order = recentOrder();
        order.quantity += 1;
        return order;
    }

    Command addASymbolThatIsWrongOrExists() {
        return AddSymbol{pick(2) == 0 ? "ACME" : "bad symbol"};
    }

    // -----------------------------------------------------------------------------
    // Sending a command and checking everything afterwards

    std::string where(const Command& command) const {
        return "seed " + std::to_string(seed_) + ", step " +
               std::to_string(step_) + ", " + describe(command);
    }

    void send(const Command& command) {
        ++step_;

        CommandResult result;
        try {
            result = t_.exchange.apply(command);
        } catch (const std::exception& problem) {
            FAIL(where(command) << " threw: " << problem.what());
        }

        learnFrom(command, result);
        checkEvents(command);

        const std::optional<std::string> broken = t_.exchange.findBrokenInvariant();
        if (broken.has_value()) {
            FAIL(where(command) << " broke the books: " << *broken);
        }
    }

    // Remember what the exchange accepted, so later commands can refer to it.
    void learnFrom(const Command& command, const CommandResult& result) {
        if (const auto* reply = std::get_if<SubmitResult>(&result)) {
            if (reply->duplicate) ++summary_.retriesAnswered;
            if (!reply->reject.has_value() && !reply->duplicate) {
                ++summary_.ordersAccepted;
                const auto& order = std::get<SubmitOrder>(command);
                placed_.push_back({reply->order, order.account});
            }
        }
        if (const auto* reply = std::get_if<AdminResult>(&result)) {
            if (reply->reject.has_value()) return;
            if (const auto* cash = std::get_if<DepositCash>(&command)) {
                totalCash_ += cash->amount;
            }
            if (const auto* shares = std::get_if<DepositShares>(&command)) {
                totalShares_[shares->symbol] += shares->amount;
            }
        }
    }

    void mix(uint64_t value) { hash_ = (hash_ ^ value) * 1099511628211ULL; }

    // Every event must follow the last with no gap, and be public or private as its
    // kind requires. Each one is also folded into the fingerprint of the run.
    void checkEvents(const Command& command) {
        for (const Event& event : t_.events) {
            if (event.seq != lastSeq_ + 1) {
                FAIL(where(command) << ": event " << event.seq
                                    << " followed event " << lastSeq_);
            }
            lastSeq_ = event.seq;
            ++summary_.eventCount;

            checkAudience(command, event);
            fingerprint(event);
            countKinds(event);
        }
        t_.events.clear();
    }

    // Trade prints, new markets and halts are for everyone. The rest are private.
    void checkAudience(const Command& command, const Event& event) {
        const bool isPublicKind = isKind<TradePrint>(event) ||
                                  isKind<SymbolAdded>(event) ||
                                  isKind<HaltChanged>(event);
        if (isPublicKind && event.audience.has_value()) {
            FAIL(where(command) << ": public event " << event.seq
                                << " has an audience");
        }
        if (!isPublicKind && !event.audience.has_value()) {
            FAIL(where(command) << ": private event " << event.seq
                                << " has no audience");
        }
    }

    void fingerprint(const Event& event) {
        mix(event.seq);
        mix(event.audience.has_value()
                ? static_cast<uint64_t>(*event.audience) + 1
                : 0);
        mix(event.body.index());
        if (const auto* fill = std::get_if<OrderFilled>(&event.body)) {
            mix(static_cast<uint64_t>(fill->price));
            mix(static_cast<uint64_t>(fill->quantity));
            mix(static_cast<uint64_t>(fill->remaining));
        }
        if (const auto* print = std::get_if<TradePrint>(&event.body)) {
            mix(static_cast<uint64_t>(print->price));
            mix(static_cast<uint64_t>(print->quantity));
        }
    }

    void countKinds(const Event& event) {
        if (isKind<OrderFilled>(event)) ++summary_.fills;
        if (isKind<OrderRejected>(event)) ++summary_.refusals;
        if (isKind<HaltChanged>(event)) ++summary_.haltChanges;
        if (const auto* cancelled = std::get_if<OrderCancelled>(&event.body)) {
            if (cancelled->reason == CancelReason::REQUESTED) {
                ++summary_.requestedCancels;
            } else {
                ++summary_.marketRemainders;
            }
        }
    }

    // The test keeps its own count of everything deposited, so this does not rely
    // on the exchange's own totals.
    void checkNothingWasCreatedOrLost() {
        Ticks cash = 0;
        std::map<Symbol, Quantity> shares;
        for (AccountId id = 1; id <= static_cast<AccountId>(kTraders); ++id) {
            auto account = t_.exchange.account(id);
            cash += account->cash.total();
            for (const auto& [symbol, balance] : account->shares) {
                shares[symbol] += balance.total();
            }
        }
        CHECK(cash == totalCash_);
        CHECK(shares["ACME"] == totalShares_["ACME"]);
        CHECK(shares["MSFT"] == totalShares_["MSFT"]);
        CHECK_FALSE(t_.exchange.findBrokenInvariant().has_value());
    }

    // -----------------------------------------------------------------------------
    // What the run keeps

    uint64_t seed_;
    std::mt19937_64 rng_;
    TestExchange t_;
    size_t step_ = 0;
    SeqNo lastSeq_ = 0;
    uint64_t hash_ = 14695981039346656037ULL;
    Summary summary_;

    std::vector<SubmitOrder> sent_;                       // every order sent
    std::vector<std::pair<OrderId, AccountId>> placed_;   // orders accepted
    Ticks totalCash_ = 0;                                 // all the test deposited
    std::map<Symbol, Quantity> totalShares_;
};

}  // namespace

// ---------------------------------------------------------------------------------
// The tests

TEST_CASE("Random commands never break the books", "[random]") {
    const uint64_t seed = GENERATE(1, 2, 3, 4);
    INFO("seed " << seed);

    RandomDay day(seed);
    day.run(kStepsPerSeed);

    // The run must really have exercised the exchange, not just refused everything.
    // These are floors at about half of what a run typically produces.
    const Summary summary = day.summary();
    CHECK(summary.ordersAccepted > 25000);
    CHECK(summary.fills > 30000);
    CHECK(summary.refusals > 8000);
    CHECK(summary.requestedCancels > 5000);
    CHECK(summary.marketRemainders > 1500);
    CHECK(summary.retriesAnswered > 400);
    CHECK(summary.haltChanges > 1800);
}

TEST_CASE("The same seed twice gives the same events and balances", "[random]") {
    RandomDay first(7);
    RandomDay second(7);
    first.run(20000);
    second.run(20000);

    const Summary a = first.summary();
    const Summary b = second.summary();

    CHECK(a.eventCount == b.eventCount);
    CHECK(a.eventCount > 10000);
    CHECK(a.eventHash == b.eventHash);
    CHECK(a.cash == b.cash);
    CHECK(a.shares == b.shares);
}

TEST_CASE("Different seeds give different runs", "[random]") {
    RandomDay first(1);
    RandomDay second(2);
    first.run(2000);
    second.run(2000);

    CHECK(first.summary().eventHash != second.summary().eventHash);
}
