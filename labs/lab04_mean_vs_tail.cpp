// LAB 04: Why do trading systems report p99 and max instead of the average?
//
// We store 2 million 64-byte orders, two ways, and time every single store:
//   growing:  std::vector::push_back with no preparation. It sometimes
//             reallocates and copies everything, and it touches new memory,
//             which makes the OS step in ("page fault").
//   prepared: same vector, but reserved and touched before the clock starts.
//
// Predict first: how far apart will the averages be? And the worst cases?
//
// Reading the table: p99 = "99 of 100 stores were at least this fast". The
// slow stores are the ones that make you miss a trade, and bursts of messages
// are exactly when they happen.
//
// Run:  ./build/labs/lab04_mean_vs_tail
// Note: both rows include ~25-30 ns of timer cost. The "prepared" max is not
// zero either: the OS or the VM host can pause us at any time. Its p99 can even
// be WORSE than "growing": its memory was touched long ago and has left the
// cache, while a page fault leaves the new page in cache. Trust measurements.
//
// Try changing: remove the resize/clear lines but keep reserve. Copying is
// gone, page faults are not. Where does that show up: p99.9 or max?
#include <cstdio>
#include <vector>

#include "le/common/clock.hpp"
#include "le/common/histogram.hpp"

struct Order {
    std::uint64_t fields[8];
};
constexpr std::size_t kOrders = 2'000'000;

void measure(const char* name, std::vector<Order>& book) {
    le::Histogram h;
    std::uint64_t total = 0;
    for (std::size_t i = 0; i < kOrders; ++i) {
        const auto t0 = le::ticks_begin();
        book.push_back(Order{{i, i + 1}});
        const auto t1 = le::ticks_end();
        h.record(t1 - t0);
        total += t1 - t0;
    }
    const double ns = le::ns_per_tick();
    const auto at = [&](double q) { return static_cast<double>(h.quantile(q)) * ns; };
    std::printf("%-10s %9.0f %9.0f %9.0f %9.0f %14.0f\n", name,
                static_cast<double>(total) * ns / static_cast<double>(kOrders), at(0.5), at(0.99),
                at(0.999), static_cast<double>(h.max()) * ns);
}

int main() {
    std::printf("%-10s %9s %9s %9s %9s %14s   (ns)\n", "", "average", "p50", "p99", "p99.9", "max");
    for (int repeat = 0; repeat < 3; ++repeat) {
        std::vector<Order> growing;
        measure("growing", growing);

        std::vector<Order> prepared;
        prepared.reserve(kOrders);  // one allocation, up front
        prepared.resize(kOrders);   // writes every page once...
        prepared.clear();           // ...and keeps the memory
        measure("prepared", prepared);
    }
}
