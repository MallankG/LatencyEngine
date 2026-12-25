# 1. Why computers are slow

In a DSA class every memory access costs the same: 1. On a real machine, one access can cost 100 times more than another. Low-latency programming is mostly about that one fact.

## The memory ladder

The CPU is fast and main memory (DRAM) is far away. So the CPU keeps copies of recent data in small, fast memories called **caches**.

| Where the data is | Typical wait | If 1 ns were 1 second |
|:---|:---|:---|
| L1 cache (about 32 to 48 KB per core) | about 1 ns | 1 second |
| L2 cache (about 1 to 2 MB per core) | about 4 to 7 ns | 5 seconds |
| L3 cache (shared by cores) | about 20 to 70 ns | half a minute or more |
| DRAM | about 80 to 150 ns | about 2 minutes |
| Asking the kernel for a page (page fault) | about 500 ns or more | 8+ minutes |

These are rough, typical values. Run `lab01_cache_latency` for your machine.

**So O(log n) is not the full story.** A `std::map` with 1000 prices needs about 10 steps. Each step follows a pointer to a node that may be anywhere in memory. If those nodes are not in cache, that is 10 waits of up to 100 ns.

## Cache lines

Memory moves in blocks of 64 bytes, called **cache lines** (128 on some ARM chips). Reading 1 byte loads all 64.

- **Good:** neighbours come for free. An array of 16-byte levels gives 4 levels per line.
- **Bad:** if you use 8 bytes out of each 64, you waste 7/8 of your cache.

That is why the project fixes sizes with `static_assert`:

- `OrderNode` is exactly 32 bytes: two per line ([order_pool.hpp](../engine/include/le/memory/order_pool.hpp))
- `Level` is 16 bytes: four per line ([side_ladder.hpp](../engine/include/le/book/side_ladder.hpp))
- `Event` is 64 bytes: one per line ([messages.hpp](../engine/include/le/match/messages.hpp))

## Prefetching: ask early

The CPU spots simple patterns, like walking through an array, and loads the next lines before you ask. It cannot guess a random hash slot. But sometimes **we** know what is coming. While handling message 1, we can already see message 9 in the buffer. So `MarketBook::prefetch_far` tells the CPU "start fetching its hash slot". Four messages later, `prefetch_near` reads that slot and starts fetching the order it points to. By the time we handle message 9, both have arrived.

The first version only fetched the hash slot, and it hardly helped: the wait just moved to the next step. And for a few stocks that already fit in cache, prefetching makes things *slower*. Both results are in [decision 019](../docs/architecture/decisions/019-prefetch-lookahead.md).

## Branches

The CPU works on many instructions at once, like a factory line. At an `if`, it does not know which side comes next, so it **guesses**. A right guess costs almost nothing. A wrong guess throws away the started work: about 15 to 20 cycles.

- An `if` that nearly always goes one way is cheap. Error checks are like this.
- An `if` on random data is expensive. "Is this order a buy or a sell?" is a coin flip.

Chapter 4 shows how the project removes the buy/sell branch from the ladder. `LE_LIKELY` and `LE_UNLIKELY` do something different: they do not control the CPU's guess. They tell the *compiler* which path to lay out in a straight line.

## Pages and the TLB

Your program sees **virtual** addresses. The CPU translates them to real ones in 4 KB blocks called **pages**, and remembers recent translations in a small table called the **TLB**.

- A big random-access table touches many pages, misses the TLB and pays for a translation. **Huge pages** (2 MB) need 512 times fewer entries.
- When `mmap` gives you memory, no real memory is behind it yet. The first touch of each page traps into the kernel: a **page fault**. We touch all the hot tables at startup, so this never happens while trading.

See `MappedArray` in [mapped_array.hpp](../engine/include/le/memory/mapped_array.hpp).

## Labs

Guess first, then run:

- `lab01_cache_latency`: where do the jumps happen? Compare with your cache sizes from `lscpu`.
- `lab03_branch_prediction`: same work, same data, different order. How big is the gap?
- `lab07_page_faults_hugepages`: how much more does the first touch cost?

## Questions

1. Why can an O(n) scan of a small array beat an O(log n) tree search?
2. An `OrderNode` grows from 32 to 40 bytes. What gets worse?
3. Why touch every page of the order pool at startup?
4. Why can the CPU's own prefetcher not help with hash lookups?
