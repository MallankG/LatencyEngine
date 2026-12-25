# 006: A flat hash map with backward-shift deletion

## Problem

A trader rebuilding the book gets messages like "order 8412 was cancelled". The ID is chosen by the exchange. We need to go from a 64-bit ID to our own pool slot, fast, with constant adds and deletes all day long.

## Options

**Open addressing** means entries live directly in one big array. If a slot is taken, you try another. **Linear probing** means "try the next one".

| Option | Good | Bad |
|---|---|---|
| `std::unordered_map` | Standard, grows by itself | A heap node per entry; a lookup follows at least two pointers |
| Array indexed by ID | Fastest possible | Works only if IDs are dense and start low. Real feeds promise neither |
| Open addressing with tombstones | Simple delete: leave a "deleted" mark | Marks pile up; lookups get slower until you rebuild, and a rebuild is a latency spike |
| Robin Hood hashing | Evens out long searches; can run fuller | Inserts move entries; more code. Little benefit when the table is half empty |
| SwissTable style (`absl::flat_hash_map`) | Very fast at high load | A dependency, or a lot of code to write and test |
| **Linear probing + backward shift** | One array, short searches, no decay over the day | Fixed capacity; delete does a little more work |

## Choice

`IdMap` in [id_map.hpp](../../../engine/include/le/memory/id_map.hpp).

- Slots are 16 bytes: key, value, padding. Four fit in a cache line.
- The table size is the next power of two at or above twice the maximum entries. So it is never more than half full.
- The hash is one multiply by a large odd constant, then keep the top bits (**Fibonacci hashing**). It spreads IDs that count upwards.
- Key 0 means "empty", so ID 0 cannot be stored.

**Backward-shift deletion.** After a delete there is a hole. We walk forward and pull back any entry that is allowed to move into the hole. We stop at the first empty slot.

```
before delete B:  [A][B][C][ ]     A, B, C all wanted slot 0
hole:             [A][ ][C][ ]     a search for C would stop at the hole!
shift:            [A][C][ ][ ]     now C is found again
```

## Why

At half load, a search usually ends in the first cache line, and the CPU is already fetching the next one. There are no tombstones, so the end of the day is as fast as the start. `prefetch_slot` lets the replay loop fetch a slot early ([019](019-prefetch-lookahead.md)).

## What it costs us

- 32 to 64 bytes of table per possible order, all touched at startup.
- It never grows. When it is full, `insert` returns false.
- A clever attacker who picks IDs could force them all into one long run. IDs come from the exchange, which we trust here.

## When it would be the wrong choice

If you choose the IDs yourself, you need no map at all. That is exactly what the exchange side does ([007](007-order-ids-carry-the-slot.md)). If the size is unknown, or untrusted people choose the keys, use a growing map with a secret random seed.

## How to check it

The `IdMap.Differential...` tests in [test_memory.cpp](../../../engine/tests/test_memory.cpp) compare `IdMap` with a standard map under random inserts, lookups and deletes. Two of them build the hard cases on purpose: all keys collide, and a run that wraps round the end of the array. `bench_idmap` measures speed. Performance results are in [BENCHMARKS.md](../../BENCHMARKS.md).
