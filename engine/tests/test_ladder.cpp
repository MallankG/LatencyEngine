// SideLadder against the obvious model: a sorted map of queues.
// Every step also runs check_invariants (I1..I3 in side_ladder.hpp).
#include <gtest/gtest.h>

#include <deque>
#include <functional>
#include <map>
#include <random>
#include <vector>

#include "le/book/side_ladder.hpp"

namespace {
using namespace le;

class LadderTester {
public:
    explicit LadderTester(Side side) : side_(side) {}

    OrderIdx add(Price price, Qty qty) {
        const OrderIdx i = pool_.allocate();
        if (i == kNil) return kNil;
        pool_[i] = OrderNode{++next_id_, kNil, kNil, price, qty, 1, 0, side_, false};
        const std::int32_t key = price_to_key(side_, price);
        ladder.append(pool_, i, key);
        model_[key].push_back(i);
        live.push_back(i);
        return i;
    }
    void remove(std::size_t pos) {
        const OrderIdx i = live[pos];
        const std::int32_t key = price_to_key(side_, pool_[i].price);
        ladder.remove(pool_, i, key);
        auto& queue = model_[key];
        std::erase(queue, i);
        if (queue.empty()) model_.erase(key);
        pool_.release(i);
        live[pos] = live.back();
        live.pop_back();
    }
    void reduce(std::size_t pos, Qty by) {
        const OrderIdx i = live[pos];
        ladder.reduce(pool_, i, price_to_key(side_, pool_[i].price), by);
    }
    void requeue(std::size_t pos, Qty qty) {
        const OrderIdx i = live[pos];
        const std::int32_t key = price_to_key(side_, pool_[i].price);
        ladder.requeue(pool_, i, key, qty);
        std::erase(model_[key], i);
        model_[key].push_back(i);
    }
    Qty qty(std::size_t pos) const { return pool_[live[pos]].qty; }
    Price best_price() const { return key_to_price(side_, ladder.best_key()); }

    // Same levels, best to worst, same orders in each, same totals.
    void check(bool walk_all = true) {
        ASSERT_TRUE(ladder.check_invariants(pool_));
        ASSERT_EQ(ladder.empty(), model_.empty());
        if (model_.empty()) return;
        ASSERT_EQ(ladder.best_key(), model_.begin()->first);
        ASSERT_EQ(ladder.best_level().head, model_.begin()->second.front());
        ASSERT_EQ(ladder.best_level().tail, model_.begin()->second.back());
        if (!walk_all) return;
        auto want = model_.begin();
        ladder.for_each([&](std::int32_t key, const Level& level) {
            if (want == model_.end() || key != want->first) return ADD_FAILURE(), false;
            std::uint64_t total = 0;
            OrderIdx i = level.head;
            for (const OrderIdx w : want->second) {
                if (i != w) return ADD_FAILURE() << "queue order differs", false;
                total += pool_[i].qty;
                i = pool_[i].next;
            }
            if (i != kNil || total != level.qty) return ADD_FAILURE() << "level total", false;
            ++want;
            return true;
        });
        ASSERT_TRUE(want == model_.end()) << "for_each skipped levels";
        std::int32_t key = ladder.best_key();
        for (auto w = std::next(model_.begin()); w != model_.end(); ++w) {
            const Level* level = ladder.next_worse(key);
            ASSERT_TRUE(level != nullptr && key == w->first && level->head == w->second.front());
        }
        ASSERT_EQ(ladder.next_worse(key), nullptr);
    }

