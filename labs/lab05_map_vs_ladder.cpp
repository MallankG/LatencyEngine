// LAB 05: How much faster is a flat price ladder than std::map?
//
// Both keep price levels sorted and must answer "what is the best price?".
//   std::map:   a tree. Each level is a separate piece of memory, and finding a
//               price means following pointers: about log2(levels) of them.
//   SideLadder: an array with one slot per price, plus a bitmap marking which
//               slots are used. The best price is two "find highest bit" steps.
//
// Predict first: which operation gains more, READING the best price or ADDING
// and REMOVING a level? (std::map::begin() is already just one pointer read.)
//
// Surprise to expect: std::map can WIN at reading the best price here. Its one
// pointer stays in cache in a tiny loop. The ladder wins on changing the book,
// and a feed changes the book far more often than anything else.
//
// Run:  ./build/labs/lab05_map_vs_ladder
//
// Try changing: the level counts. With 3 levels the tree is tiny: does the
// ladder still win? Then read include/le/book/side_ladder.hpp.
#include <cstdio>
#include <map>
#include <random>
#include <vector>

#include "le/book/side_ladder.hpp"
#include "le/common/clock.hpp"

constexpr std::size_t kSteps = 2'000'000;

template <class F>
double ns_per_step(F step) {
    double best = 1e9;
    for (int repeat = 0; repeat < 5; ++repeat) {
        const auto t0 = le::ticks_begin();
        for (std::size_t i = 0; i < kSteps; ++i) step(i);
        const auto t1 = le::ticks_end();
        best = std::min(best, static_cast<double>(t1 - t0) * le::ns_per_tick() / static_cast<double>(kSteps));
    }
    return best;
}

int main() {
    std::printf("%8s %26s %26s\n", "", "add+remove level (ns)", "read best price (ns)");
    std::printf("%8s %13s %12s %13s %12s\n", "levels", "std::map", "ladder", "std::map", "ladder");
    std::int64_t sum = 0;
    for (const int levels : {10, 100, 1000}) {
        std::map<std::int32_t, std::uint64_t, std::greater<>> tree;  // price -> shares
        le::OrderPool pool(4096);
        le::SideLadder ladder;
        const auto add = [&](std::int32_t price) {
            const auto id = pool.allocate();
            pool[id].qty = 100;
            ladder.append(pool, id, price);
            return id;
        };
        // Fill every second cent, so the odd cents are free to add and remove.
        for (int i = levels; i > 0; --i) tree[1'000'000 - i * 200] = 100, add(1'000'000 - i * 200);
        std::vector<std::int32_t> free_prices(4096);
        std::mt19937 rng(1);
        for (auto& p : free_prices) p = 1'000'100 - 200 * static_cast<std::int32_t>(1 + rng() % static_cast<unsigned>(levels));

        const double map_add = ns_per_step([&](std::size_t i) { tree.erase(tree.emplace(free_prices[i % 4096], 100).first); });
        const double ladder_add = ns_per_step([&](std::size_t i) {
            const auto id = add(free_prices[i % 4096]);
            ladder.remove(pool, id, free_prices[i % 4096]);
            pool.release(id);
        });
        // The asm line says "memory may have changed", so each read really happens.
        const double map_best = ns_per_step([&](std::size_t) { asm volatile("" : : : "memory"); sum += tree.begin()->first; });
        const double ladder_best = ns_per_step([&](std::size_t) { asm volatile("" : : : "memory"); sum += ladder.best_key(); });
        std::printf("%8d %13.1f %12.1f %13.1f %12.1f\n", levels, map_add, ladder_add, map_best, ladder_best);
    }
    std::printf("(checksum %lld)\n", static_cast<long long>(sum));
}
