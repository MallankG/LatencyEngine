// The three exchanges of the web page: what the page promises must be true.
#include <gtest/gtest.h>

#include "le/demo/cluster_demo.hpp"

namespace {
using namespace le;
using demo::ClusterDemo;
constexpr std::uint64_t kSec = 1'000'000'000;

void expect_same_books(const ClusterDemo& d) {
    for (std::size_t a = 0; a < 3; ++a)
        for (std::size_t b = 0; b < 3; ++b)
            if (d.is_up(a) && d.is_up(b)) {
                EXPECT_NE(d.same_books(a, b), 0) << a << " and " << b;
            }
}

TEST(ClusterDemo, TheMarketGoesOnWithoutTheLeader) {
    for (std::uint64_t seed = 1; seed <= 10; ++seed) {
        ClusterDemo d(seed);
        d.step(25 * kSec);
        const int first = d.leader();
        ASSERT_GE(first, 0);
        EXPECT_GT(d.view().stocks().at(0).volume, 0U);
        d.power(static_cast<std::size_t>(first), false);
        d.step(30 * kSec);  // mostly 4, but split votes can take some rounds
        ASSERT_GE(d.leader(), 0) << "seed " << seed;
        EXPECT_NE(d.leader(), first);
        const std::uint64_t before = d.feed_messages();
        d.step(5 * kSec);
        EXPECT_GT(d.feed_messages(), before);
        EXPECT_EQ(d.view().unreadable(), 0U);
        d.power(static_cast<std::size_t>(first), true);
        d.step(8 * kSec);
        expect_same_books(d);
        for (std::size_t i = 0; i < 3; ++i) EXPECT_EQ(d.same_books(0, i), 1);
        EXPECT_TRUE(d.view().book().book(1) != nullptr);
    }
}

TEST(ClusterDemo, OneAloneStopsAndTwoGoOn) {
    ClusterDemo d(3);
    d.step(25 * kSec);
    const auto last = static_cast<std::size_t>(d.leader());
    d.power((last + 1) % 3, false);
    d.power((last + 2) % 3, false);
    d.step(6 * kSec);
    EXPECT_EQ(d.leader(), -1);
    const std::uint64_t before = d.feed_messages();
    ASSERT_TRUE(d.order(Side::Buy, 100, 1'000'000));
    d.step(10 * kSec);
    EXPECT_EQ(d.feed_messages(), before);
    EXPECT_EQ(d.my_orders().back().state, 0);
    d.power((last + 1) % 3, true);
    d.step(30 * kSec);
    EXPECT_GE(d.leader(), 0);
    EXPECT_EQ(d.my_orders().back().state, 1);
    // All three off and on again: the disks have everything.
    for (std::size_t i = 0; i < 3; ++i) d.power(i, false);
    d.step(5 * kSec);
    for (std::size_t i = 0; i < 3; ++i) d.power(i, true);
    d.step(30 * kSec);
    EXPECT_GE(d.leader(), 0);
    expect_same_books(d);
    EXPECT_GT(d.feed_messages(), before);
}

// The visitor clicks wildly: order after order, plug after plug.
TEST(ClusterDemo, NoOrderCountsTwice) {
    for (std::uint64_t seed = 1; seed <= 15; ++seed) {
        std::mt19937_64 rng(seed);
        ClusterDemo d(seed);
        d.step(25 * kSec);
        for (int i = 0; i < 60; ++i) {
            (void)d.order(rng() % 2 ? Side::Buy : Side::Sell, 100, static_cast<Price>(1'495'000 + rng() % 100 * 100));
            if (rng() % 4 == 0) {
                const std::size_t m = rng() % 3;
                d.power(m, !d.is_up(m));
            }
            d.step(rng() % (2 * kSec));
            expect_same_books(d);
        }
        for (std::size_t i = 0; i < 3; ++i) d.power(i, true);
        d.step(30 * kSec);
        ASSERT_GE(d.leader(), 0);
        for (std::size_t i = 0; i < 3; ++i) EXPECT_EQ(d.same_books(0, i), 1);
        for (const auto& o : d.my_orders()) EXPECT_EQ(o.answers, 1) << "seed " << seed << " order " << o.token;
        EXPECT_EQ(d.my_orders().size(), 60U);
        EXPECT_EQ(d.view().unreadable(), 0U);
    }
}

}  // namespace
