#pragma once
// Cycle-level timing. A clock_gettime call costs ~20-40 ns, which is as long as
// the operations we time. Reading the CPU's timestamp counter is far cheaper.
#include <ctime>

#include "le/common/platform.hpp"
#if defined(__x86_64__)
#include <x86intrin.h>
#endif

namespace le {

// Plain read. The CPU may reorder it with nearby work. Fine for coarse stamps.
LE_INLINE std::uint64_t ticks() noexcept {
#if defined(__x86_64__)
    return __rdtsc();
#elif defined(__EMSCRIPTEN__)
    timespec ts{};  // no cycle counter in a browser, and the clock there is coarse
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ULL +
           static_cast<std::uint64_t>(ts.tv_nsec);
#else
    std::uint64_t v;
    asm volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
#endif
}

// Fenced reads for timing one short operation: earlier work must finish before
// the start stamp, and measured work must finish before the end stamp.
LE_INLINE std::uint64_t ticks_begin() noexcept {
#if defined(__x86_64__)
    _mm_lfence();
    const auto t = __rdtsc();
    _mm_lfence();
    return t;
#elif defined(__EMSCRIPTEN__)
    return ticks();
#else
    asm volatile("isb");
    return ticks();
#endif
}
LE_INLINE std::uint64_t ticks_end() noexcept {
#if defined(__x86_64__)
    unsigned aux;
    const auto t = __rdtscp(&aux);
    _mm_lfence();
    return t;
#elif defined(__EMSCRIPTEN__)
    return ticks();
#else
    asm volatile("isb");
    return ticks();
#endif
}

inline std::uint64_t clock_ns(clockid_t id) noexcept {
    timespec ts{};
    clock_gettime(id, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ULL +
           static_cast<std::uint64_t>(ts.tv_nsec);
}
inline std::uint64_t mono_ns() noexcept { return clock_ns(CLOCK_MONOTONIC); }
// ITCH timestamps: nanoseconds since midnight (we use UTC midnight).
inline std::uint64_t ns_since_midnight() noexcept {
    return clock_ns(CLOCK_REALTIME) % 86'400'000'000'000ULL;
}

// Tick length, measured once against the OS clock (takes ~20 ms on first use).
inline double ns_per_tick() noexcept {
    static const double value = [] {
        const auto n0 = clock_ns(CLOCK_MONOTONIC_RAW);
        const auto t0 = ticks_begin();
        while (clock_ns(CLOCK_MONOTONIC_RAW) - n0 < 20'000'000) cpu_relax();
        const auto n1 = clock_ns(CLOCK_MONOTONIC_RAW);
        const auto t1 = ticks_end();
        return static_cast<double>(n1 - n0) / static_cast<double>(t1 - t0);
    }();
    return value;
}

}  // namespace le
