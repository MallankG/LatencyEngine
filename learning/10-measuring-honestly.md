# 10. Measuring honestly

## The average hides the truth

999 orders take 100 ns and one takes 1 ms. The average is about 1,100 ns, which describes nothing that ever happened.

Use **percentiles**. "p99 = 400 ns" means 99% of operations took 400 ns or less.

| | Tells you |
|:---|:---|
| p50 | The normal case |
| p99, p99.9 | The bad cases: cache misses, recentering |
| max | The worst: often the kernel interrupting you |

In trading, the slow moments often come exactly when the market is busiest, which is when it matters most.

## Timing something that takes 50 ns

A normal clock call can cost about as much as what you measure. We read the CPU's own counter instead: `rdtsc`. Code: [clock.hpp](../engine/include/le/common/clock.hpp).

- The CPU can run instructions out of order, so it could read the timer *before* the work is finished. `lfence` stops that.
- On modern CPUs the counter runs at a fixed speed, whatever the core's current speed. So we get time, not cycles.
- The timer itself costs something. The benchmarks print that cost.

## Storing millions of samples

Keeping and sorting them all would disturb the cache we are measuring. [histogram.hpp](../engine/include/le/common/histogram.hpp) counts values in buckets. Each doubling (128 to 255, 256 to 511, ...) is split into 128 buckets, so the error stays under 1% for small and huge values alike.

## Ways to fool yourself

1. **The compiler deletes the work.** If you never use the result, it may remove the code. Use the result.
2. **Cold start.** The first runs load caches. Warm up first, or measure the cold case on purpose.
3. **Toy data.** With 100 orders everything fits in L1 and everything looks fast. Use realistic sizes.
4. **Timing the test itself.** Create random input before the clock starts.
5. **Coordinated omission.** You send, wait for the reply, then send again. If the system freezes for 1 second, you record *one* slow result, but in real life a thousand orders would have been waiting. Measure from when each order *should* have been sent.
6. **A noisy machine.** On a cloud VM, another customer can slow you down. Compare two versions on the same machine, one after the other. Do not take the exact numbers too seriously.
7. **Only showing the best run.** Report the setup, repeat, and include results that do not look good.

## How to improve something

Measure. Find the biggest cost. Guess why. Change **one** thing. Measure again. Keep it only if it helped.

On a real Linux machine, `perf` shows where the time goes:

```bash
perf stat -e cycles,instructions,cache-misses,branch-misses ./build/bench/bench_match
```

Our results, and how we got them, are in [BENCHMARKS.md](../docs/BENCHMARKS.md).

## Exercises

1. Run `bench_match` three times. How much do p50 and p99.9 move? Which one would you trust?
2. Run it again while compiling something. What changed?
3. Use `perf stat` on `bench_itch` with and without prefetching.

## Questions

1. The average got better and p99.9 got worse. Did you improve the system?
2. Why is `lfence` needed around `rdtsc`?
3. Explain coordinated omission in one sentence.
