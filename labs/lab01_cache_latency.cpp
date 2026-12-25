// LAB 01: How long does one memory read take?
//
// Predict first: how many times slower is a read from main memory than from
// the smallest cache (L1)? 5x? 20x? 100x? At which sizes will the time jump?
//
// How it works: every slot stores the number of the next slot to visit, in
// random order. The CPU cannot start read N+1 before read N returns, and
// cannot guess the address, so we measure pure waiting time.
//
// Run:  ./build/labs/lab01_cache_latency
// Compare with your cache sizes:  lscpu | grep cache
// Note: on a cloud VM the L3 is shared with other customers. On our test VM the
//       curve is flat (~180 ns) from 8 MB to 512 MB: we can see "outside my own
//       caches", but NOT where L3 ends and main memory begins.
//
// Try changing: Pages::Prefault to Pages::Lazy (small pages: address lookups
// now miss too), or visit slots in order (i + 1) and watch the CPU's
// prefetcher hide nearly all of the cost.
#include <algorithm>
#include <cstdio>
#include <numeric>
#include <random>
#include <vector>

#include "le/common/clock.hpp"
#include "le/memory/mapped_array.hpp"

struct Slot {
    std::size_t next;
    char pad[56];  // one slot per 64-byte cache line
};

int main() {
    std::printf("%12s %12s\n", "memory used", "ns per read");
    for (std::size_t kb = 16; kb <= 512 * 1024; kb *= 2) {
        const std::size_t n = kb * 1024 / sizeof(Slot);
        le::MappedArray<Slot> slots(n, le::Pages::Prefault);

        // Shuffle the visiting order, then link the slots into one big loop.
        std::vector<std::size_t> order(n);
        std::iota(order.begin(), order.end(), 0);
        std::shuffle(order.begin(), order.end(), std::mt19937_64(1));
        for (std::size_t i = 0; i < n; ++i) slots[order[i]].next = order[(i + 1) % n];

        const std::size_t reads = 5'000'000;
        std::size_t at = 0;
        for (std::size_t i = 0; i < std::min(n, reads); ++i) at = slots[at].next;  // warm up
        double best = 1e9;  // best of 3: noise can only make a run slower
        for (int repeat = 0; repeat < 3; ++repeat) {
            const auto t0 = le::ticks_begin();
            for (std::size_t i = 0; i < reads; ++i) at = slots[at].next;
            const auto t1 = le::ticks_end();
            best = std::min(best, static_cast<double>(t1 - t0) * le::ns_per_tick() / static_cast<double>(reads));
        }
        if (at == n) std::printf("never\n");  // uses `at`, so the loop cannot be deleted
        std::printf("%9zu KB %12.1f\n", kb, best);
    }
}
