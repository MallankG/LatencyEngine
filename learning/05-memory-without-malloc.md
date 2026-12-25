# 5. Memory without malloc

## Why not `new`?

`new` is usually fast, maybe 20 ns. The problem is **usually**. Sometimes it takes a lock, or asks the kernel for memory and takes a page fault. That can be thousands of times slower, and it happens at a moment you do not control. Low latency is about the worst cases, not the average.

So: get all memory at startup, then hand it out ourselves.

## The order pool

Code: [order_pool.hpp](../engine/include/le/memory/order_pool.hpp)

One big array of `OrderNode`. Freed slots form a linked list, using their own `next` field, so the free list needs no extra memory.

```
allocate:  take the free list's first slot, or the next unused one
release:   put the slot at the front of the free list
```

Both are O(1). **Last in, first out** is on purpose: the slot freed a moment ago is probably still in cache.

Slot 0 is never used, so index 0 can mean "none". That gives a nice bonus: memory full of zeros is already a valid empty ladder, and `mmap` gives us zeros for free.

What if the pool is full? The engine rejects the order with `BookFull`. It takes the slot **before** matching, so it can never run out halfway through.

## Finding an order by its id

"Cancel order 8812" means going from id to slot. The two sides of the system do this differently, and the reason is worth remembering.

### The exchange: no lookup table at all

The exchange **picks** the ids. So it hides the slot inside:

```
id = [ running counter : 32 bits ][ slot : 32 bits ]
```

Reading the slot is one mask. But slots are reused, so an old id could point at someone else's new order. The counter solves this: the slot stores its current full id, and an old id will not match.

### The trader: a hash map

The trader **receives** ids chosen by an exchange, so it needs a map. Code: [id_map.hpp](../engine/include/le/memory/id_map.hpp).

`std::unordered_map` allocates a node per entry and follows a pointer to it. Ours is **open addressing**: one flat array. If your slot is taken, use the next free one (**linear probing**). The next slot is normally in the same cache line, so a few extra steps cost almost nothing.

- **Hash:** multiply by a large odd constant and keep the top bits (Fibonacci hashing). It spreads out ids that count up 1, 2, 3.
- **Never more than half full:** so runs of used slots stay short.

### Deleting is the hard part

Say A, B and C all want slot 5, so they sit in 5, 6 and 7. Delete A. If slot 5 is now simply empty, a search for B looks at 5, sees "empty" and stops. B is lost.

- **Tombstones:** mark it "deleted, keep looking". Easy, but the marks pile up over the day and every search gets slower.
- **Backward shift** (what we do): move B and C back to fill the hole. Deleting does more work, but the table always looks as if A was never there.

An entry may only move back if the hole is not *before* its home slot. That is the `dist_home >= dist_hole` check in `take`.

## Where memory is still allocated

An honest list. These can allocate or fault while running:

- the first order for a stock on the trader side (creates its book)
- the first order on each side of a book (creates the 64 KB window)
- the cold vector, if it grows past 256 levels

## Lab and exercises

Run `lab04_mean_vs_tail`.

1. **Break it:** in `take`, change `>=` to `>`. Which test catches it?
2. **Break it:** make `release` keep the old id. Write a sequence of commands where a client cancels an order that is not the one it meant.
3. **Build it:** write a tombstone version. Measure lookups after 10 million insert and delete pairs.

## Questions

1. Why can the exchange avoid a hash map when the trader cannot?
2. Why take the pool slot before matching?
3. What goes wrong if you just mark a slot empty on delete?
