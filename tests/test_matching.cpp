// The rules of the exchange, one test per rule. Read top to bottom to learn
// how the matching engine behaves. Prices are in 1/10000 dollar: 10'000 = $1.00.
#include <gtest/gtest.h>

#include <vector>

#include "le/match/matching_engine.hpp"

namespace {
using namespace le;

constexpr OwnerId kAlice = 1, kBob = 2, kCarol = 3;
constexpr Price k99 = 9'900, k100 = 10'000, k101 = 10'100, k102 = 10'200;

class Matching : public testing::Test {
protected:
    // Send a new order. Returns its id, or 0 if it was rejected.
    OrderId send(OwnerId who, Side side, Qty qty, Price price, OrdType ord = OrdType::Limit) {
        Command c;
        c.owner = who;
        c.side = side;
        c.qty = qty;
        c.price = price;
        c.ord = ord;
        run(c);
        return events[0].type == EventType::Accepted ? events[0].order_id : 0;
    }
    OrderId buy(OwnerId who, Qty qty, Price price, OrdType ord = OrdType::Limit) {
        return send(who, Side::Buy, qty, price, ord);
    }
    OrderId sell(OwnerId who, Qty qty, Price price, OrdType ord = OrdType::Limit) {
        return send(who, Side::Sell, qty, price, ord);
    }
    void cancel(OwnerId who, OrderId id) {
        Command c;
        c.type = CmdType::Cancel;
        c.owner = who;
        c.order_id = id;
        run(c);
    }
    // Returns the order's id afterwards: same if priority was kept, else new.
    OrderId replace(OwnerId who, OrderId id, Qty qty, Price price) {
        Command c;
        c.type = CmdType::Replace;
        c.owner = who;
        c.order_id = id;
        c.qty = qty;
        c.price = price;
        run(c);
        return events[0].type == EventType::Replaced ? events[0].other_id : id;
    }
    void run(Command c) {
        c.token = ++token;
        c.ts = token * 1000;
        events.clear();
        engine.process(c, [&](const Event& e) { events.push_back(e); });
        ASSERT_FALSE(events.empty()) << "every command gets at least one answer";
        for (const Event& e : events) {
            EXPECT_EQ(e.token, c.token);
            EXPECT_EQ(e.ts, c.ts);
        }
        for (const auto& side : engine.book(0).sides)
            EXPECT_TRUE(side.check_invariants(engine.pool()));
    }

    using Types = std::vector<EventType>;
    Types types() const {
        Types t;
        for (const Event& e : events) t.push_back(e.type);
        return t;
    }
    void expect_trade(std::size_t i, OrderId maker, Qty qty, Price price) const {
        ASSERT_LT(i, events.size());
        EXPECT_EQ(events[i].type, EventType::Trade);
        EXPECT_EQ(events[i].order_id, maker);
        EXPECT_EQ(events[i].qty, qty);
        EXPECT_EQ(events[i].price, price);
    }
    void expect_rejected(Reason why) const {
        ASSERT_EQ(events.size(), 1U);
        EXPECT_EQ(events[0].type, EventType::Rejected);
        EXPECT_EQ(events[0].reason, why);
    }
    Bbo bbo() const { return engine.book(0).bbo(); }

    static constexpr auto Accepted = EventType::Accepted, Trade = EventType::Trade,
                          Rested = EventType::Rested, Canceled = EventType::Canceled,
                          Reduced = EventType::Reduced, Replaced = EventType::Replaced;

