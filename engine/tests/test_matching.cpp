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
    // Shows only `display` shares of `qty` at a time.
    OrderId iceberg(OwnerId who, Side side, Qty qty, Qty display, Price price) {
        Command c;
        c.owner = who;
        c.side = side;
        c.qty = qty;
        c.display = display;
        c.price = price;
        run(c);
        return events[0].type == EventType::Accepted ? events[0].order_id : 0;
    }
    void start_auction(OwnerId who = kOperator) { operate(CmdType::StartAuction, who); }
    void uncross(OwnerId who = kOperator) { operate(CmdType::Uncross, who); }
    void operate(CmdType type, OwnerId who) {
        Command c;
        c.type = type;
        c.owner = who;
        run(c);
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
    // The iceberg `old_id` shows its next part. Returns the new id.
    OrderId expect_replenished(std::size_t i, OrderId old_id, Qty visible, Qty total) const {
        EXPECT_LT(i, events.size());
        if (i >= events.size()) return 0;
        const Event& e = events[i];
        EXPECT_EQ(e.type, Replenished);
        EXPECT_EQ(e.order_id, old_id);
        EXPECT_NE(e.other_id, old_id);
        EXPECT_EQ(e.qty, visible);
        EXPECT_EQ(e.leaves, total);
        return e.other_id;
    }
    void expect_uncrossed(Price price, Qty qty) const {
        ASSERT_FALSE(events.empty());
        EXPECT_EQ(events.back().type, Uncrossed);
        EXPECT_EQ(events.back().price, price);
        EXPECT_EQ(events.back().qty, qty);
        EXPECT_FALSE(engine.in_auction(0));
        EXPECT_TRUE(!bbo().two_sided() || bbo().bid < bbo().ask) << "still crossed";
    }
    void expect_rejected(Reason why) const {
        ASSERT_EQ(events.size(), 1U);
        EXPECT_EQ(events[0].type, EventType::Rejected);
        EXPECT_EQ(events[0].reason, why);
    }
    Bbo bbo() const { return engine.book(0).bbo(); }

    static constexpr auto Accepted = EventType::Accepted, Trade = EventType::Trade,
                          Rested = EventType::Rested, Canceled = EventType::Canceled,
                          Reduced = EventType::Reduced, Replaced = EventType::Replaced,
                          Replenished = EventType::Replenished, Uncrossed = EventType::Uncrossed;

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

// --------------------------------------------------------------------- icebergs

TEST_F(Matching, AnIcebergShowsOnlyItsTip) {
    iceberg(kAlice, Side::Sell, 1000, 100, k100);
    ASSERT_EQ(types(), (Types{Accepted, Rested}));
    EXPECT_EQ(events[0].qty, 1000U);
    EXPECT_EQ(events[1].qty, 100U);      // what the public sees
    EXPECT_EQ(events[1].leaves, 1000U);  // what the owner has
    EXPECT_EQ(bbo().ask_qty, 100U);
}

TEST_F(Matching, AUsedUpTipIsReplacedByTheNextOne) {
    const OrderId id = iceberg(kAlice, Side::Sell, 250, 100, k100);
    buy(kBob, 60, k100);
    ASSERT_EQ(types(), (Types{Accepted, Trade}));
    EXPECT_EQ(events[1].leaves, 40U);  // the tip is not refilled before it is empty
    buy(kBob, 40, k100);
    ASSERT_EQ(types(), (Types{Accepted, Trade, Replenished}));
    EXPECT_EQ(events[1].leaves, 0U);
    const OrderId second = expect_replenished(2, id, 100, 150);
    buy(kBob, 100, k100);
    const OrderId last = expect_replenished(2, second, 50, 50);
    buy(kBob, 50, k100);
    ASSERT_EQ(types(), (Types{Accepted, Trade}));  // nothing hidden is left
    expect_trade(1, last, 50, k100);
    EXPECT_EQ(engine.pool().live(), 0U);
    cancel(kAlice, id);
    expect_rejected(Reason::UnknownOrder);
}

TEST_F(Matching, HiddenSharesTradeAfterEverythingVisibleAtTheSamePrice) {
    const OrderId ice = iceberg(kAlice, Side::Sell, 200, 100, k100);
    const OrderId plain = sell(kBob, 100, k100);
    const OrderId worse = sell(kBob, 100, k101);
    buy(kCarol, 400, k101);
    ASSERT_EQ(types(), (Types{Accepted, Trade, Replenished, Trade, Trade, Trade}));
    expect_trade(1, ice, 100, k100);
    const OrderId second = expect_replenished(2, ice, 100, 100);
    expect_trade(3, plain, 100, k100);   // the new tip went behind it
    expect_trade(4, second, 100, k100);  // but a hidden share beats a worse price
    expect_trade(5, worse, 100, k101);
}

TEST_F(Matching, AnIncomingIcebergTradesWithItsFullSizeFirst) {
    const OrderId ask = sell(kBob, 300, k100);
    iceberg(kAlice, Side::Buy, 1000, 200, k100);
    ASSERT_EQ(types(), (Types{Accepted, Trade, Rested}));
    expect_trade(1, ask, 300, k100);
    EXPECT_EQ(events[1].other_leaves, 700U);
    EXPECT_EQ(events[2].qty, 200U);
    EXPECT_EQ(events[2].leaves, 700U);
}

TEST_F(Matching, AnIcebergRemainderSmallerThanTheTipIsShownCompletely) {
    sell(kBob, 950, k100);
    const OrderId id = iceberg(kAlice, Side::Buy, 1000, 200, k100);
    EXPECT_EQ(events[2].qty, 50U);
    EXPECT_EQ(events[2].leaves, 50U);
    sell(kBob, 50, k100);
    EXPECT_EQ(types(), (Types{Accepted, Trade}));
    expect_trade(1, id, 50, k100);
}

TEST_F(Matching, DisplayRules) {
    iceberg(kAlice, Side::Buy, 100, 100, k100);  // shows everything: a plain order
    EXPECT_EQ(events[1].qty, 100U);
    EXPECT_EQ(events[1].leaves, 100U);
    iceberg(kAlice, Side::Buy, 100, 500, k100);
    EXPECT_EQ(events[1].qty, 100U);
    for (const OrdType t : {OrdType::Ioc, OrdType::Fok, OrdType::PostOnly, OrdType::Market}) {
        Command c;
        c.owner = kAlice;
        c.qty = 100;
        c.price = k99;
        c.ord = t;
        c.display = 10;
        run(c);
        expect_rejected(Reason::BadDisplay);
    }
    iceberg(kAlice, Side::Buy, 10 * kMaxIcebergTips, 10, k99);
    EXPECT_EQ(types(), (Types{Accepted, Rested}));
    iceberg(kAlice, Side::Buy, 10 * kMaxIcebergTips + 1, 10, k99);  // too many tiny parts
    expect_rejected(Reason::BadDisplay);
}

TEST_F(Matching, FokCountsHiddenShares) {
    iceberg(kAlice, Side::Sell, 500, 100, k100);
    buy(kBob, 501, k100, OrdType::Fok);
    expect_rejected(Reason::NoLiquidity);
    buy(kBob, 500, k100, OrdType::Fok);
    EXPECT_EQ(events[0].type, Accepted);
    EXPECT_EQ(events.back().type, Trade);
    EXPECT_EQ(engine.pool().live(), 0U);
}

TEST_F(Matching, FokCannotReachHiddenSharesBehindItsOwnOrder) {
    iceberg(kAlice, Side::Sell, 500, 100, k100);
    const OrderId own = sell(kBob, 10, k100);
    // The first tip trades, the next one lines up behind Bob's own order.
    buy(kBob, 101, k100, OrdType::Fok);
    expect_rejected(Reason::NoLiquidity);
    cancel(kBob, own);
    sell(kBob, 10, k101);  // at a worse price it is not in the way
    buy(kBob, 500, k101, OrdType::Fok);
    EXPECT_EQ(events[0].type, Accepted);
}

TEST_F(Matching, CancellingAnIcebergReportsHiddenSharesToo) {
    const OrderId id = iceberg(kAlice, Side::Sell, 1000, 100, k100);
    buy(kBob, 30, k100);
    cancel(kAlice, id);
    ASSERT_EQ(types(), (Types{Canceled}));
    EXPECT_EQ(events[0].qty, 970U);
    EXPECT_EQ(engine.pool().live(), 0U);
}

TEST_F(Matching, ASmallerIcebergGivesUpHiddenSharesFirst) {
    const OrderId id = iceberg(kAlice, Side::Sell, 1000, 100, k100);
    sell(kBob, 100, k100);
    EXPECT_EQ(replace(kAlice, id, 300, k100), id);
    ASSERT_EQ(types(), (Types{Reduced}));
    EXPECT_EQ(events[0].qty, 0U);  // the public sees no change
    EXPECT_EQ(events[0].leaves, 300U);
    EXPECT_EQ(bbo().ask_qty, 200U);
    EXPECT_EQ(replace(kAlice, id, 40, k100), id);  // less than the tip
    ASSERT_EQ(types(), (Types{Reduced}));
    EXPECT_EQ(events[0].qty, 60U);
    EXPECT_EQ(events[0].leaves, 40U);
    EXPECT_EQ(bbo().ask_qty, 140U);
    buy(kCarol, 40, k100);
    ASSERT_EQ(types(), (Types{Accepted, Trade}));  // nothing hidden any more
    expect_trade(1, id, 40, k100);                 // and it kept its place in the queue
}

TEST_F(Matching, ABiggerOrMovedIcebergKeepsItsTipSizeButLosesItsPlace) {
    const OrderId id = iceberg(kAlice, Side::Sell, 200, 100, k100);
    const OrderId other = sell(kBob, 100, k100);
    const OrderId bigger = replace(kAlice, id, 900, k100);
    ASSERT_EQ(types(), (Types{Replaced, Rested}));
    EXPECT_EQ(events[0].leaves, 900U);
    EXPECT_EQ(events[1].qty, 100U);
    EXPECT_EQ(events[1].leaves, 900U);
    replace(kAlice, bigger, 100 * kMaxIcebergTips + 1, k100);
    expect_rejected(Reason::BadDisplay);
    buy(kCarol, 100, k100);
    expect_trade(1, other, 100, k100);
    // A replace that crosses trades with the full size, like a new order.
    buy(kCarol, 500, k99);
    replace(kAlice, bigger, 900, k99);
    ASSERT_EQ(types(), (Types{Replaced, Trade, Rested}));
    EXPECT_EQ(events[1].qty, 500U);
    EXPECT_EQ(events[2].qty, 100U);
    EXPECT_EQ(events[2].leaves, 400U);
}

TEST_F(Matching, ASlotUsedByAnIcebergIsCleanForTheNextOrder) {
    const OrderId ice = iceberg(kAlice, Side::Sell, 1000, 100, k100);
    cancel(kAlice, ice);
    const OrderId plain = sell(kAlice, 100, k100);
    ASSERT_EQ(static_cast<OrderIdx>(ice), static_cast<OrderIdx>(plain)) << "slot is reused";
    buy(kBob, 100, k100);
    EXPECT_EQ(types(), (Types{Accepted, Trade}));
    EXPECT_EQ(engine.pool().live(), 0U);
}

// --------------------------------------------------------------------- auctions

TEST_F(Matching, DuringAnAuctionOrdersOnlyCollect) {
    const OrderId early = sell(kAlice, 50, k100);
    start_auction();
    ASSERT_EQ(types(), (Types{EventType::AuctionStarted}));
    EXPECT_TRUE(engine.in_auction(0));
    EXPECT_FALSE(engine.in_auction(1));  // other stocks are not affected
    const OrderId bid = buy(kBob, 100, k102);
    ASSERT_EQ(types(), (Types{Accepted, Rested}));
    EXPECT_EQ(bbo(), (Bbo{k102, k100, 100, 50}));  // crossed, and that is fine
    replace(kBob, bid, 200, k101);
    EXPECT_EQ(types(), (Types{Replaced, Rested}));
    cancel(kAlice, early);
    EXPECT_EQ(types(), (Types{Canceled}));
}

TEST_F(Matching, AnAuctionTakesOnlyLimitOrders) {
    start_auction();
    for (const OrdType t : {OrdType::Ioc, OrdType::Fok, OrdType::PostOnly, OrdType::Market}) {
        buy(kAlice, 100, k100, t);
        expect_rejected(Reason::AuctionOnly);
    }
    iceberg(kAlice, Side::Buy, 100, 10, k100);
    EXPECT_EQ(types(), (Types{Accepted, Rested}));
}

TEST_F(Matching, OnlyTheOperatorRunsAuctionsAndOnlyInOrder) {
    start_auction(kAlice);
    expect_rejected(Reason::NotAllowed);
    uncross();  // none is running
    expect_rejected(Reason::NotAllowed);
    start_auction();
    start_auction();
    expect_rejected(Reason::NotAllowed);
    uncross(kAlice);
    expect_rejected(Reason::NotAllowed);
    EXPECT_TRUE(engine.in_auction(0));
    uncross();
    ASSERT_EQ(types(), (Types{Uncrossed}));
    expect_uncrossed(0, 0);  // an empty auction is allowed
    Command c;
    c.type = CmdType::StartAuction;
    c.symbol = 2;
    run(c);
    expect_rejected(Reason::BadSymbol);
}

TEST_F(Matching, EveryoneInAnAuctionTradesAtOnePrice) {
    start_auction();
    const OrderId b1 = buy(kAlice, 100, k102);
    const OrderId b2 = buy(kBob, 100, k101);
    const OrderId s1 = sell(kCarol, 150, k99);
    uncross();  // 150 shares trade at every price from 99 to 101: take the middle
    ASSERT_EQ(types(), (Types{Trade, Trade, Uncrossed}));
    expect_trade(0, s1, 100, k100);
    const Event& t = events[0];
    EXPECT_EQ(t.auction, 1);
    EXPECT_EQ(t.side, Side::Sell);  // order_id is always the seller
    EXPECT_EQ(t.owner, kCarol);
    EXPECT_EQ(t.other_id, b1);
    EXPECT_EQ(t.other_owner, kAlice);
    EXPECT_EQ(t.leaves, 50U);
    EXPECT_EQ(t.other_leaves, 0U);
    expect_trade(1, s1, 50, k100);
    EXPECT_EQ(events[1].other_id, b2);
    EXPECT_EQ(events[1].leaves, 0U);
    EXPECT_EQ(events[1].other_leaves, 50U);
    expect_uncrossed(k100, 150);
    EXPECT_EQ(bbo(), (Bbo{k101, 0, 50, 0}));  // the rest stays for normal trading
    sell(kCarol, 50, k101);
    EXPECT_EQ(types(), (Types{Accepted, Trade}));
    EXPECT_EQ(events[1].auction, 0);
}

TEST_F(Matching, TheAuctionPriceMaximisesVolume) {
    start_auction();
    buy(kAlice, 100, k102);
    buy(kAlice, 300, k100);
    sell(kBob, 100, k99);
    sell(kBob, 200, k100);
    uncross();  // at 99 or 101 only 100 shares could trade
    expect_uncrossed(k100, 300);
}

// From here on 100 shares can trade at every price from 99 to 102.
TEST_F(Matching, ThenItLeavesTheFewestSharesOver) {
    start_auction();
    buy(kAlice, 100, k102);
    sell(kBob, 100, k99);
    buy(kAlice, 50, k100);  // at 99 or 100 these 50 shares would be left over
    uncross();
    expect_uncrossed(k101, 100);  // the middle of 101..102, rounded down to a cent
}

TEST_F(Matching, ThenItTakesTheMiddleOfTheEqualPrices) {
    start_auction();
    buy(kAlice, 100, k102);
    sell(kBob, 100, k99);
    uncross();
    expect_uncrossed(k100, 100);  // the middle of 99..102 is 100.50; round down
}

TEST_F(Matching, WhenSomeoneIsLeftOverAtEveryPriceTheSmallerSideDecides) {
    struct Case {
        Qty sellers;  // resting at 101, against 50 buyers resting at 100
        Price price;
    };
    for (const Case& k : {Case{60, k99},     // 50 buyers over is less: middle of 99..100
                          Case{40, k101},    // 40 sellers over is less: middle of 101..102
                          Case{50, k100}}) { // equal: middle of 99..102
        engine = MatchingEngine(2, 1000);
        start_auction();
        buy(kAlice, 100, k102);
        sell(kBob, 100, k99);
        buy(kAlice, 50, k100);
        sell(kBob, k.sellers, k101);
        uncross();
        expect_uncrossed(k.price, 100);
        EXPECT_EQ(bbo(), (Bbo{k100, k101, 50, k.sellers}));
    }
}

TEST_F(Matching, AuctionsGiveIcebergsTheirHiddenShares) {
    start_auction();
    const OrderId ice = iceberg(kAlice, Side::Sell, 300, 100, k100);
    const OrderId plain = sell(kBob, 100, k100);
    const OrderId bid = buy(kCarol, 350, k100);
    uncross();
    ASSERT_EQ(types(), (Types{Trade, Replenished, Trade, Trade, Replenished, Trade, Uncrossed}));
    expect_trade(0, ice, 100, k100);
    const OrderId second = expect_replenished(1, ice, 100, 200);
    expect_trade(2, plain, 100, k100);  // visible before hidden, as in normal trading
    expect_trade(3, second, 100, k100);
    const OrderId third = expect_replenished(4, second, 100, 100);
    expect_trade(5, third, 50, k100);
    EXPECT_EQ(events[5].other_id, bid);
    expect_uncrossed(k100, 350);
    EXPECT_EQ(bbo().ask_qty, 50U);
}

TEST_F(Matching, WhenTwoTipsRunOutTogetherTheSellerIsReplenishedFirst) {
    start_auction();
    const OrderId ask = iceberg(kAlice, Side::Sell, 20, 10, k100);
    const OrderId bid = iceberg(kBob, Side::Buy, 20, 10, k100);
    uncross();
    ASSERT_EQ(types(), (Types{Trade, Replenished, Replenished, Trade, Uncrossed}));
    expect_replenished(1, ask, 10, 10);
    EXPECT_EQ(events[1].side, Side::Sell);
    expect_replenished(2, bid, 10, 10);
    EXPECT_EQ(events[2].side, Side::Buy);
}

TEST_F(Matching, AnAuctionMayTradeTwoOrdersOfTheSameOwner) {
    start_auction();
    const OrderId ask = sell(kAlice, 100, k100);
    buy(kAlice, 100, k100);
    uncross();
    ASSERT_EQ(types(), (Types{Trade, Uncrossed}));  // or the book would stay crossed
    expect_trade(0, ask, 100, k100);
    EXPECT_EQ(engine.pool().live(), 0U);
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
    EXPECT_EQ(rejected_when([](Command& c) { c.type = static_cast<CmdType>(6); }), Reason::BadType);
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

    // Shares and settings that no public feed shows count too.
    const auto ice = [&](Qty qty, Qty display) {
        return changed([&](Command& c) { c.qty = qty, c.display = display; });
    };
    EXPECT_NE(ice(200, 100), base);
    EXPECT_NE(ice(300, 100), ice(200, 100));
    Command start;
    start.type = CmdType::StartAuction;
    start.owner = kOperator;
    Command stop = start;
    stop.type = CmdType::Uncross;
    EXPECT_NE(hash_of({a, b, start}), base);
    EXPECT_EQ(hash_of({a, b, start, stop}), base);
    // Two icebergs that look alike and have the same total, but will show
    // different amounts later: only the tip size differs.
    const auto shrunk = [&](Qty display) {
        Command i = a, hit = a;
        i.qty = 500;
        i.display = display;
        hit.owner = kBob;
        hit.side = Side::Sell;
        hit.qty = 480;
        MatchingEngine e(1, 16);
        OrderId id = 0;
        e.process(hit, [](const Event&) {});
        e.process(i, [&](const Event& ev) {
            if (ev.type == EventType::Rested) id = ev.order_id;
        });
        EXPECT_NE(id, 0U);
        return e.state_hash();
    };
    EXPECT_NE(shrunk(100), shrunk(200));
}
}  // namespace
