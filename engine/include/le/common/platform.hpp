#pragma once
// Small compiler/CPU helpers shared by everything else.
#include <cstddef>
#include <cstdint>

// __EMSCRIPTEN__: the browser demo. Only the parts without sockets and threads.
#if !defined(__linux__) && !defined(__EMSCRIPTEN__)
#error "LatencyEngine targets Linux. On macOS or Windows use the Dockerfile (see README)."
#endif

#define LE_LIKELY(x) __builtin_expect(!!(x), 1)
#define LE_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define LE_INLINE inline __attribute__((always_inline))
#define LE_NOINLINE __attribute__((noinline))
#define LE_COLD __attribute__((noinline, cold))

namespace le {

// Two cache lines, not one: Intel's adjacent-line prefetcher pulls lines in
// pairs, so 64-byte separation can still ping-pong between cores.
inline constexpr std::size_t kNoShare = 128;

LE_INLINE void cpu_relax() noexcept {
#if defined(__x86_64__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    asm volatile("yield");
#endif
}

LE_INLINE void prefetch(const void* p) noexcept { __builtin_prefetch(p, 1, 3); }

}  // namespace le
