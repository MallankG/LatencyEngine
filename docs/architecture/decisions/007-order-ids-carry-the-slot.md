# 007: The exchange hides the pool slot inside the order ID

## Problem

A client says "cancel order X". The matching engine must find X, check that it still exists, and check that this client owns it.

## Options

| Option | Good | Bad |
|---|---|---|
| Hash map from ID to slot | Works with any ID | Another table to update on every add and remove, and often another cache miss |
| ID is just the slot number | Direct | Slots are reused, so an old ID may point to somebody's new order |
| Client chooses the ID | Client can cancel before it hears back | Needs a map per client; duplicate IDs must be handled |
| **Slot plus a counter in the ID** | Direct, and old IDs are refused | IDs look strange and show how many orders the exchange has handled |

## Choice

```
 63                    32 31                     0
+------------------------+------------------------+
| running counter        | pool slot index        |
+------------------------+------------------------+
```

`next_id` and `lookup` are in [matching_engine.hpp](../../../engine/include/le/match/matching_engine.hpp). A lookup takes the low 32 bits as the slot, checks it is in range, reads the order, and compares the full ID and the owner. If anything is different, the answer is `UnknownOrder`.

This idea is often called a **generational index**. The counter is the generation.

## Why

- The exchange picks the IDs, so it can put anything it wants in them.
- The cache line we read to check the ID is the one we need next anyway. The lookup costs almost nothing extra.
- Freeing a slot sets its ID to 0, so a stale ID fails at once. When the slot is reused it has a new counter value, so the old ID still fails.
- The owner check is in the same place. One client cannot cancel another client's order, even by guessing the ID.

## What it costs us

- The counter is 32 bits. After about 4.3 billion orders it wraps. An ID from before the wrap could match only if the same slot has the same counter again.
- The client must wait for the `Accepted` reply before it can cancel, because only then does it know the ID.
- Anyone who sees the feed can estimate order flow from the counter.

## When it would be the wrong choice

If IDs must survive a restart into a different memory layout, or be shared by several engines, or be hard to guess for privacy reasons. The trader cannot use this trick either, because it receives other people's IDs. It uses [006](006-id-map.md).

## How to check it

In [test_matching.cpp](../../../engine/tests/test_matching.cpp), see `Matching.AnOldIdDoesNotReachTheOrderNowUsingItsSlot`, `Matching.OnlyTheOwnerMayTouchAnOrder` and `Matching.MadeUpIdsAreRejected`. The fuzz flow also sends some cancels and replaces with the wrong owner (`weird` option) and compares the reject with the reference engine.