    MatchingEngine engine{2, 1000};
    std::vector<Event> events;  // what the last command produced
    std::uint64_t token = 0;
};

// ------------------------------------------------------------ resting, matching

TEST_F(Matching, AnOrderThatCannotTradeRestsInTheBook) {
    const OrderId id = buy(kAlice, 100, k99);
    EXPECT_EQ(types(), (Types{Accepted, Rested}));
    EXPECT_EQ(events[1].order_id, id);
    EXPECT_EQ(events[1].qty, 100U);
    sell(kBob, 50, k101);
    EXPECT_EQ(types(), (Types{Accepted, Rested}));
    EXPECT_EQ(bbo(), (Bbo{k99, k101, 100, 50}));
}

TEST_F(Matching, BetterPriceTradesFirst) {
    const OrderId worse = sell(kAlice, 100, k101);
    const OrderId better = sell(kBob, 100, k100);  // arrived later, but cheaper
    buy(kCarol, 150, k101);
    EXPECT_EQ(types(), (Types{Accepted, Trade, Trade}));
    expect_trade(1, better, 100, k100);
    expect_trade(2, worse, 50, k101);
}

TEST_F(Matching, SamePriceTradesInArrivalOrder) {
    const OrderId first = buy(kAlice, 100, k100);
    const OrderId second = buy(kBob, 100, k100);
    sell(kCarol, 150, k100);
    expect_trade(1, first, 100, k100);
    expect_trade(2, second, 50, k100);
    EXPECT_EQ(bbo().bid_qty, 50U);
}

TEST_F(Matching, TheRestingOrderSetsThePrice) {
    const OrderId maker = sell(kAlice, 100, k100);
    buy(kBob, 100, k102);  // was willing to pay 102, pays only 100
    expect_trade(1, maker, 100, k100);
}

TEST_F(Matching, PartialFillOfTheIncomingOrderRestsTheRemainder) {
    const OrderId maker = sell(kAlice, 30, k100);
    const OrderId taker = buy(kBob, 100, k100);
    ASSERT_EQ(types(), (Types{Accepted, Trade, Rested}));
    const Event& t = events[1];
    EXPECT_EQ(t.order_id, maker);
    EXPECT_EQ(t.other_id, taker);
    EXPECT_EQ(t.owner, kAlice);
    EXPECT_EQ(t.other_owner, kBob);
    EXPECT_EQ(t.side, Side::Sell);  // the maker's side
    EXPECT_EQ(t.leaves, 0U);
    EXPECT_EQ(t.other_leaves, 70U);
    EXPECT_EQ(events[2].qty, 70U);
    EXPECT_EQ(bbo(), (Bbo{k100, 0, 70, 0}));
}

TEST_F(Matching, PartialFillOfTheRestingOrderKeepsItsPlaceInTheQueue) {
    const OrderId first = sell(kAlice, 100, k100);
    sell(kBob, 100, k100);
    buy(kCarol, 40, k100);
    EXPECT_EQ(events[1].leaves, 60U);
    buy(kCarol, 60, k100);
    expect_trade(1, first, 60, k100);  // still first in line
}

TEST_F(Matching, TradingStopsAtTheLimitPrice) {
    sell(kAlice, 100, k100);
    sell(kAlice, 100, k102);
    buy(kBob, 200, k101);
    EXPECT_EQ(types(), (Types{Accepted, Trade, Rested}));
    EXPECT_EQ(bbo(), (Bbo{k101, k102, 100, 100}));
}

TEST_F(Matching, SymbolsHaveSeparateBooks) {
    sell(kAlice, 100, k100);
    Command c;
    c.symbol = 1;
    c.owner = kBob;
    c.qty = 100;
    c.price = k100;
    run(c);
    EXPECT_EQ(types(), (Types{Accepted, Rested}));  // no trade with symbol 0
    EXPECT_EQ(engine.book(1).bbo().bid_qty, 100U);
    EXPECT_EQ(bbo().bid_qty, 0U);
}

// ------------------------------------------------------------------ order types

TEST_F(Matching, IocTradesWhatItCanAndCancelsTheRest) {
    sell(kAlice, 30, k100);
    buy(kBob, 100, k100, OrdType::Ioc);
    ASSERT_EQ(types(), (Types{Accepted, Trade, Canceled}));
    EXPECT_EQ(events[2].reason, Reason::IocRemainder);
    EXPECT_EQ(events[2].qty, 70U);
    EXPECT_EQ(events[2].on_book, 0);
    EXPECT_EQ(engine.pool().live(), 0U);
}

TEST_F(Matching, IocWithNothingToHitIsAcceptedThenCancelled) {
    buy(kBob, 100, k100, OrdType::Ioc);
    EXPECT_EQ(types(), (Types{Accepted, Canceled}));
    EXPECT_EQ(engine.pool().live(), 0U);
}

TEST_F(Matching, FokFillsCompletelyAcrossLevels) {
    sell(kAlice, 60, k100);
    sell(kAlice, 60, k101);
    buy(kBob, 120, k101, OrdType::Fok);
    EXPECT_EQ(types(), (Types{Accepted, Trade, Trade}));
    EXPECT_EQ(engine.pool().live(), 0U);
}

TEST_F(Matching, FokOneShareShortDoesNothing) {
    sell(kAlice, 60, k100);
    sell(kAlice, 60, k102);  // enough shares, but beyond the limit
    const auto before = engine.state_hash();
    buy(kBob, 61, k101, OrdType::Fok);
    expect_rejected(Reason::NoLiquidity);
    EXPECT_EQ(engine.state_hash(), before);
}

TEST_F(Matching, FokCannotCountOnReachingPastItsOwnOrder) {
    sell(kAlice, 50, k100);
    sell(kBob, 50, k100);  // Bob's own order blocks the queue
    sell(kAlice, 50, k100);
    buy(kBob, 100, k100, OrdType::Fok);
    expect_rejected(Reason::NoLiquidity);  // 150 on offer, 50 reachable
    buy(kBob, 50, k100, OrdType::Fok);
    EXPECT_EQ(types(), (Types{Accepted, Trade}));  // fills before reaching it
}

TEST_F(Matching, PostOnlyIsRejectedIfItWouldTrade) {
    sell(kAlice, 100, k101);
    buy(kBob, 100, k101, OrdType::PostOnly);
    expect_rejected(Reason::WouldCross);
    buy(kBob, 100, k100, OrdType::PostOnly);
    EXPECT_EQ(types(), (Types{Accepted, Rested}));
    sell(kCarol, 100, k100, OrdType::PostOnly);
    expect_rejected(Reason::WouldCross);
}

TEST_F(Matching, MarketOrderTakesAnyPriceAndNeverRests) {
    sell(kAlice, 10, k100);
    sell(kAlice, 10, kMaxPrice);  // $200,000 a share, still taken
    buy(kBob, 30, 0, OrdType::Market);
    ASSERT_EQ(types(), (Types{Accepted, Trade, Trade, Canceled}));
    EXPECT_EQ(events[3].qty, 10U);
    EXPECT_EQ(events[3].reason, Reason::IocRemainder);

    buy(kAlice, 10, kPennyTick);  // the lowest possible bid
    sell(kBob, 10, 0, OrdType::Market);
    expect_trade(1, events[1].order_id, 10, kPennyTick);
}

// ------------------------------------------------------------------- self-trade

TEST_F(Matching, SelfTradeCancelsTheIncomingRemainder) {
    const OrderId others = sell(kAlice, 40, k100);
    const OrderId mine = sell(kBob, 100, k100);
    buy(kBob, 100, k100);
    ASSERT_EQ(types(), (Types{Accepted, Trade, Canceled}));
    expect_trade(1, others, 40, k100);  // trades before that point stand
    EXPECT_EQ(events[2].reason, Reason::SelfTrade);
    EXPECT_EQ(events[2].qty, 60U);
    EXPECT_EQ(bbo(), (Bbo{0, k100, 0, 100}));  // Bob's resting order survives
    cancel(kBob, mine);
    EXPECT_EQ(events[0].qty, 100U);
}

// ----------------------------------------------------------------------- cancel

TEST_F(Matching, CancelRemovesARestingOrder) {
    const OrderId id = buy(kAlice, 100, k100);
    cancel(kAlice, id);
    ASSERT_EQ(types(), (Types{Canceled}));
    EXPECT_EQ(events[0].order_id, id);
    EXPECT_EQ(events[0].qty, 100U);
    EXPECT_EQ(events[0].on_book, 1);
    EXPECT_EQ(events[0].reason, Reason::UserRequest);
    EXPECT_EQ(bbo(), Bbo{});
    cancel(kAlice, id);
    expect_rejected(Reason::UnknownOrder);  // cannot cancel twice
}

TEST_F(Matching, OnlyTheOwnerMayTouchAnOrder) {
    const OrderId id = buy(kAlice, 100, k100);
    cancel(kBob, id);
    expect_rejected(Reason::UnknownOrder);  // does not even admit it exists
    replace(kBob, id, 50, k100);
    expect_rejected(Reason::UnknownOrder);
    EXPECT_EQ(bbo().bid_qty, 100U);
}

TEST_F(Matching, AnOldIdDoesNotReachTheOrderNowUsingItsSlot) {
    const OrderId old_id = buy(kAlice, 100, k100);
    cancel(kAlice, old_id);
    const OrderId new_id = buy(kAlice, 100, k100);
    ASSERT_EQ(static_cast<OrderIdx>(old_id), static_cast<OrderIdx>(new_id)) << "slot is reused";
    ASSERT_NE(old_id, new_id);
    cancel(kAlice, old_id);
    expect_rejected(Reason::UnknownOrder);
    EXPECT_EQ(engine.pool().live(), 1U);
}

TEST_F(Matching, MadeUpIdsAreRejected) {
    buy(kAlice, 100, k100);
    for (const OrderId id : {OrderId{0}, OrderId{1}, OrderId{1001}, OrderId{1} << 32, ~OrderId{0},
                             OrderId{0xFFFFFFFF}}) {
        cancel(kAlice, id);
        expect_rejected(Reason::UnknownOrder);
        cancel(0, id);  // empty slots have owner 0: must not match either
        expect_rejected(Reason::UnknownOrder);
    }
}

// ---------------------------------------------------------------------- replace

TEST_F(Matching, MakingAnOrderSmallerKeepsItsPriority) {
    const OrderId first = buy(kAlice, 100, k100);
    buy(kBob, 100, k100);
    EXPECT_EQ(replace(kAlice, first, 30, k100), first);  // same id
    ASSERT_EQ(types(), (Types{Reduced}));
    EXPECT_EQ(events[0].qty, 70U);     // removed
    EXPECT_EQ(events[0].leaves, 30U);  // remaining
    EXPECT_EQ(bbo().bid_qty, 130U);
    sell(kCarol, 10, k100);
    expect_trade(1, first, 10, k100);
}

TEST_F(Matching, ReplacingWithIdenticalValuesIsAHarmlessNoOp) {
    const OrderId id = buy(kAlice, 100, k100);
    const auto before = engine.state_hash();
    replace(kAlice, id, 100, k100);
    ASSERT_EQ(types(), (Types{Reduced}));
    EXPECT_EQ(events[0].qty, 0U);
    EXPECT_EQ(engine.state_hash(), before);
}

TEST_F(Matching, MakingAnOrderBiggerSendsItToTheBack) {
    const OrderId first = buy(kAlice, 100, k100);
    const OrderId second = buy(kBob, 100, k100);
    const OrderId reborn = replace(kAlice, first, 101, k100);
    ASSERT_EQ(types(), (Types{Replaced, Rested}));
    EXPECT_EQ(events[0].order_id, first);
    EXPECT_EQ(events[0].other_id, reborn);
    EXPECT_NE(reborn, first);
    sell(kCarol, 150, k100);
    expect_trade(1, second, 100, k100);
    expect_trade(2, reborn, 50, k100);
    cancel(kAlice, first);
    expect_rejected(Reason::UnknownOrder);  // the old id is dead
}

TEST_F(Matching, ChangingThePriceLosesPriorityEvenWhenSmaller) {
    const OrderId a = buy(kAlice, 100, k100);
    const OrderId b = buy(kBob, 100, k99);
    const OrderId moved = replace(kAlice, a, 50, k99);
    sell(kCarol, 150, k99);
    expect_trade(1, b, 100, k99);
    expect_trade(2, moved, 50, k99);
}

TEST_F(Matching, AReplaceThatCrossesTradesImmediately) {
    const OrderId ask = sell(kBob, 60, k101);
    const OrderId bid = buy(kAlice, 100, k100);
    const OrderId moved = replace(kAlice, bid, 100, k102);
    ASSERT_EQ(types(), (Types{Replaced, Trade, Rested}));
    expect_trade(1, ask, 60, k101);
    EXPECT_EQ(events[1].other_id, moved);
    EXPECT_EQ(events[2].qty, 40U);
    EXPECT_EQ(bbo(), (Bbo{k102, 0, 40, 0}));
}

TEST_F(Matching, AReplaceIntoYourOwnOrderCancelsTheReplacedOne) {
    sell(kAlice, 60, k101);
    const OrderId bid = buy(kAlice, 100, k100);
    replace(kAlice, bid, 100, k101);
    ASSERT_EQ(types(), (Types{Replaced, Canceled}));
    EXPECT_EQ(events[1].reason, Reason::SelfTrade);
    EXPECT_EQ(events[1].on_book, 0);
    EXPECT_EQ(bbo(), (Bbo{0, k101, 0, 60}));
    EXPECT_EQ(engine.pool().live(), 1U);
}

TEST_F(Matching, AnInvalidReplaceLeavesTheOrderAlone) {
    const OrderId id = buy(kAlice, 100, k100);
    const auto before = engine.state_hash();
    replace(kAlice, id, 0, k100);
    expect_rejected(Reason::BadQty);
    replace(kAlice, id, kMaxOrderQty + 1, k100);
    expect_rejected(Reason::BadQty);
    for (const Price p : {0, -100, k100 + 1, kMaxPrice + 100}) {
        replace(kAlice, id, 100, p);
        expect_rejected(Reason::BadPrice);
    }
    EXPECT_EQ(engine.state_hash(), before);
}

// ------------------------------------------------------------------- validation

TEST_F(Matching, EveryValidationReason) {
    Command good;
    good.owner = kAlice;
    good.qty = 100;
    good.price = k100;
    const auto rejected_when = [&](auto&& spoil) {
        Command c = good;
        spoil(c);
        run(c);
        EXPECT_EQ(events.size(), 1U);
        EXPECT_EQ(events[0].type, EventType::Rejected);
        return events[0].reason;
    };
    EXPECT_EQ(rejected_when([](Command& c) { c.symbol = 2; }), Reason::BadSymbol);
    EXPECT_EQ(rejected_when([](Command& c) { c.qty = 0; }), Reason::BadQty);
    EXPECT_EQ(rejected_when([](Command& c) { c.qty = kMaxOrderQty + 1; }), Reason::BadQty);
    EXPECT_EQ(rejected_when([](Command& c) { c.price = 0; }), Reason::BadPrice);
    EXPECT_EQ(rejected_when([](Command& c) { c.price = -k100; }), Reason::BadPrice);
    EXPECT_EQ(rejected_when([](Command& c) { c.price = k100 + 1; }), Reason::BadPrice);
    EXPECT_EQ(rejected_when([](Command& c) { c.price = kMaxPrice + 100; }), Reason::BadPrice);
    // Enum values straight off the wire may be anything.
    EXPECT_EQ(rejected_when([](Command& c) { c.ord = static_cast<OrdType>(5); }), Reason::BadType);
    EXPECT_EQ(rejected_when([](Command& c) { c.side = static_cast<Side>(2); }), Reason::BadType);
    EXPECT_EQ(rejected_when([](Command& c) { c.type = static_cast<CmdType>(0); }), Reason::BadType);
    EXPECT_EQ(rejected_when([](Command& c) { c.type = static_cast<CmdType>(4); }), Reason::BadType);
    EXPECT_EQ(engine.pool().live(), 0U);

    good.qty = kMaxOrderQty;  // the limits themselves are allowed
    good.price = kMaxPrice;
    run(good);
    EXPECT_EQ(types(), (Types{Accepted, Rested}));
}

TEST_F(Matching, ARejectionEchoesTheCommand) {
    Command c;
    c.owner = kBob;
    c.symbol = 9;
    c.side = Side::Sell;
    c.qty = 7;
    c.price = k101;
    run(c);
    expect_rejected(Reason::BadSymbol);
    EXPECT_EQ(events[0].owner, kBob);
    EXPECT_EQ(events[0].symbol, 9);
    EXPECT_EQ(events[0].side, Side::Sell);
    EXPECT_EQ(events[0].qty, 7U);
    EXPECT_EQ(events[0].price, k101);
}

TEST(MatchingCapacity, AFullPoolRejectsNewOrdersUntilSpaceIsFreed) {
    MatchingEngine engine(1, 2);
    std::vector<Event> ev;
    const auto run = [&](const Command& c) {
        ev.clear();
        engine.process(c, [&](const Event& e) { ev.push_back(e); });
    };
    Command c;
    c.owner = kAlice;
    c.qty = 10;
    c.price = k100;
    run(c);
    const OrderId id = ev.at(0).order_id;
    run(c);
    const auto before = engine.state_hash();
    run(c);
    ASSERT_EQ(ev.size(), 1U);
    EXPECT_EQ(ev[0].reason, Reason::BookFull);

    // Even an order that would fully trade needs a slot while it matches.
    Command hit = c;
    hit.owner = kBob;
    hit.side = Side::Sell;
    run(hit);
    ASSERT_EQ(ev.size(), 1U);
    EXPECT_EQ(ev[0].reason, Reason::BookFull);
    EXPECT_EQ(engine.state_hash(), before);

    // A replace reuses its own slot, so it works on a full book.
    Command move = c;
    move.type = CmdType::Replace;
    move.order_id = id;
    move.price = k99;
    run(move);
    ASSERT_EQ(ev.size(), 2U);
    EXPECT_EQ(ev[1].type, EventType::Rested);

    Command drop;
    drop.type = CmdType::Cancel;
    drop.owner = kAlice;
    drop.order_id = ev[1].order_id;
    run(drop);
    run(hit);
    EXPECT_EQ(ev.back().type, EventType::Trade);
}

// ------------------------------------------------------------------- state hash

TEST(MatchingState, HashIsRepeatableAndNoticesEveryDifference) {
    Command a;
    a.owner = kAlice;
    a.qty = 100;
    a.price = k100;
    Command b = a;
    b.owner = kBob;
    const auto hash_of = [](std::vector<Command> commands) {
        MatchingEngine e(2, 16);
        for (const Command& c : commands) e.process(c, [](const Event&) {});
        return e.state_hash();
    };
    const auto base = hash_of({a, b});
    EXPECT_EQ(hash_of({a, b}), base);
    EXPECT_NE(hash_of({}), base);
    EXPECT_NE(hash_of({a}), base);
    EXPECT_NE(hash_of({b, a}), base) << "queue position";
    const auto changed = [&](auto&& edit) {
        Command c = b;
        edit(c);
        return hash_of({a, c});
    };
    EXPECT_NE(changed([](Command& c) { c.qty = 101; }), base);
    EXPECT_NE(changed([](Command& c) { c.price = k101; }), base);
    EXPECT_NE(changed([](Command& c) { c.owner = kCarol; }), base);
    EXPECT_NE(changed([](Command& c) { c.symbol = 1; }), base);
    EXPECT_NE(changed([](Command& c) { c.side = Side::Sell, c.price = k101; }), base);
}
}  // namespace