    SideLadder ladder;
    std::vector<OrderIdx> live;

private:
    Side side_;
    OrderPool pool_{2000};
    std::map<std::int32_t, std::deque<OrderIdx>, std::greater<>> model_;
    OrderId next_id_ = 0;
};

using Rng = std::mt19937_64;
using PriceMaker = std::function<Price(Rng&)>;

void differential(Side side, std::uint64_t seed, std::size_t target, int steps,
                  const PriceMaker& price) {
    LadderTester t(side);
    Rng rng(seed);
    for (int step = 0; step < steps; ++step) {
        const auto op = rng() % 10;
        if (t.live.empty() || op < (t.live.size() < target ? 6U : 3U)) {
            t.add(price(rng), static_cast<Qty>(1 + rng() % 1000));
        } else {
            const std::size_t pos = rng() % t.live.size();
            const Qty q = t.qty(pos);
            if (op == 8) t.requeue(pos, static_cast<Qty>(1 + rng() % 1000));
            else if (op == 9 && q > 1) t.reduce(pos, static_cast<Qty>(1 + rng() % (q - 1)));
            else t.remove(pos);
        }
        t.check(step % 8 == 0 || t.live.size() < 20);
        if (testing::Test::HasFatalFailure() || testing::Test::HasNonfatalFailure())
            FAIL() << "seed " << seed << " step " << step;
    }
    while (!t.live.empty()) {  // drain: walks through every recenter on the way down
        t.remove(rng() % t.live.size());
        t.check(false);
        if (testing::Test::HasFatalFailure()) FAIL() << "seed " << seed << " draining";
    }
}

Price anywhere(Rng& r) { return static_cast<Price>(1 + r() % 2'000'000'000); }
Price whole_cent(Rng& r) { return static_cast<Price>(100 * (1 + r() % 20'000'000)); }

class Ladder : public testing::TestWithParam<Side> {};
INSTANTIATE_TEST_SUITE_P(BothSides, Ladder, testing::Values(Side::Buy, Side::Sell),
                         [](const auto& p) { return p.param == Side::Buy ? "Buy" : "Sell"; });

TEST_P(Ladder, AnyPriceAtAll) {
    for (std::uint64_t seed = 0; seed < 5; ++seed)
        differential(GetParam(), seed, 5, 3000, anywhere);
    differential(GetParam(), 10, 300, 10'000, anywhere);
}
TEST_P(Ladder, AnyWholeCentStaysCoarse) {
    for (std::uint64_t seed = 0; seed < 5; ++seed)
        differential(GetParam(), seed, 4, 3000, whole_cent);
    differential(GetParam(), 11, 300, 10'000, whole_cent);
}
TEST_P(Ladder, AFewWindowsWide) {  // constant traffic between hot and cold
    for (std::uint64_t seed = 0; seed < 5; ++seed)
        differential(GetParam(), seed, 30, 4000, [](Rng& r) {
            return static_cast<Price>(100 * (1 + r() % (3 * SideLadder::kWindow)));
        });
}
TEST_P(Ladder, CoarseThenSuddenlySubPenny) {  // refine() with a populated book
    for (std::uint64_t seed = 0; seed < 20; ++seed) {
        int calls = 0;
        differential(GetParam(), seed, 60, 1200, [&calls](Rng& r) {
            const auto cents = static_cast<Price>(100 * (1 + r() % 9000));
            return ++calls < 300 ? cents : cents + static_cast<Price>(r() % 100);
        });
    }
}
TEST_P(Ladder, PriceLimits) {
    differential(GetParam(), 1, 10, 5000, [](Rng& r) {
        const auto d = static_cast<Price>(r() % 5000);
        return r() % 2 ? 1 + d : kMaxPrice - d;
    });
}

// Prices exactly at, just inside and just outside the hot window's edges.
TEST_P(Ladder, WindowEdges) {
    for (const Price grid : {1, 100}) {
        const Price half = static_cast<Price>(SideLadder::kWindow / 2) * grid;
        const Price mid = 10'000 * 100 + (grid == 1 ? 1 : 0);  // odd price forces refine
        for (const int a : {-1, 1})
            for (const int b : {-1, 1})
                for (const Price da : {-1, 0, 1})
                    for (const Price db : {-1, 0, 1}) {
                        LadderTester t(GetParam());
                        t.add(mid, 10);
                        t.add(mid + a * (half + da * grid), 20);
                        t.check();
                        t.add(mid + b * (half + db * grid), 30);
                        t.check();
                        t.add(mid, 40);
                        t.check();
                        while (!t.live.empty()) {
                            t.remove(0);
                            t.check();
                        }
                        if (HasFailure()) FAIL() << grid << ' ' << a << b << ' ' << da << db;
                    }
    }
}

TEST_P(Ladder, RemovingTheLastHotLevelPromotesColdOnes) {
    LadderTester t(GetParam());
    const bool buy = GetParam() == Side::Buy;
    const Price good = buy ? 5'000'000 : 1'000'000, bad = buy ? 1'000'000 : 5'000'000;
    t.add(good, 1);
    t.add(bad, 2);  // far worse: goes to the cold list
    EXPECT_EQ(t.ladder.cold_levels(), 1U);
    EXPECT_EQ(t.best_price(), good);
    t.remove(0);
    t.check();
    EXPECT_EQ(t.best_price(), bad);
    EXPECT_EQ(t.ladder.cold_levels(), 0U);
}

TEST_P(Ladder, ForEachStopsWhenAsked) {
    LadderTester t(GetParam());
    for (int i = 1; i <= 5; ++i) t.add(i * 1'000'000, 1);  // hot and cold levels
    for (int stop = 1; stop <= 5; ++stop) {
        int seen = 0;
        t.ladder.for_each([&](std::int32_t, const Level&) { return ++seen < stop; });
        EXPECT_EQ(seen, stop);
    }
}

TEST(Book, BboReportsBothSides) {
    OrderPool pool(10);
    Book book;
    EXPECT_EQ(book.bbo(), Bbo{});
    const auto add = [&](Side s, Price p, Qty q) {
        const OrderIdx i = pool.allocate();
        pool[i] = OrderNode{1, kNil, kNil, p, q, 1, 0, s, false};
        book.side(s).append(pool, i, price_to_key(s, p));
    };
    add(Side::Buy, 9900, 5);
    EXPECT_FALSE(book.bbo().two_sided());
    add(Side::Buy, 10'000, 7);
    add(Side::Buy, 10'000, 3);
    add(Side::Sell, 10'200, 4);
    add(Side::Sell, 10'100, 6);
    EXPECT_EQ(book.bbo(), (Bbo{10'000, 10'100, 10, 6}));
    EXPECT_TRUE(book.bbo().two_sided());
}
}  // namespace
