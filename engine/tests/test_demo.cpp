// The browser demo's market, tested on Linux. tests in frontend/ run the same
// golden runs in WebAssembly and must get the same hashes.
#include <gtest/gtest.h>

#include <sstream>

#include "le/demo/golden.hpp"
#include "le/demo/replay.hpp"
#include "le/demo/simulator.hpp"
#include "le/itch/cut.hpp"

using namespace le;
using namespace le::demo;

namespace {

void settle(Simulator& s) {
    for (int i = 0; i < 2000 && s.in_gap(); ++i) s.step(10 * kMs);
    // Orders never stop, so look for a moment with nothing on the way.
    for (int i = 0; i < 20'000 && s.published() != s.received(); ++i) s.step(kMs / 4);
}

// Position and money, counted again from the reports the visitor got.
struct Ledger {
    std::int64_t shares = 0, cash = 0;
    std::uint64_t seen = 0;
    void read(const Simulator& s) {
        for (const auto& n : s.notes()) {
            if (n.no <= seen) continue;
            seen = n.no;
            const Event& e = n.event;
            if (e.type != EventType::Trade) continue;
            for (const bool maker : {true, false}) {
                if ((maker ? e.owner : e.other_owner) != Simulator::kUser) continue;
                const bool buys = (e.side == Side::Buy) == maker;
                shares += buys ? e.qty : -std::int64_t{e.qty};
                cash += (buys ? -1 : 1) * std::int64_t{e.price} * e.qty;
            }
        }
    }
};

TEST(DemoSimulator, TraderSeesTheSameBookAndTheMakerTrades) {
    Simulator s(1);
    for (int i = 0; i < 60; ++i) {
        s.step(kSecond);
        settle(s);
        ASSERT_TRUE(s.same_books()) << i;
    }
    EXPECT_EQ(s.feed().gaps, 0U);
    EXPECT_GT(s.maker().fills(), 5U);
    EXPECT_EQ(s.view().unreadable(), 0U);
    EXPECT_EQ(s.view().book().stats().unknown_order, 0U);
    const Bbo b = s.view().book().bbo(1);
    EXPECT_LT(b.bid, b.ask);
    EXPECT_LT(b.ask - b.bid, 5'000);  // a believable market: spread below 50 cents
    EXPECT_GT(s.engine()->pool().live(), 150U);
    EXPECT_LT(s.engine()->pool().live(), 1'000U);
}

TEST(DemoSimulator, LostPacketsAreRepaired) {
    Simulator s(2);
    s.set_loss(30, 30);
    s.step(60 * kSecond);
    EXPECT_GT(s.feed().gaps, 50U);
    EXPECT_GT(s.feed().resent, 50U);
    s.set_loss(0, 0);
    settle(s);
    EXPECT_TRUE(s.same_books());
    // Both feeds dead for a while: the maker must take its quotes out.
    s.cut_feeds(2 * kSecond);
    s.step(1500 * kMs);
    EXPECT_LT(s.received(), s.published());
    EXPECT_TRUE(s.feed_silent());
    EXPECT_FALSE(s.maker().quote(Side::Buy).open());
    EXPECT_FALSE(s.maker().quote(Side::Sell).open());
    s.step(2 * kSecond);
    settle(s);
    EXPECT_TRUE(s.same_books());
    EXPECT_TRUE(s.maker().quote(Side::Buy).open() || s.maker().quote(Side::Sell).open());
}

TEST(DemoSimulator, VisitorOrders) {
    Simulator s(3);
    Ledger mine;
    s.step(kSecond);
    const auto wait = [&] {
        s.step(20 * kMs);
        mine.read(s);
        EXPECT_EQ(mine.shares, s.user_shares());
        EXPECT_EQ(mine.cash, s.user_cash());
    };
    s.user_order(Side::Buy, OrdType::Market, 300, 0, 0);
    wait();
    EXPECT_EQ(s.user_shares(), 300);
    s.user_order(Side::Buy, OrdType::Limit, 1'000, 500'000, 100);  // iceberg, far away
    wait();
    ASSERT_EQ(s.user_orders().size(), 1U);
    EXPECT_EQ(s.user_orders()[0].left, 1'000U);
    EXPECT_EQ(s.user_orders()[0].shown, 100U);
    s.user_replace(s.user_orders()[0].id, 600, 510'000);
    wait();
    ASSERT_EQ(s.user_orders().size(), 1U);
    EXPECT_EQ(s.user_orders()[0].price, 510'000);
    EXPECT_EQ(s.user_orders()[0].left, 600U);
    s.user_replace(s.user_orders()[0].id, 550, 510'000);  // smaller: keeps its place
    wait();
    EXPECT_EQ(s.user_orders()[0].left, 550U);
    s.user_cancel(s.user_orders()[0].id);
    wait();
    EXPECT_TRUE(s.user_orders().empty());
    s.user_order(Side::Buy, OrdType::Limit, 0, 1, 0);
    wait();
    EXPECT_EQ(s.notes().back().event.reason, Reason::BadQty);

    // Everything on the list must exist at the exchange, with the same size.
    const auto live = [&] {
        std::size_t n = 0;
        for (const Side side : {Side::Buy, Side::Sell})
            s.engine()->book(0).side(side).for_each([&](std::int32_t, const auto& level) {
                for (OrderIdx i = level.head; i != kNil; i = s.engine()->pool()[i].next)
                    n += s.engine()->pool()[i].owner == Simulator::kUser;
                return true;
            });
        return n;
    };
    std::size_t most = 0;
    std::mt19937_64 rng(3);
    for (int i = 0; i < 3'000; ++i) {
        const Price mid = s.view().book().bbo(1).bid;
        const auto away = static_cast<Price>(rng() % 10) * kPennyTick;
        if (rng() % 3 == 0 && !s.user_orders().empty())
            s.user_cancel(s.user_orders()[rng() % s.user_orders().size()].id);
        else
            s.user_order(rng() % 2 ? Side::Buy : Side::Sell, static_cast<OrdType>(rng() % 5),
                         static_cast<Qty>(100 + rng() % 900), rng() % 2 ? mid + away : mid - away,
                         rng() % 2 ? 0 : 50);
        wait();
        if (i % 50 != 0) continue;
        // A fill may be on its way to us right now, so give it a few tries.
        for (int k = 0; k < 20 && live() != s.user_orders().size(); ++k) s.step(kMs);
        mine.read(s);
        ASSERT_EQ(live(), s.user_orders().size());
        most = std::max(most, live());
    }
    EXPECT_GT(most, 1U);
}

TEST(DemoSimulator, CrashAndRestart) {
    Simulator s(4);
    s.step(5 * kSecond);
    s.user_order(Side::Buy, OrdType::Limit, 100, 500'000, 0);
    s.step(20 * kMs);
    s.auction(true);  // the auction must survive too
    s.step(kSecond);
    s.user_order(Side::Buy, OrdType::Limit, 100, 500'000, 0);  // still on its way: lost
    s.crash();
    EXPECT_TRUE(s.down());
    s.step(2 * kSecond);
    EXPECT_EQ(s.notes().back().event.type, EventType::Rejected);
    EXPECT_EQ(s.notes().back().event.reason, Reason::None);
    EXPECT_FALSE(s.maker().quote(Side::Buy).state == Maker::Quote::State::Live);
    s.restart();
    EXPECT_EQ(s.recovery().before, s.recovery().after);
    EXPECT_GT(s.recovery().commands, 1'500U);
    EXPECT_TRUE(s.in_auction());
    ASSERT_EQ(s.user_orders().size(), 1U);
    s.auction(false);
    s.step(10 * kSecond);
    settle(s);
    EXPECT_FALSE(s.in_auction());
    EXPECT_TRUE(s.same_books());
    EXPECT_EQ(s.view().book().stats().unknown_order, 0U);
    s.user_cancel(s.user_orders()[0].id);
    s.step(20 * kMs);
    EXPECT_TRUE(s.user_orders().empty());
}

TEST(DemoSimulator, ManyCrashesWithLoss) {
    Simulator s(5);
    s.set_loss(20, 20);
    std::mt19937_64 rng(5);
    for (int i = 0; i < 60; ++i) {
        s.step(rng() % kSecond);
        if (rng() % 2) s.cut_feeds(rng() % kSecond);
        s.crash();
        s.step(rng() % kSecond);
        s.restart();
        ASSERT_EQ(s.recovery().before, s.recovery().after);
    }
    s.set_loss(0, 0);
    s.step(3 * kSecond);
    settle(s);
    EXPECT_TRUE(s.same_books());
    // The maker recovered from every cut line: it quotes, and its orders are real.
    EXPECT_TRUE(s.maker().quote(Side::Buy).open() || s.maker().quote(Side::Sell).open());
    int makers = 0;
    for (const Side side : {Side::Buy, Side::Sell})
        s.engine()->book(0).side(side).for_each([&](std::int32_t, const auto& level) {
            for (OrderIdx i = level.head; i != kNil; i = s.engine()->pool()[i].next)
                makers += s.engine()->pool()[i].owner == Maker::kOwner;
            return true;
        });
    EXPECT_LE(makers, 2);
}

TEST(DemoReplay, MadeUpDay) {
    const auto day = make_day(7, 5);
    Replay r(day);
    r.play((9 * 3600 + 29 * 60) * kSecond);
    ASSERT_EQ(r.view().stocks().size(), kCompanies.size());
    EXPECT_FALSE(r.view().book().trading(1));  // still collecting
    EXPECT_TRUE(r.view().stocks()[0].prints.empty());
    r.play((9 * 3600 + 30 * 60) * kSecond);
    EXPECT_TRUE(r.view().book().trading(1));
    EXPECT_EQ(r.view().stocks()[0].prints.front().side, 'X');
    r.play(r.last());
    EXPECT_GT(r.view().stocks()[0].auction.qty, 0U);  // still known at the end
    EXPECT_EQ(r.done(), r.messages());
    EXPECT_EQ(r.view().unreadable(), 0U);
    EXPECT_EQ(r.view().book().stats().unknown_order, 0U);
    EXPECT_EQ(r.view().book().stats().inconsistent, 0U);
    for (const Stock& s : r.view().stocks()) {
        EXPECT_GT(s.volume, 10'000U) << s.name;
        const Bbo b = r.view().book().bbo(s.locate);
        EXPECT_LT(b.bid, b.ask) << s.name;
        EXPECT_GT(r.maker(s.locate)->fills, 0U) << s.name;
        std::uint64_t v = 0;
        for (const Candle& c : s.candles) {
            v += c.volume;
            EXPECT_LE(c.low, std::min(c.open, c.close));
            EXPECT_GE(c.high, std::max(c.open, c.close));
        }
        EXPECT_EQ(v, s.volume);
    }
}

TEST(DemoReplay, JumpingBackGivesTheSameState) {
    Replay a(make_day(8, 3)), b(make_day(8, 3));
    const std::uint64_t t = a.first() + 200 * kSecond;
    a.play(t);
    b.play(b.last());
    b.play(t);
    EXPECT_EQ(a.done(), b.done());
    EXPECT_EQ(a.view().book().bbo(1), b.view().book().bbo(1));
    EXPECT_EQ(a.view().stocks()[0].volume, b.view().stocks()[0].volume);
    EXPECT_EQ(a.maker(1)->cash, b.maker(1)->cash);
}

// Real files have trades against hidden orders. They are not auctions.
TEST(DemoReplay, HiddenTradesAreNotAuctions) {
    FeedView v(1'024, kSecond);
    std::uint8_t m[itch::kMaxMessage] = {};
    v.apply(m, itch::encode_directory(m, 1, pad_ticker("ACME").data(), 0));
    std::uint8_t p[44] = {'P', 0, 1};
    p[19] = 'B';
    p[23] = 100;  // shares
    p[34] = 39;   // price 9984
    ASSERT_EQ(itch::message_size('P'), sizeof p);
    v.apply(p, sizeof p);
    ASSERT_EQ(v.stocks()[0].prints.size(), 1U);
    EXPECT_EQ(v.stocks()[0].prints[0].side, 'H');
    EXPECT_EQ(v.stocks()[0].prints[0].qty, 100U);
    EXPECT_EQ(v.stocks()[0].last, 9'984);
    EXPECT_EQ(v.stocks()[0].auction.qty, 0U);
}

TEST(DemoReplay, BadFiles) {
    EXPECT_THROW(Replay({}), std::invalid_argument);
    EXPECT_THROW(Replay({'P', 'K', 3, 4, 5, 6, 7}), std::invalid_argument);
    auto day = make_day(1, 1);
    day.resize(day.size() - 5);  // cut in the middle of a message: fine
    EXPECT_NO_THROW(Replay{day});
    std::mt19937_64 rng(1);
    for (int i = 0; i < 200; ++i) {  // damaged files may be refused, but must not crash
        auto bad = day;
        bad.resize(20'000);
        for (int k = 0; k < 20; ++k) bad[rng() % bad.size()] = static_cast<std::uint8_t>(rng());
        try {
            Replay r(bad);
            r.play(r.last());
        } catch (const std::invalid_argument&) {
        }
    }
}

TEST(ItchCut, KeepsOnlyTheChosenStocksAndTheirBooks) {
    const auto day = make_day(9, 2);
    std::stringstream in(std::string(day.begin(), day.end())), out;
    const auto r = itch::cut(in, out, {"BOLT", "NOPE"}, ~0ULL);
    EXPECT_EQ(r.found, std::vector<std::string>{"BOLT"});
    EXPECT_LT(r.kept, r.read / 2);
    const std::string small = out.str();
    Replay all(day), one(std::vector<std::uint8_t>(small.begin(), small.end()));
    all.play(all.last());
    one.play(one.last());
    ASSERT_EQ(one.view().stocks().size(), 1U);
    EXPECT_EQ(one.view().book().stats().unknown_order, 0U);
    EXPECT_EQ(one.view().book().bbo(2), all.view().book().bbo(2));
    EXPECT_EQ(one.view().stocks()[0].volume, all.view().stocks()[1].volume);
    EXPECT_GT(one.maker(2)->fills, 0U);
    EXPECT_EQ(one.maker(2)->cash, all.maker(2)->cash);

    std::stringstream again(std::string(day.begin(), day.end())), early;
    const std::uint64_t t = all.first() + 30 * kSecond;
    EXPECT_LT(itch::cut(again, early, {"BOLT"}, t).read, r.read / 2);
    std::stringstream junk("this is not a market"), none;
    EXPECT_THROW(itch::cut(junk, none, {"BOLT"}, t), std::runtime_error);
}

TEST(ItchCut, PiecesOfAnySizeGiveTheSameResult) {
    auto day = make_day(4, 1);
    day.resize(600'000);  // two companies out of twelve, so take enough
    const auto run = [&](auto next_size) {
        itch::Cutter c({"ACME", "CRUX"}, ~0ULL);
        std::vector<std::uint8_t> out;
        for (std::size_t at = 0; at < day.size();) {
            const std::size_t n = std::min<std::size_t>(next_size(), day.size() - at);
            // An own copy, so that a read past the piece is noticed.
            const std::vector<std::uint8_t> piece(day.data() + at, day.data() + at + n);
            EXPECT_TRUE(c.push(piece.data(), n, [&](const std::uint8_t* b, std::size_t k) {
                out.insert(out.end(), b, b + k);
            }));
            at += n;
        }
        EXPECT_EQ(c.result().found.size(), 2U);
        EXPECT_EQ(c.result().bytes, out.size());
        return out;
    };
    const auto whole = run([&] { return day.size(); });
    EXPECT_GT(whole.size(), 50'000U);
    EXPECT_EQ(run([] { return 1; }), whole);
    std::mt19937_64 rng(4);
    EXPECT_EQ(run([&] { return 1 + rng() % 90; }), whole);
}

// The same numbers must come out of the browser build. See frontend/tests.
TEST(DemoGolden, SameResultEverywhere) {
    const Golden g = golden_run();
    EXPECT_EQ(g.engine, kGoldenEngine);
    EXPECT_EQ(g.day, kGoldenDay);
    EXPECT_EQ(g.cash, kGoldenCash);
}

}  // namespace
