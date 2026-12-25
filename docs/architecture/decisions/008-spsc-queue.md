# 008: A single-producer, single-consumer ring

## Problem

The IO thread must pass commands to the matching thread, and the matching thread must pass events back. Each queue has exactly one writer and one reader.

## Options

| Option | Good | Bad |
|---|---|---|
| `std::mutex` + `std::queue` | Easy to get right | The holder can be paused by the OS while the other thread waits; allocates memory |
| Mutex + condition variable | Uses no CPU while idle | Waking a sleeping thread goes through the kernel and is slow and uneven |
| MPMC ring (many producers, many consumers) | General | Needs atomic read-modify-write instructions such as compare-and-swap on shared lines; we do not have many of either |
| Disruptor (one ring, several readers at their own pace) | Great when the journal, the feed and the replies all read the same events | More machinery: one position per reader and rules between them |
| **SPSC ring** | Plain loads and stores only | Only correct with one thread on each end |

## Choice

`SpscQueue` in [spsc_queue.hpp](../../../engine/include/le/concurrent/spsc_queue.hpp).

```
 producer's cache line        consumer's cache line        slots
 [ tail_ | head_cache_ ]      [ head_ | tail_cache_ ]      [0][1][2]...[N-1]
   writes    private copy       writes    private copy
```

**Memory ordering.** CPUs and compilers may reorder memory operations. We need the consumer to see the data before it sees the new tail.

- The producer writes the slot, then stores `tail_` with **release**: "everything I wrote before this is visible first".
- The consumer loads `tail_` with **acquire**: "if I see the new tail, I also see what was written before it".
- The same pair works in the other direction with `head_`, so the producer never overwrites a slot that is still being read.

**Cached indices.** The producer keeps its own old copy of `head_`. It reads the real one only when the queue looks full. The consumer does the same with `tail_`. So most operations do not touch the other thread's cache line at all.

**No false sharing.** False sharing is when two threads use different variables that happen to sit on one cache line, so the line bounces between cores anyway. The groups are 128 bytes apart, not 64, because Intel CPUs can fetch neighbouring lines in pairs.

**Power-of-two capacity.** The position in the ring is `index & mask`, which is cheaper than a division. The indices only count up, and unsigned wrap-around is well defined.

## Why

We have exactly one thread on each side, by design ([009](009-single-threaded-matching.md), [010](010-two-threads-busy-polling.md)). The simplest correct tool for that case is also the fastest. On x86-64, release stores and acquire loads are ordinary instructions. On arm64 they are special but still cheap.

## What it costs us

- Nothing stops you from calling `try_push` from two threads. That would be a silent bug.
- Fixed capacity. When it is full, `try_push` returns false and the caller must decide what to do.
- Items are copied in and out, so they should be small. `T` must be trivially copyable (safe to copy as raw bytes).
- Waiting means spinning, which uses a full core.

## When it would be the wrong choice

- A third thread needs to push or pop. Use one ring per pair, or an MPMC queue.
- Several readers need the same events. Look at the Disruptor.
- The threads are often idle and the machine is shared. Let them sleep.

## How to check it

`Spsc.TwoThreadsTinyQueue` and `Spsc.TwoThreadsLargeQueue` in [test_spsc.cpp](../../../engine/tests/test_spsc.cpp) push a long run of items through with two threads, and check that they arrive complete and in order. Run them with `-DLE_SANITIZE=thread`: ThreadSanitizer finds missing acquire/release pairs. Testing on arm64 is valuable, because x86-64 hides some ordering mistakes. `bench_queue` compares this ring with a simpler one that has none of the tricks, and with a mutex.
