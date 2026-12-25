# 005: Preallocated memory from mmap, with huge pages

## Problem

`malloc` is usually quick, but not always. It may take a lock, search for space, or ask the kernel for more memory. The first touch of new memory causes a **page fault**: the CPU stops and the kernel finds a real page of memory. These pauses are rare, and that is the problem. They show up as latency spikes.

## Options

| Option | Good | Bad |
|---|---|---|
| `new` / `delete` per order | Simple, no limit | Unpredictable time; orders scattered in memory |
| A better allocator (jemalloc, tcmalloc) | Faster on average | Still has slow paths; a dependency |
| `std::vector` reserved up front | Simple | Writes every element, no control of page size |
| **Fixed pool on an `mmap` region** | No allocation after startup; full control | Fixed capacity; memory is used from the start |

## Choice

`MappedArray` in [mapped_array.hpp](../../../engine/include/le/memory/mapped_array.hpp) asks the kernel for zeroed memory with `mmap`. It has two modes.

| Mode | What it does | Used for |
|---|---|---|
| `Prefault` | Asks for 2 MB **huge pages**, then writes one byte per 4 KB page so all faults happen at startup | `OrderPool`, `IdMap` |
| `Lazy` | Nothing until first use | The 64 KiB hot window of each ladder |

`OrderPool` hands out slots from this array. Freed slots go on a **free list**, a chain of empty slots linked through their own `next` field. It is last-in-first-out: the slot freed most recently is reused first, because it is probably still in cache.

## Why

- Every CPU keeps a small table called the TLB that remembers where pages live in real memory. One entry for a 2 MB page covers 512 times more memory than one for a 4 KB page. So random access misses the TLB less often.
- `allocate` and `release` are a few instructions each, every time.
- Ladder windows are lazy because a feed can have thousands of symbols and most are quiet. Prefaulting 128 KiB for each would waste a lot of memory.

## What it costs us

- When the pool is full, new orders are refused (`BookFull`), and a market data book counts `capacity_drops`. You must choose the size up front.
- `madvise(MADV_HUGEPAGE)` is only a request. The kernel may ignore it.
- Lazy windows mean the hot path is **not** fully free of system calls. The first order on each side of each symbol calls `mmap`, reserves the cold vector, and takes page faults. New window slots fault on first touch too. The first sight of a symbol in a market data book also allocates the `Book` object.
- Other places that can allocate after startup: a new client connection (its buffers and its ID table, on the IO thread), a cold vector with more than 256 levels, and the matching thread's event backlog ([010](010-two-threads-busy-polling.md)).
- The memory is process-private and not tied to a NUMA node (the memory bank nearest to one CPU socket) beyond what first touch gives.

## When it would be the wrong choice

When the number of orders is unknown and refusing is not acceptable. When memory is tight. Or when the program is not latency sensitive, where the standard containers are safer and clearer.

## How to check it

- Run a workload twice in one process and compare the tail of the first and second pass. The first pass pays for the lazy pages.
- `perf stat -e page-faults,dTLB-load-misses` counts both effects.
- `grep AnonHugePages /proc/<pid>/smaps` shows if you really got huge pages.
- `OrderPool.RandomUseNeverSharesASlot` in [test_memory.cpp](../../../engine/tests/test_memory.cpp) checks that a slot has one owner at a time.
- The differential tests run 200,000 to 300,000 commands through one pool and compare the count of live orders, so a leaked slot is caught.
