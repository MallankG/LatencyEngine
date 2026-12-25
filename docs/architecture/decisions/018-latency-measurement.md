# 018: Measure with the CPU counter, report the whole distribution

## Problem

We want to time operations that take tens of nanoseconds. And we want to know about the bad cases, not only the typical one.

## Options: clock

| Option | Good | Bad |
|---|---|---|
| `std::chrono` / `clock_gettime` | Portable, real units | The call takes a time similar to what we measure |
| Time a loop of a million, divide | Cheap, no clock problem | Gives only the average. All spikes disappear |
| CPU cycle counter from `perf` | Real cycles, many details | Special permissions; cycles change with clock speed |
| **Timestamp counter** (`rdtsc` on x86-64, `cntvct_el0` on arm64) | Very cheap | Needs care: reordering, unit conversion |

## Options: summary

| Option | Good | Bad |
|---|---|---|
| Average | One number | One slow event in a thousand is invisible |
| Keep every sample and sort | Exact | A lot of memory, and writing it disturbs the caches |
| **Histogram** | Fixed memory, any percentile | A small rounding error |

## Choice

**Clock**: `ticks()`, `ticks_begin()` and `ticks_end()` in [clock.hpp](../../../engine/include/le/common/clock.hpp). A modern CPU starts instructions out of order. The fenced versions make sure that work from before the start does not leak in, and that measured work is finished before the end stamp. `ns_per_tick()` converts ticks to nanoseconds after comparing with the OS clock for 20 ms.

**Summary**: `Histogram` in [histogram.hpp](../../../engine/include/le/common/histogram.hpp). Each power of two is split into 128 equal buckets. So small and large values both have a rounding error under 1%. This is the idea behind the well-known HdrHistogram.

We report percentiles. **p99** is the value that 99% of samples do not exceed. We show p50, p90, p99, p99.9 and the maximum.

## Why

Trading systems are judged by the tail. The busiest moment, when the spikes happen, is also the moment that matters most. An average hides it.

## What it costs us

- The fences themselves take time and stop the CPU from overlapping work. A single timed operation looks slower than the same work in a full-speed loop. So we also report throughput.
- On many arm64 machines the counter ticks much more slowly than the CPU. One tick may be longer than a short operation. Single-operation results there are coarse.
- Counters on two different machines cannot be compared.
- The histogram is about 60 KB, so recording into it uses some cache.

**Coordinated omission.** If the load generator waits for each reply before sending the next order, then during a stall it sends nothing, and the stall is counted once. In reality many orders would have been waiting. An honest **open-loop** test sends on a fixed schedule. `le_loadgen` does this. It prints two rows: the round trip measured from the real send time, and how late each order was sent compared with the plan. Read both. If the second row is large, the first one looks better than reality.

## When it would be the wrong choice

For anything longer than some microseconds, `clock_gettime` is good enough and easier. To measure what really happens on the network, use hardware timestamps from the network card. Our numbers cannot see time spent in the card or the kernel before our program reads the packet.

## How to check it

- Time an empty block. This shows the cost of measuring. Keep it in mind when you read the results.
- `Histogram.QuantilesMatchSortedSamplesWithinOnePercent` in [test_common.cpp](../../../engine/tests/test_common.cpp) compares the percentiles with a sorted array.
- Read the conditions printed next to each result in [BENCHMARKS.md](../../BENCHMARKS.md).
