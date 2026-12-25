# 002: Price ladder with a bitmap and a cold vector

## Problem

One side of an order book is a set of **price levels**. A level is one price plus the queue of orders waiting there. We need four operations to be fast:

1. Find the level for a given price (every add, cancel and trade).
2. Find the best level (every incoming order).
3. Find the next best level when the best one empties.
4. Add and remove levels.

Most activity is near the best price. A few orders sit very far away, and they must still work.

## Options

n is the number of levels on one side.

| Option | Find price | Find best | Next best | Bad |
|---|---|---|---|---|
| `std::map` (balanced tree) | O(log n) | O(1) | O(1) amortised | One heap node per level. Each step down the tree can be a **cache miss**: a wait for main memory, which is far slower than the CPU |
| Skip list | O(log n) expected | O(1) | O(1) | Also pointer chasing; its main benefit is easy concurrency, which we do not need |
| Binary heap | O(n) unless paired with a hash map | O(1) | O(log n) | Cancelling in the middle is awkward. Cancels are the most common event |
| Sorted vector, best at the end | O(log n) | O(1) | O(1) | Insert or erase moves the levels after it |
| Array with a slot for every price | O(1) | needs a scan or an index | needs a scan | 2 billion prices x 16 bytes is 32 GB per side |
| **Window array + bitmap + cold vector** | O(1) near the best | O(1) | O(1) in the window | Two code paths; sliding the window is slow |

## Choice

`SideLadder` in [side_ladder.hpp](../../../engine/include/le/book/side_ladder.hpp) has three parts.

```
 summary_ : 1 x 64 bits      bit w set  <=>  words_[w] is not zero
                |
 words_   : 64 x 64 bits     bit i set  <=>  hot_[i] has orders
                |
 hot_     : 4096 levels x 16 bytes = 64 KiB     index 0 (worse) .. 4095 (better)
                                                 the "hot window"
 cold_    : sorted std::vector of {key, level}   everything worse than the window
```

All positions use a **key**, where a bigger key is always a better price. See [003](003-bigger-is-better-keys.md).

**Price to slot.** `index = (key - base) / 100`. With one-cent rows the window covers 4096 cents, which is $40.96. Dividing by a constant compiles to a multiply and a shift.

**Best level.** Count the leading zeros of `summary_` to find the highest non-empty word. Count the leading zeros of that word to find the highest non-empty level. That is two CPU instructions and two memory reads. There is no loop.

**Three invariants** (facts that are true between any two operations):

- **I1**: if the side is not empty, the hot window is not empty.
- **I2**: every cold level is strictly worse than the whole hot window.
- **I3**: a bitmap bit is set exactly when its hot level has orders.

I1 and I2 together say the best price is always in the window. So finding the best never has to look at the cold vector.

**Recentering** means moving the window. It happens in two cases:

| Case | What would break | What we do |
|---|---|---|
| A new best price lands outside the window | I2 | Move the window so the new price is in the middle |
| The last hot level empties, but cold levels exist | I1 | Move the window to the best cold level |

A recenter pushes all hot levels onto the end of the cold vector. They are already better than everything there, so the vector stays sorted. Then it pops the levels that fall inside the new window back into the array.

**Sub-penny prices.** Stocks under $1 can have prices finer than a cent. On the first such price, the side switches once to rows of 1/10000 dollar (`refine`). The window then covers 4096 / 10000 = $0.4096. It never switches back.

## Why

The common case touches memory we already have: a bitmap word, one level, one order. There are no comparisons down a tree, so there are no unpredictable branches either. The rare case is slower, but it is still correct, and it needs no 32 GB array.

## What it costs us

- 64 KiB of address space per side for each active symbol. Pages are only backed by real memory when touched ([005](005-preallocated-memory.md)).
- A recenter is much slower than a normal add. It is a source of tail latency (the slowest few operations).
- Adding, finding or removing a cold level is a binary search plus a memory move that grows with the number of cold levels.
- Someone can force this on purpose: rest many deep orders, then add and cancel a far better price again and again. This is a known denial-of-service weakness. See [SECURITY.md](../../SECURITY.md).
- The cold vector reserves 256 entries. Beyond that it can allocate memory on the hot path.

## When it would be the wrong choice

- Instruments with wide, sparse books and few orders per level, such as many options. Most slots would be wasted. A sorted vector is simpler and probably just as fast.
- Very small books (a handful of levels). A linear scan of a small vector is hard to beat.
- A hostile environment where the worst case matters more than the usual case. A tree has a better bound.

## How to check it

- `check_invariants()` tests I1, I2, I3, the queue links and the level totals. The fuzz tests call it throughout each run.
- `MatchingFuzz.WildPricesHitColdPathAndRecenter` sends 20% of new orders to far-away prices.
- `MatchingFuzz.TinyBookEmptiesOften` checks after every single command that emptying a side is safe.
- The `Ladder` tests in [test_ladder.cpp](../../../engine/tests/test_ladder.cpp) compare the ladder alone with a simple model. They cover the window edges, sub-penny prices and the move from cold to hot.
- `recenters()` and `cold_levels()` tell you how often the slow path ran.
- Compare with the `std::map` engine in [BENCHMARKS.md](../../BENCHMARKS.md).
