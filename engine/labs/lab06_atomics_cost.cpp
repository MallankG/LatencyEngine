// LAB 06: What does an atomic operation cost?
//
// Predict first: rank these from cheap to expensive, for one thread alone:
//   relaxed store, release store, seq_cst store, fetch_add.
// Then: what happens when a second thread does the same to the same variable?
//
// Why: on x86 a relaxed and a release store are the same plain `mov`. A seq_cst
// store and fetch_add need a locked instruction, which waits until all earlier
// writes have left the core. That is why SpscQueue uses release stores only.
// (On ARM a release store is a different instruction. x86 hides bugs here!)
//
// Run:  ./build/labs/lab06_atomics_cost [cpu_a=1] [cpu_b=2]
// Note: in the "2 threads" rows a plain store can still look cheap. Each core
//       parks its writes in a private "store buffer" and merges them, so few
//       of them reach the other core. fetch_add has no such shortcut.
//
// Try changing: fetch_add(1, relaxed) to seq_cst. Same speed on x86: the
// `lock` prefix is the cost, not the ordering you ask for.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "le/common/clock.hpp"
#include "le/common/thread.hpp"

constexpr std::size_t kOps = 20'000'000;
alignas(128) std::atomic<std::uint64_t> x{0};

template <class F>
double ns_per_op(F op, int cpu) {
    le::pin_this_thread(cpu);
    const auto t0 = le::ticks_begin();
    for (std::size_t i = 0; i < kOps; ++i) op(i);
    const auto t1 = le::ticks_end();
    return static_cast<double>(t1 - t0) * le::ns_per_tick() / static_cast<double>(kOps);
}

template <class F>
void measure(const char* name, F op, int cpu_a, int cpu_b) {
    double alone = 1e9, together = 1e9;
    for (int repeat = 0; repeat < 5; ++repeat) {
        alone = std::min(alone, ns_per_op(op, cpu_a));

        std::atomic<bool> other_running{false}, stop{false};
        std::thread other([&] {
            le::pin_this_thread(cpu_b);
            other_running = true;
            for (std::size_t i = 0; !stop.load(std::memory_order_relaxed); ++i) op(i);
        });
        while (!other_running) le::cpu_relax();
        together = std::min(together, ns_per_op(op, cpu_a));
        stop = true;
        other.join();
    }
    std::printf("%-22s %14.2f %14.2f\n", name, alone, together);
}

int main(int argc, char** argv) {
    const int a = argc > 1 ? std::atoi(argv[1]) : 1;
    const int b = argc > 2 ? std::atoi(argv[2]) : 2;
    std::printf("%-22s %14s %14s   (ns per operation)\n", "", "1 thread", "2 threads");
    measure("store, relaxed", [](std::size_t i) { x.store(i, std::memory_order_relaxed); }, a, b);
    measure("store, release", [](std::size_t i) { x.store(i, std::memory_order_release); }, a, b);
    measure("store, seq_cst", [](std::size_t i) { x.store(i, std::memory_order_seq_cst); }, a, b);
    measure("fetch_add, relaxed", [](std::size_t) { x.fetch_add(1, std::memory_order_relaxed); }, a, b);
}
