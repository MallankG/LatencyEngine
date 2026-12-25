// LAB 03: Why can the same loop over the same numbers run at different speeds?
//
// We add up all values >= 128. Once with the values shuffled, once sorted.
// Same numbers, same additions, same instructions.
//
// Predict first: which is faster, and by how much?
//
// Why: the CPU guesses the outcome of every `if` and runs ahead. Sorted data
// makes the guess right almost always. Shuffled data makes it a coin flip, and
// every wrong guess throws away about 15-20 cycles of work. The last row
// removes the `if` with arithmetic: no guess, so order no longer matters.
//
// Run:  ./build/labs/lab03_branch_prediction
//
// Try changing: 128 to 250, so the `if` is almost always false. Or delete the
// asm line: the compiler then removes the branch by itself, and the gap goes
// away. Always check what the compiler really produced:
//   objdump -d ./build/labs/lab03_branch_prediction | less    (find a `j..` jump)
#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>

#include "le/common/clock.hpp"

__attribute__((noinline)) std::uint64_t sum_with_if(const std::vector<int>& v) {
    std::uint64_t sum = 0;
    for (const int x : v) {
        if (x >= 128) {
            asm volatile("");  // emits nothing, but forces a real branch
            sum += static_cast<std::uint64_t>(x);
        }
    }
    return sum;
}

__attribute__((noinline)) std::uint64_t sum_without_if(const std::vector<int>& v) {
    std::uint64_t sum = 0;
    for (const int x : v) {
        asm volatile("");  // stops vectorisation, so the comparison stays fair
        sum += static_cast<std::uint64_t>(x) * static_cast<std::uint64_t>(x >= 128);
    }
    return sum;
}

template <class F>
void measure(const char* name, F sum, const std::vector<int>& v) {
    double best = 1e9;
    std::uint64_t total = 0;
    for (int repeat = 0; repeat < 20; ++repeat) {
        const auto t0 = le::ticks_begin();
        total += sum(v);
        const auto t1 = le::ticks_end();
        best = std::min(best, static_cast<double>(t1 - t0) * le::ns_per_tick() / static_cast<double>(v.size()));
    }
    std::printf("%-26s %8.2f ns per value   (checksum %llu)\n", name, best,
                static_cast<unsigned long long>(total));
}

int main() {
    std::mt19937 rng(1);
    std::vector<int> shuffled(1'000'000);
    for (int& x : shuffled) x = static_cast<int>(rng() % 256);
    std::vector<int> sorted = shuffled;
    std::sort(sorted.begin(), sorted.end());

    measure("if, shuffled", sum_with_if, shuffled);
    measure("if, sorted", sum_with_if, sorted);
    measure("no if, shuffled", sum_without_if, shuffled);
    measure("no if, sorted", sum_without_if, sorted);
}
