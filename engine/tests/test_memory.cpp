// MappedArray, OrderPool and IdMap.
#include <gtest/gtest.h>

#include <random>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#include "le/memory/id_map.hpp"
#include "le/memory/mapped_array.hpp"
#include "le/memory/order_pool.hpp"

namespace {
using namespace le;

// ---------------------------------------------------------------- MappedArray

TEST(MappedArray, StartsZeroedAndIsWritable) {
    for (const Pages pages : {Pages::Lazy, Pages::Prefault}) {
        MappedArray<std::uint64_t> a(10'000, pages);
        ASSERT_TRUE(a);
        ASSERT_EQ(a.size(), 10'000U);
        for (std::size_t i = 0; i < a.size(); ++i) {
            ASSERT_EQ(a[i], 0U);
            a[i] = i;
        }
        for (std::size_t i = 0; i < a.size(); ++i) ASSERT_EQ(a[i], i);
    }
}

TEST(MappedArray, EmptyOnes) {
    const MappedArray<int> none;
    EXPECT_FALSE(none);
    const MappedArray<int> zero(0, Pages::Prefault);
    EXPECT_FALSE(zero);
    EXPECT_EQ(zero.size(), 0U);
}

TEST(MappedArray, MoveTransfersOwnership) {
    MappedArray<int> a(100, Pages::Lazy);
    a[7] = 42;
    const int* address = &a[0];

    MappedArray<int> b(std::move(a));
    EXPECT_FALSE(a);  // NOLINT: moved-from state is part of what we test
    EXPECT_EQ(a.size(), 0U);
    EXPECT_EQ(&b[0], address);  // no copy: same memory
    EXPECT_EQ(b[7], 42);

    MappedArray<int> c(5, Pages::Lazy);
    c = std::move(b);
    EXPECT_EQ(&c[0], address);
    EXPECT_EQ(c.size(), 100U);

    MappedArray<int>& alias = c;
    c = std::move(alias);  // self-move must not lose the memory
    ASSERT_TRUE(c);
    EXPECT_EQ(c[7], 42);
}

// ------------------------------------------------------------------ OrderPool

TEST(OrderPool, HandsOutEverySlotOnceThenRefuses) {
    OrderPool pool(100);
    std::set<OrderIdx> seen;
    for (int i = 0; i < 100; ++i) {
        const OrderIdx idx = pool.allocate();
        ASSERT_NE(idx, kNil);
        ASSERT_LE(idx, pool.capacity());
        ASSERT_TRUE(seen.insert(idx).second) << "slot handed out twice";
    }
    EXPECT_EQ(pool.live(), 100U);
    EXPECT_EQ(pool.allocate(), kNil);
    EXPECT_EQ(pool.allocate(), kNil);
    EXPECT_EQ(pool.live(), 100U);
}

TEST(OrderPool, ReusesTheMostRecentlyFreedSlotFirst) {
    OrderPool pool(3);
    const OrderIdx a = pool.allocate(), b = pool.allocate(), c = pool.allocate();
    pool[b].id = 99;
    pool.release(a);
    pool.release(b);
    EXPECT_EQ(pool[b].id, 0U);  // stale ids no longer match
    EXPECT_EQ(pool.live(), 1U);
    EXPECT_EQ(pool.allocate(), b);
    EXPECT_EQ(pool.allocate(), a);
    EXPECT_EQ(pool.allocate(), kNil);
    pool.release(c);
    EXPECT_EQ(pool.allocate(), c);
}

TEST(OrderPool, RandomUseNeverSharesASlot) {
    OrderPool pool(64);
    std::mt19937_64 rng(3);
    std::vector<OrderIdx> held;
    OrderId stamp = 0;
    std::unordered_map<OrderIdx, OrderId> expect;
    for (int step = 0; step < 100'000; ++step) {
        if (rng() % 2) {
            const OrderIdx i = pool.allocate();
            ASSERT_EQ(i == kNil, held.size() == 64);
            if (i == kNil) continue;
            ASSERT_TRUE(expect.emplace(i, ++stamp).second);
            pool[i].id = stamp;
            held.push_back(i);
        } else if (!held.empty()) {
            const std::size_t k = rng() % held.size();
            ASSERT_EQ(pool[held[k]].id, expect.at(held[k]));  // nobody overwrote it
            expect.erase(held[k]);
            pool.release(held[k]);
            held[k] = held.back();
            held.pop_back();
        }
        ASSERT_EQ(pool.live(), held.size());
    }
}

TEST(OrderPool, ZeroCapacity) {
    OrderPool pool(0);
    EXPECT_EQ(pool.allocate(), kNil);
}

// ---------------------------------------------------------------------- IdMap

TEST(IdMap, Basics) {
    IdMap m(4);
    EXPECT_EQ(m.find(5), 0U);
    EXPECT_EQ(m.take(5), 0U);
    EXPECT_TRUE(m.insert(5, 50));
    EXPECT_FALSE(m.insert(5, 51)) << "duplicate key";
    EXPECT_EQ(m.find(5), 50U) << "a refused insert must not overwrite";
    EXPECT_EQ(m.take(5), 50U);
    EXPECT_EQ(m.find(5), 0U);
    EXPECT_EQ(m.size(), 0U);
}

TEST(IdMap, KeyZeroIsRefused) {
    IdMap m(4);
    EXPECT_FALSE(m.insert(0, 1));
    EXPECT_EQ(m.find(0), 0U);
    EXPECT_EQ(m.take(0), 0U);
    m.insert(7, 1);
    EXPECT_EQ(m.find(0), 0U);
    EXPECT_EQ(m.take(0), 0U);
    EXPECT_EQ(m.size(), 1U);
}

TEST(IdMap, RefusesWhenFullAndRecovers) {
    for (const std::size_t cap : {1UL, 2UL, 3UL, 64UL, 100UL}) {
        IdMap m(cap);
        for (std::size_t k = 1; k <= cap; ++k)
            ASSERT_TRUE(m.insert(k, static_cast<std::uint32_t>(k)));
        EXPECT_FALSE(m.insert(cap + 1, 1));
        EXPECT_EQ(m.find(cap + 1), 0U);  // must also terminate when full
        EXPECT_EQ(m.take(1), 1U);
        EXPECT_TRUE(m.insert(cap + 1, 9));
        EXPECT_EQ(m.find(cap + 1), 9U);
        EXPECT_EQ(m.size(), cap);
    }
    EXPECT_THROW(IdMap{0}, std::invalid_argument);
}

// Undo IdMap's hash so we can choose which slot a key lands in. The hash is a
// multiply by an odd number, which has an exact inverse modulo 2^64.
OrderId key_with_home(std::uint64_t slot, std::uint64_t salt, unsigned table_bits) {
    constexpr std::uint64_t kMul = 0x9E3779B97F4A7C15ULL;
    std::uint64_t inverse = kMul;
    for (int i = 0; i < 6; ++i) inverse *= 2 - kMul * inverse;  // Newton's method
    return ((slot << (64 - table_bits)) | salt) * inverse;
}

template <class NextKey>
void idmap_differential(std::size_t cap, int steps, std::uint64_t seed, NextKey&& next_key) {
    IdMap m(cap);
    std::unordered_map<OrderId, std::uint32_t> model;
    std::mt19937_64 rng(seed);
    for (int step = 0; step < steps; ++step) {
        const OrderId key = next_key(rng);
        // Phases that mostly grow, then mostly shrink, so it is often full.
        const bool growing = (step / 2000) % 2 == 0;
        const auto op = rng() % 10;
        if (op < (growing ? 6U : 2U)) {
            const auto value = static_cast<std::uint32_t>(1 + rng() % 1'000'000);
            const bool ok = key != 0 && model.size() < cap && !model.contains(key);
            ASSERT_EQ(m.insert(key, value), ok) << "step " << step;
            if (ok) model[key] = value;
        } else {
            const auto f = model.find(key);
            const std::uint32_t want = f == model.end() ? 0 : f->second;
            ASSERT_EQ(m.find(key), want) << "step " << step;
            if (op != 9) {
                ASSERT_EQ(m.take(key), want) << "step " << step;
                if (f != model.end()) model.erase(f);
            }
        }
        ASSERT_EQ(m.size(), model.size());
        if (step % 500 == 0) {
            for (const auto& [k, v] : model) ASSERT_EQ(m.find(k), v);
            std::size_t n = 0;
            m.for_each_key([&](OrderId k) {
                ++n;
                ASSERT_TRUE(model.contains(k));
            });
            ASSERT_EQ(n, model.size());
        }
    }
}

TEST(IdMap, DifferentialDenseKeys) {
    idmap_differential(64, 200'000, 1, [](auto& r) { return r() % 100; });  // includes key 0
}
TEST(IdMap, DifferentialRandomKeysHighLoad) {
    std::mt19937_64 keys(9);
    std::vector<OrderId> universe(3000);
    for (auto& k : universe) k = keys();
    idmap_differential(2048, 200'000, 2, [&](auto& r) { return universe[r() % 3000]; });
}
TEST(IdMap, DifferentialAllKeysCollide) {
    // 64 entries -> 128 slots -> 7 bits. Every key wants the same slot.
    for (const std::uint64_t slot : {0UL, 60UL, 127UL})
        idmap_differential(64, 50'000, slot,
                           [&](auto& r) { return key_with_home(slot, 1 + r() % 80, 7); });
}
TEST(IdMap, DifferentialClustersWrapAroundTheEnd) {
    // Homes 120..127 and 0..3: probe runs cross from the last slot to the first.
    idmap_differential(64, 300'000, 5, [](auto& r) {
        return key_with_home((120 + r() % 12) % 128, 1 + r() % 9, 7);
    });
}
}  // namespace
