# 019: Prefetch a few messages ahead during replay

## Problem

In a replay of a market data file, each message names an order ID. With many live orders the hash table is larger than the CPU cache. The lookup jumps to a random place, so the CPU often waits for main memory. While it waits it could have been fetching data for the next messages.

## Options

| Option | Good | Bad |
|---|---|---|
| Do nothing | Simple | Pays each cache miss in full |
| Use huge pages only | Fewer TLB misses | The data itself still misses |
| Two threads, one warming the cache | Hides more | Another core; hard to keep in step |
| **Look a few messages ahead and prefetch** | Misses overlap; few lines of code | Works only when future messages are already here |

## Choice

A **prefetch** is a hint that tells the CPU to start loading a cache line, and not to wait for it. `MarketBook::prefetch_for(msg, len)` reads the order ID of a later message with `itch::peek_order_id`, computes its home slot in the `IdMap`, and prefetches it. The loop in [le_itch_replay.cpp](../../../apps/le_itch_replay.cpp) calls it for a message some steps ahead of the one it is applying. The distance is the `--prefetch` option (8 by default, 0 turns it off). The live trader does not prefetch.

See [market_book.hpp](../../../include/le/book/market_book.hpp).

## Why

In a file or a full packet, the future is already in memory. A CPU can have several cache misses in progress at once. If we start them early, they overlap.

It is only a hint. A wrong address does no harm. So the bounds check in `peek_order_id` is all the validation we need.

## What it costs us

- Each message is looked at twice.
- The distance must be tuned. Too short, and the data is not there yet. Too long, and it may be thrown out again before use.
- It only covers the hash slot. The order itself, its neighbours and the level can still miss.
- If the table fits in the cache, the extra work is wasted.

## When it would be the wrong choice

On a live feed that is quiet, each packet holds one or two messages. There is no future to look at. Prefetch helps when we are catching up, not when we are waiting.

## How to check it

`bench_itch` runs without lookahead and with distances from 1 to 16. Run it once with a small book and once with a very large one. `perf stat -e cache-misses` should show where the time goes. Results belong in [BENCHMARKS.md](../../BENCHMARKS.md).
