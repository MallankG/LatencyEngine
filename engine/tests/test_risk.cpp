// Risk limits, one test per rule, and the properties every quote must have.
#include <gtest/gtest.h>

#include <random>

#include "le/trading/risk.hpp"
#include "le/trading/strategy.hpp"

namespace {
using namespace le;

constexpr Price kRef = 1'500'000;
constexpr double kTicksPerSecond = 1000;  // a slow pretend clock keeps the numbers small

RiskLimits loose() {
    RiskLimits l;
    l.max_order_qty = 500;
    l.max_position = 1000;
    l.collar = 1000;
    l.messages_per_second = 1000;  // = one per tick
    l.burst = 1000;
    return l;
}

TEST(Risk, OrderQty) {
    RiskGate r(loose(), kTicksPerSecond);
    EXPECT_EQ(r.approve(Side::Buy, 500, kRef, kRef, 1), RiskResult::Ok);
    EXPECT_EQ(r.approve(Side::Buy, 501, kRef, kRef, 1), RiskResult::OrderQty);
    EXPECT_EQ(r.approve(Side::Buy, 0, kRef, kRef, 1), RiskResult::OrderQty);
}

TEST(Risk, PositionCountsOpenOrdersOfTheSameSide) {
    RiskGate r(loose(), kTicksPerSecond);
    EXPECT_EQ(r.approve(Side::Buy, 500, kRef, kRef, 1), RiskResult::Ok);
    EXPECT_EQ(r.approve(Side::Buy, 500, kRef, kRef, 1), RiskResult::Ok);
    EXPECT_EQ(r.approve(Side::Buy, 1, kRef, kRef, 1), RiskResult::Position);
    // Open buys do not make room for sells beyond the limit, nor use it up.
    EXPECT_EQ(r.approve(Side::Sell, 500, kRef, kRef, 1), RiskResult::Ok);
    EXPECT_EQ(r.approve(Side::Sell, 500, kRef, kRef, 1), RiskResult::Ok);
    EXPECT_EQ(r.approve(Side::Sell, 1, kRef, kRef, 1), RiskResult::Position);
}

TEST(Risk, FillsMoveSharesFromOpenToPosition) {
    RiskGate r(loose(), kTicksPerSecond);
    ASSERT_EQ(r.approve(Side::Buy, 500, kRef, kRef, 1), RiskResult::Ok);
    r.on_fill(Side::Buy, 300);
    EXPECT_EQ(r.position(), 300);
    EXPECT_EQ(r.open(Side::Buy), 200);
    r.release(Side::Buy, 200);  // the rest is cancelled
    EXPECT_EQ(r.open(Side::Buy), 0);
    // Long 300: 700 more to buy, but 1300 to sell (down to -1000).
    EXPECT_EQ(r.approve(Side::Buy, 500, kRef, kRef, 1), RiskResult::Ok);
    EXPECT_EQ(r.approve(Side::Buy, 201, kRef, kRef, 1), RiskResult::Position);
    EXPECT_EQ(r.approve(Side::Buy, 200, kRef, kRef, 1), RiskResult::Ok);
    EXPECT_EQ(r.approve(Side::Sell, 500, kRef, kRef, 1), RiskResult::Ok);
    EXPECT_EQ(r.approve(Side::Sell, 500, kRef, kRef, 1), RiskResult::Ok);
    EXPECT_EQ(r.approve(Side::Sell, 301, kRef, kRef, 1), RiskResult::Position);
    EXPECT_EQ(r.approve(Side::Sell, 300, kRef, kRef, 1), RiskResult::Ok);
    r.on_fill(Side::Sell, 500);
    EXPECT_EQ(r.position(), -200);
}

TEST(Risk, PriceCollar) {
    RiskGate r(loose(), kTicksPerSecond);
    EXPECT_EQ(r.approve(Side::Buy, 1, kRef + 1000, kRef, 1), RiskResult::Ok);
    EXPECT_EQ(r.approve(Side::Buy, 1, kRef - 1000, kRef, 1), RiskResult::Ok);
    EXPECT_EQ(r.approve(Side::Buy, 1, kRef + 1001, kRef, 1), RiskResult::PriceCollar);
    EXPECT_EQ(r.approve(Side::Sell, 1, kRef - 1001, kRef, 1), RiskResult::PriceCollar);
    EXPECT_EQ(r.approve(Side::Sell, 1, 100, 0, 1), RiskResult::PriceCollar);  // no reference yet
}

TEST(Risk, RateLimitAllowsABurstThenRefills) {
    RiskLimits l = loose();
    l.messages_per_second = 100;  // one per 10 ticks
    l.burst = 3;
    RiskGate r(l, kTicksPerSecond);
    const auto ask = [&](std::uint64_t now) { return r.approve(Side::Buy, 1, kRef, kRef, now); };
    for (int i = 0; i < 3; ++i) EXPECT_EQ(ask(1000), RiskResult::Ok);
    EXPECT_EQ(ask(1000), RiskResult::RateLimit);
    EXPECT_EQ(ask(1009), RiskResult::RateLimit);
    EXPECT_EQ(ask(1010), RiskResult::Ok);  // one token came back
    EXPECT_EQ(ask(1010), RiskResult::RateLimit);
    for (int i = 0; i < 3; ++i) EXPECT_EQ(ask(9000), RiskResult::Ok);  // refills to the burst only
    EXPECT_EQ(ask(9000), RiskResult::RateLimit);
    EXPECT_EQ(r.open(Side::Buy), 7);  // refused orders reserve nothing
}

TEST(Risk, OrdersRefusedForOtherReasonsUseNoTokens) {
    RiskLimits l = loose();
    l.messages_per_second = 1;
    l.burst = 1;
    RiskGate r(l, kTicksPerSecond);
    for (int i = 0; i < 10; ++i) EXPECT_EQ(r.approve(Side::Buy, 501, kRef, kRef, 5), RiskResult::OrderQty);
    EXPECT_EQ(r.approve(Side::Buy, 1, kRef, kRef, 5), RiskResult::Ok);
}

TEST(Risk, KillSwitch) {
    RiskGate r(loose(), kTicksPerSecond);
    ASSERT_EQ(r.approve(Side::Buy, 1, kRef, kRef, 1), RiskResult::Ok);
    r.kill();
    EXPECT_TRUE(r.killed());
    EXPECT_EQ(r.approve(Side::Buy, 1, kRef, kRef, 1), RiskResult::KillSwitch);
    EXPECT_STREQ(risk_name(RiskResult::KillSwitch), "kill switch");
}

// Whatever happens to approved orders, the position can not pass the limit.
TEST(Risk, RandomFillsNeverBreakThePositionLimit) {
    RiskGate r(loose(), kTicksPerSecond);
    std::mt19937 rng(3);
    std::int64_t open[2] = {0, 0};
    for (std::uint64_t t = 1; t < 200'000; ++t) {
        const Side s = rng() % 2 ? Side::Buy : Side::Sell;
        auto& o = open[index_of(s)];
        const Qty q = 1 + static_cast<Qty>(rng() % 500);
        if (rng() % 2) {
            if (r.approve(s, q, kRef, kRef, t) == RiskResult::Ok) o += q;
        } else if (o >= q) {
            if (rng() % 4) r.on_fill(s, q);
            else r.release(s, q);
            o -= q;
        }
        ASSERT_LE(std::abs(r.position()), 1000);
        ASSERT_EQ(r.open(s), o);
    }
}

// ---------------- strategy ----------------

Bbo bbo(Price bid, std::uint64_t bid_qty, Price ask, std::uint64_t ask_qty) {
    return Bbo{.bid = bid, .ask = ask, .bid_qty = bid_qty, .ask_qty = ask_qty};
}

TEST(Strategy, Microprice) {
    EXPECT_EQ(microprice(bbo(1'000'000, 100, 1'000'200, 100)), 1'000'100);
    EXPECT_EQ(microprice(bbo(1'000'000, 900, 1'000'200, 100)), 1'000'180);  // buyers push it up
    EXPECT_EQ(microprice(bbo(1'000'000, 100, 1'000'200, 900)), 1'000'020);
    // Sizes and prices whose plain product would not fit in 64 bits.
    EXPECT_NEAR(static_cast<double>(microprice(bbo(100, 1ULL << 60, kMaxPrice, 1ULL << 60))),
                kMaxPrice / 2.0, 200.0);
}

TEST(Strategy, RoundingToPennies) {
    EXPECT_EQ(floor_to_penny(199), 100);
    EXPECT_EQ(floor_to_penny(200), 200);
    EXPECT_EQ(ceil_to_penny(201), 300);
    EXPECT_EQ(ceil_to_penny(200), 200);
    EXPECT_EQ(floor_to_penny(-1), -100);
    EXPECT_EQ(ceil_to_penny(-199), -100);
}

TEST(Strategy, SimpleCase) {
    const MakerParams p{.quote_qty = 100, .half_spread = 200, .skew_per_100 = 50, .max_position = 1000};
    const Bbo b = bbo(1'499'500, 300, 1'500'500, 300);
    EXPECT_EQ(make_quotes(b, 0, p), (Quotes{1'499'800, 1'500'200, 100, 100}));
    // Long 200 shares: everything moves down one cent.
    EXPECT_EQ(make_quotes(b, 200, p), (Quotes{1'499'700, 1'500'100, 100, 100}));
    EXPECT_EQ(make_quotes(b, -200, p), (Quotes{1'499'900, 1'500'300, 100, 100}));
}

TEST(Strategy, NoQuotesWithoutAGoodMarket) {
    const MakerParams p;
    EXPECT_EQ(make_quotes(Bbo{}, 0, p), Quotes{});
    EXPECT_EQ(make_quotes(bbo(100, 5, 0, 0), 0, p), Quotes{});
    EXPECT_EQ(make_quotes(bbo(1000, 5, 1000, 5), 0, p), Quotes{});  // locked
    EXPECT_EQ(make_quotes(bbo(1100, 5, 1000, 5), 0, p), Quotes{});  // crossed
}

TEST(Strategy, PositionLimitShrinksTheQuote) {
    const MakerParams p{.quote_qty = 100, .half_spread = 200, .skew_per_100 = 0, .max_position = 1000};
    const Bbo b = bbo(1'499'500, 300, 1'500'500, 300);
    EXPECT_EQ(make_quotes(b, 950, p).bid_qty, 50U);
    EXPECT_EQ(make_quotes(b, 1000, p).bid_qty, 0U);
    EXPECT_EQ(make_quotes(b, 1200, p).bid_qty, 0U);
    EXPECT_EQ(make_quotes(b, 1000, p).ask_qty, 100U);
    EXPECT_EQ(make_quotes(b, -1000, p).ask_qty, 0U);
}

TEST(Strategy, PropertiesOnRandomMarkets) {
    std::mt19937_64 rng(4);
    for (int i = 0; i < 200'000; ++i) {
        MakerParams p;
        p.half_spread = static_cast<Price>(rng() % 1000);
        p.skew_per_100 = static_cast<Price>(rng() % 200);
        const auto bid = static_cast<Price>(1 + rng() % (i % 2 ? 5'000 : 1'999'000'000));
        const Bbo b = bbo(bid, 1 + rng() % 10'000, bid + 1 + static_cast<Price>(rng() % 5000),
                          1 + rng() % 10'000);
        const std::int64_t pos = static_cast<std::int64_t>(rng() % 2401) - 1200;
        const Quotes q = make_quotes(b, pos, p);
        const auto fair = microprice(b);
        ASSERT_GE(fair, b.bid);
        ASSERT_LE(fair, b.ask);
        if (q.bid_qty) {
            ASSERT_GT(q.bid, 0);
            ASSERT_EQ(q.bid % kPennyTick, 0);
            ASSERT_LT(q.bid, b.ask);  // never trades at once
            ASSERT_LE(pos + q.bid_qty, p.max_position);
        }
        if (q.ask_qty) {
            ASSERT_LE(q.ask, kMaxPrice);
            ASSERT_EQ(q.ask % kPennyTick, 0);
            ASSERT_GT(q.ask, b.bid);
            ASSERT_GE(pos - q.ask_qty, -p.max_position);
        }
        if (q.bid_qty && q.ask_qty) {
            ASSERT_GE(q.ask - q.bid, 2 * p.half_spread);
        }
        // More shares held = never a higher price.
        const Quotes more = make_quotes(b, pos + 100, p);
        if (q.bid_qty && more.bid_qty) { ASSERT_LE(more.bid, q.bid); }
        if (q.ask_qty && more.ask_qty) { ASSERT_LE(more.ask, q.ask); }
    }
}
}  // namespace
