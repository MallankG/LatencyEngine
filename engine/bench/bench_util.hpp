#pragma once
// Small helpers shared by the benchmarks: environment banner, timer cost,
// "do not optimise this away", and median-of-N reporting.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "le/common/clock.hpp"
#include "le/common/histogram.hpp"
#include "le/common/thread.hpp"

namespace bench {

// Tells the compiler "someone reads this value", at zero runtime cost.
template <class T>
LE_INLINE void keep(const T& v) noexcept {
    asm volatile("" : : "g"(v) : "memory");
}

inline int arg_int(int argc, char** argv, int i, int fallback) {
    return argc > i ? std::atoi(argv[i]) : fallback;
}

inline std::string cpu_model() {
    std::ifstream f("/proc/cpuinfo");
    for (std::string line; std::getline(f, line);)
        if (line.rfind("model name", 0) == 0) return line.substr(line.find(':') + 2);
    return "unknown";
}

// Cost of an empty begin/end pair. It is INCLUDED in every per-operation
// latency we print, never subtracted: p50 minus this is the rough true cost.
inline void print_env(const char* title, int cpu) {
    if (!le::pin_this_thread(cpu)) std::printf("warning: could not pin to cpu %d\n", cpu);
    le::Histogram h;
    for (int i = 0; i < 200'000; ++i) {
        const auto t = le::ticks_begin();
        h.record(le::ticks_end() - t);
    }
    const double ns = le::ns_per_tick();
    double load = 0;
    std::ifstream("/proc/loadavg") >> load;
    std::printf("== %s ==\ncpu: %s | %s %s\npinned: %d | load average: %.2f (above ~1 means noisy)\n",
                title, cpu_model().c_str(),
#if defined(__clang__)
                "clang",
#else
                "gcc",
#endif
                __VERSION__, cpu, load);
    std::printf("timer overhead: p50 %.1f ns, p99 %.1f ns (included in all latencies below)\n\n",
                static_cast<double>(h.quantile(0.5)) * ns,
                static_cast<double>(h.quantile(0.99)) * ns);
}

// One number per repeat. We show the median and the spread, so that a noisy
// machine is visible instead of hidden.
class Runs {
public:
    void add(std::uint64_t ticks, std::size_t ops) {
        v_.push_back(static_cast<double>(ticks) * le::ns_per_tick() / static_cast<double>(ops));
    }
    double median() const {
        auto s = v_;
        std::sort(s.begin(), s.end());
        return s[s.size() / 2];
    }
    static void print_header() {
        std::printf("%-34s %10s %10s %10s %10s\n", "throughput", "M ops/s", "ns/op", "best",
                    "worst");
    }
    void print_row(const char* name) const {
        const auto [lo, hi] = std::minmax_element(v_.begin(), v_.end());
        std::printf("%-34s %10.2f %10.2f %10.2f %10.2f\n", name, 1000.0 / median(), median(), *lo,
                    *hi);
    }

private:
    std::vector<double> v_;
};

// A failed correctness check makes the numbers meaningless, so stop.
inline void require(bool ok, const char* what) {
    if (ok) return;
    std::printf("CHECK FAILED: %s\n", what);
    std::exit(1);
}

}  // namespace bench
