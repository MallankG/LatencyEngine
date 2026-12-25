// Histogram accuracy, price/key mapping and clock sanity.
#include <gtest/gtest.h>
#include <sched.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <random>
#include <thread>
#include <vector>

#include "le/common/clock.hpp"
#include "le/common/histogram.hpp"
#include "le/common/thread.hpp"
#include "le/common/types.hpp"

namespace {
using namespace le;

constexpr std::uint64_t kMax64 = std::numeric_limits<std::uint64_t>::max();

// The histogram may round a value UP to its bucket edge, by less than 1%.
void expect_close(std::uint64_t got, std::uint64_t exact) {
    EXPECT_GE(got, exact);
    EXPECT_LE(got - exact, exact / 128) << "got " << got << " exact " << exact;
}

void check_quantiles(std::vector<std::uint64_t> samples) {
    const auto h = std::make_unique<Histogram>();
    for (const auto v : samples) h->record(v);
    std::sort(samples.begin(), samples.end());
    ASSERT_EQ(h->count(), samples.size());
    ASSERT_EQ(h->max(), samples.back());
    for (const double q : {0.0, 0.001, 0.01, 0.1, 0.5, 0.9, 0.99, 0.999, 0.9999, 1.0}) {
        const auto rank = static_cast<std::size_t>(
            std::max(1.0, std::ceil(q * static_cast<double>(samples.size()))));
        SCOPED_TRACE(q);
        expect_close(h->quantile(q), samples[rank - 1]);
    }
}

TEST(Histogram, QuantilesMatchSortedSamplesWithinOnePercent) {
    std::mt19937_64 rng(1);
    for (const std::size_t n : {1UL, 2UL, 10UL, 1'000UL, 100'000UL}) {
        std::vector<std::uint64_t> narrow, all_magnitudes, tail;
        for (std::size_t i = 0; i < n; ++i) {
            narrow.push_back(50 + rng() % 400);
            all_magnitudes.push_back(rng() >> (rng() % 64));
            tail.push_back(rng() % 1000 == 0 ? 1'000'000 + rng() % 5'000'000 : 90 + rng() % 30);
        }
        check_quantiles(narrow);
        check_quantiles(all_magnitudes);
        check_quantiles(tail);
    }
}

// A single value next to every power of two: the places bucket maths goes wrong.
TEST(Histogram, EveryPowerOfTwoBoundary) {
    for (unsigned bit = 0; bit < 64; ++bit)
        for (const std::uint64_t delta : {kMax64, std::uint64_t{0}, std::uint64_t{1}}) {
            const std::uint64_t v = (1ULL << bit) + delta;  // kMax64 is -1 modulo 2^64
            const auto h = std::make_unique<Histogram>();
            h->record(v);
            h->record(kMax64);  // keeps max() from hiding a wrong bucket edge
            expect_close(h->quantile(0.5), v);
        }
}

TEST(Histogram, EmptyZeroAndLargest) {
    const auto h = std::make_unique<Histogram>();
    EXPECT_EQ(h->quantile(0.5), 0U);
    EXPECT_EQ(h->count(), 0U);
    h->record(0);
    EXPECT_EQ(h->quantile(0.5), 0U);
    EXPECT_EQ(h->quantile(1.0), 0U);
    h->record(kMax64);
    EXPECT_EQ(h->quantile(0.5), 0U);
    EXPECT_EQ(h->quantile(1.0), kMax64);
    EXPECT_EQ(h->max(), kMax64);
}

TEST(Histogram, MergeEqualsRecordingEverythingInOne) {
    const auto a = std::make_unique<Histogram>(), b = std::make_unique<Histogram>(),
               all = std::make_unique<Histogram>();
    std::mt19937_64 rng(2);
    for (int i = 0; i < 20'000; ++i) {
        const std::uint64_t v = rng() >> (rng() % 64);
        (i % 3 ? a : b)->record(v);
        all->record(v);
    }
    a->merge(*b);
    a->merge(Histogram{});  // merging nothing changes nothing
    EXPECT_EQ(a->count(), all->count());
    EXPECT_EQ(a->max(), all->max());
    for (int i = 0; i <= 1000; ++i) EXPECT_EQ(a->quantile(i / 1000.0), all->quantile(i / 1000.0));
}

TEST(PriceKey, BiggerKeyIsAlwaysTheBetterPrice) {
    EXPECT_GT(price_to_key(Side::Buy, 101), price_to_key(Side::Buy, 100));    // pay more
    EXPECT_GT(price_to_key(Side::Sell, 100), price_to_key(Side::Sell, 101));  // ask less
    for (const Side s : {Side::Buy, Side::Sell})
        for (const Price p : {1, 99, 100, 1'502'500, kMaxPrice - 1, kMaxPrice})
            EXPECT_EQ(key_to_price(s, price_to_key(s, p)), p);
}

TEST(Side, OppositeAndIndex) {
    EXPECT_EQ(opposite(Side::Buy), Side::Sell);
    EXPECT_EQ(opposite(Side::Sell), Side::Buy);
    EXPECT_EQ(index_of(Side::Buy), 0U);
    EXPECT_EQ(index_of(Side::Sell), 1U);
}

TEST(Clock, TicksAgreeWithTheOsClock) {
    const double scale = ns_per_tick();
    ASSERT_GT(scale, 0.05);
    ASSERT_LT(scale, 1000.0);
    const auto ns0 = mono_ns();
    const auto t0 = ticks_begin();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto t1 = ticks_end();
    const auto ns1 = mono_ns();
    ASSERT_GT(t1, t0);
    const double by_ticks = static_cast<double>(t1 - t0) * scale;
    // Wide limits on purpose: a busy CI machine may pause us anywhere.
    EXPECT_GT(by_ticks, 20e6 * 0.5);
    EXPECT_LT(by_ticks, static_cast<double>(ns1 - ns0) * 2.0);
}

TEST(Clock, NeverGoesBackwards) {
    auto last_tick = ticks();
    auto last_ns = mono_ns();
    for (int i = 0; i < 10'000; ++i) {
        const auto t = ticks_end();
        const auto n = mono_ns();
        ASSERT_GE(t, last_tick);
        ASSERT_GE(n, last_ns);
        last_tick = t;
        last_ns = n;
    }
    EXPECT_LT(ns_since_midnight(), 86'400'000'000'000ULL);
}

TEST(Thread, PinRejectsBadCpuAndPinsToGoodOne) {
    EXPECT_TRUE(pin_this_thread(-1));  // documented as "leave it alone"
    EXPECT_FALSE(pin_this_thread(CPU_SETSIZE));
    std::thread([] {  // own thread, so the test runner itself stays unpinned
        const int cpu = sched_getcpu();
        ASSERT_GE(cpu, 0);
        ASSERT_TRUE(pin_this_thread(cpu));
        EXPECT_EQ(sched_getcpu(), cpu);
    })
        .join();
}
}  // namespace
