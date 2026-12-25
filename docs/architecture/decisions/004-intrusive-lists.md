# 004: Intrusive lists with 32-bit indices

## Problem

At one price, the oldest order trades first. So each level is a queue. But most orders are cancelled, often from the middle of the queue. We need to add at the back, take from the front, and remove from anywhere, all in constant time.

## Options

An **intrusive list** stores the `prev` and `next` links inside the element itself. A normal list wraps each element in a separate node.

| Option | Remove from middle | Memory | Bad |
|---|---|---|---|
| `std::deque` / `std::vector` | O(n) | Compact | Cancel is the most common operation, and it is the slow one |
| Vector with "deleted" marks | O(1) | Compact at first | Dead entries pile up; the front must skip them |
| `std::list` | O(1) if you keep an iterator | Extra heap node | A malloc and free per order; nodes scattered in memory |
| Intrusive list with pointers | O(1) | 16 bytes of links | Bigger; pointers are only valid at one address |
| **Intrusive list with 32-bit indices** | O(1) | 8 bytes of links | You need the pool to follow a link; easy to corrupt by hand |

## Choice

`OrderNode` holds `prev` and `next` as `OrderIdx`, a 32-bit index into the order pool. Index 0 means "none" (`kNil`), so slot 0 is never used. A `Level` holds `head`, `tail` and the total quantity.

```
Level { head=7, tail=9, qty=600 }
          |        \_____________________
          v                              v
  pool[7] qty=100  <-->  pool[3] qty=300  <-->  pool[9] qty=200
  oldest, trades first                          newest
```

See [order_pool.hpp](../../../engine/include/le/memory/order_pool.hpp).

## Why

- With 4-byte links the whole order is 32 bytes: exactly half of a 64-byte cache line. With pointers it would not fit.
- A `Level` is 16 bytes, so four fit in one cache line.
- Once you have the order, its neighbours are known. Unlinking touches at most the order, two neighbours and the level.
- Zeroed memory is a valid empty level. We can use fresh pages from the kernel without running constructors.

## What it costs us

- At most about 4 billion orders. That is plenty.
- The compiler cannot check that an index belongs to this pool, or that it is still in use. A stale index reads some other order. `check_invariants()` and the ID check ([007](007-order-ids-carry-the-slot.md)) guard against this.
- Walking a queue still jumps around the pool. Filling a large order against many small ones can miss the cache once per order.

## When it would be the wrong choice

If elements are only ever added at the back and removed from the front, a ring buffer is smaller and faster to scan. If an element must be in several lists at once, it needs one pair of links per list. In code that is not hot, `std::list` or `std::vector` is easier to get right.

## How to check it

`check_invariants()` walks every queue. It checks that the `prev` links match, that the tail is right, and that the total equals the sum. `static_assert` fails the build if `OrderNode` is not 32 bytes or `Level` is not 16.
