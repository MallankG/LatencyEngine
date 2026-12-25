// The queue must deliver every item exactly once, in order, and never half-written.
#include <gtest/gtest.h>

#include <memory>
#include <thread>

#include "le/concurrent/spsc_queue.hpp"

namespace {
using namespace le;

TEST(Spsc, FullEmptyAndWrap) {
    SpscQueue<int, 4> q{};
    int out = -1;
    EXPECT_FALSE(q.try_pop(out));
    // 100 rounds on 4 slots: the indexes wrap around many times.
    for (int round = 0; round < 100; ++round) {
        for (int i = 0; i < 4; ++i) {
            EXPECT_TRUE(q.has_room());
            ASSERT_TRUE(q.try_push(round * 4 + i));
        }
        EXPECT_FALSE(q.has_room());
        ASSERT_FALSE(q.try_push(-1));
        for (int i = 0; i < 4; ++i) {
            ASSERT_TRUE(q.try_pop(out));
            ASSERT_EQ(out, round * 4 + i);
        }
        ASSERT_FALSE(q.try_pop(out));
        ASSERT_EQ(out, round * 4 + 3) << "a failed pop must not touch the output";
    }
}

TEST(Spsc, CapacityOne) {
    SpscQueue<int, 1> q{};
    int out = 0;
    for (int i = 0; i < 10; ++i) {
        ASSERT_TRUE(q.try_push(i));
        ASSERT_FALSE(q.try_push(i));
        ASSERT_TRUE(q.try_pop(out));
        ASSERT_EQ(out, i);
    }
}

TEST(Spsc, InterleavedAtEveryFillLevel) {
    SpscQueue<std::uint64_t, 8> q{};
    std::uint64_t in = 0, out = 0, v = 0;
    for (std::uint64_t level = 0; level <= 8; ++level) {
        while (in - out < level) ASSERT_TRUE(q.try_push(in++));
        for (int i = 0; i < 50; ++i) {
            if (level > 0) {
                ASSERT_TRUE(q.try_pop(v));
                ASSERT_EQ(v, out++);
                ASSERT_TRUE(q.try_push(in++));
            }
        }
    }
}

struct Wide {  // 64 bytes: cannot be written atomically, so tearing would show
    std::uint64_t w[8];
};

template <std::size_t Capacity>
void two_threads(std::uint64_t items) {
    const auto q = std::make_unique<SpscQueue<Wide, Capacity>>();
    std::thread producer([&] {
        for (std::uint64_t n = 0; n < items; ++n) {
            Wide item;
            for (std::uint64_t k = 0; k < 8; ++k) item.w[k] = n * 8 + k;
            while (!q->try_push(item)) std::this_thread::yield();
        }
    });
    std::uint64_t bad = 0;
    for (std::uint64_t n = 0; n < items; ++n) {
        Wide item;
        while (!q->try_pop(item)) std::this_thread::yield();
        for (std::uint64_t k = 0; k < 8; ++k) bad += item.w[k] != n * 8 + k;
    }
    producer.join();
    EXPECT_EQ(bad, 0U) << "lost, repeated, reordered or torn items";
    Wide extra;
    EXPECT_FALSE(q->try_pop(extra));
}

TEST(Spsc, TwoThreadsLargeQueue) { two_threads<1024>(3'000'000); }
TEST(Spsc, TwoThreadsTinyQueue) { two_threads<2>(300'000); }  // constantly full or empty
}  // namespace
