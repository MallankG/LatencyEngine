# 019: Prefetch a few messages ahead during replay

## Problem

In a replay of a market data file, each message names an order ID. With many live orders the hash table is larger than the CPU cache. The lookup jumps to a random place, so the CPU often waits for main memory. While it waits it could have been fetching data for the next messages.

## Options

| Option | Good | Bad |
|---|---|---|
| Do nothing | Simple | Pays each cache miss in full |
| Use huge pages only | Fewer TLB misses | The data itself still misses |
| Two threads, one warming the cache | Hides more | Another core; hard to keep in step |
| Look ahead, prefetch the hash slot only | Few lines of code | We built this first. It showed no reliable gain |
| **Look ahead in two steps** | Covers the whole chain of misses | More code; slower when everything already fits in cache |

## Choice

A **prefetch** is a hint that tells the CPU to start loading a cache line without waiting for it. We do it twice for each message:

1. **Far** (8 messages early), `MarketBook::prefetch_far`: the hash slot of the order ID, and the headers of the stock's two ladders.
2. **Near** (4 messages early), `MarketBook::prefetch_near`: by now the hash slot has arrived, so read it and prefetch the order it points to. For an add there is no order yet, so prefetch the price level instead.

[le_itch_replay.cpp](../../../engine/apps/le_itch_replay.cpp) has a `--prefetch=N` option: N is the far distance, N/2 the near one. The default is 8, and 0 turns it off. The live trader does not prefetch.

See [market_book.hpp](../../../engine/include/le/book/market_book.hpp).

## Why

In a file or a full packet, the future is already in memory. A CPU can wait for several cache misses at once, so starting them early makes them overlap.

One step is not enough because the misses form a **chain**. The hash slot tells us where the order is, and only then can we fetch the order. Fetching just the first link moves the wait to the second one.

It is only a hint. A wrong address does no harm. The bytes have not been validated yet, so these functions check the message length before reading each field.

## What it costs us

- Each message is looked at three times.
- For a few stocks whose books fit in cache, it is a clear slowdown, about 30% in our runs.
- The distance needs tuning, though 4 to 32 all gave similar results here.

## When it would be the wrong choice

On a quiet live feed, each packet holds one or two messages. There is no future to look at. And if you follow only a few stocks, turn it off.

## How to check it

`bench_itch` compares distances 0 to 32. Run it once with the defaults (500,000 orders, 2,000 stocks) and once small, from the `engine/` folder:

```bash
./build/bench/bench_itch -1 3000000 2000 10
```

Judge by the throughput table. The latency table does not include the cost of the prefetch calls. Results are in [BENCHMARKS.md](../../BENCHMARKS.md).
