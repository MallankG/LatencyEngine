#pragma once
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>

namespace le {

// Pin the calling thread to one core so the scheduler cannot move it and
// throw away its warm caches. cpu < 0 means "leave it alone".
inline bool pin_this_thread(int cpu) noexcept {
    if (cpu < 0) return true;
    if (cpu >= CPU_SETSIZE) return false;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(static_cast<unsigned>(cpu), &set);
    return pthread_setaffinity_np(pthread_self(), sizeof set, &set) == 0;
}

// Keep already-mapped pages in RAM. Best effort: needs RLIMIT_MEMLOCK.
inline bool lock_memory() noexcept { return mlockall(MCL_CURRENT) == 0; }

}  // namespace le
