// LAB 02: Can two threads slow each other down without sharing any data?
//
// Two threads each add to THEIR OWN counter. The only difference between the
// rows is how far apart in memory the two counters sit.
//
// Predict first: the threads never touch each other's counter, so should the
// distance matter at all? If yes, how much?
//
// Why it does: CPUs move memory in 64-byte cache lines, and only one core may
// write a line at a time. Two counters on one line means the line bounces
// between the cores on every write. This is "false sharing".
//
// Run:  ./build/labs/lab02_false_sharing [cpu_a=1] [cpu_b=2]
//
// Try changing: fetch_add to `counter.store(counter.load(relaxed) + 1, relaxed)`.
// On our test machine the gap then DISAPPEARED: the core merges plain writes
// privately and rarely needs the line. Hardware can hide a problem in a small
// test that comes back in a real program (see bench_queue: naive SPSC).
// Also see kNoShare in le/common/platform.hpp: SpscQueue uses 128, not 64,
// because Intel CPUs often fetch lines in pairs. If the 64 and 128 rows look
// the same here, that extra gap is only insurance.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "le/common/clock.hpp"
#include "le/common/thread.hpp"

constexpr std::size_t kAdds = 10'000'000;
alignas(256) std::atomic<std::uint64_t> memory[64];

void add_many(std::atomic<std::uint64_t>& counter, int cpu) {
    le::pin_this_thread(cpu);
    // fetch_add must own the cache line for every single addition.
    for (std::size_t i = 0; i < kAdds; ++i) counter.fetch_add(1, std::memory_order_relaxed);
}

int main(int argc, char** argv) {
    const int cpu_a = argc > 1 ? std::atoi(argv[1]) : 1;
    const int cpu_b = argc > 2 ? std::atoi(argv[2]) : 2;
    std::printf("%22s %14s\n", "distance between them", "ns per add");
    for (const std::size_t bytes : {8U, 32U, 64U, 128U}) {
        double best = 1e9;
        for (int repeat = 0; repeat < 5; ++repeat) {
            const auto t0 = le::mono_ns();
            std::thread a([&] { add_many(memory[0], cpu_a); });
            std::thread b([&] { add_many(memory[bytes / 8], cpu_b); });
            a.join();
            b.join();
            best = std::min(best, static_cast<double>(le::mono_ns() - t0) / static_cast<double>(kAdds));
        }
        std::printf("%16zu bytes %14.2f   %s\n", bytes, best,
                    bytes < 64 ? "same cache line" : "different cache lines");
    }
}
