# 023: Iceberg orders

## Problem

A client wants to sell 50,000 shares. If everybody sees 50,000 shares, buyers wait for a lower price. So the client asks the exchange to show only 500 at a time. This is an **iceberg order**: the visible part is the **tip**, the rest is hidden.

Three questions follow. Where does the hidden size live, without slowing down plain orders? Which place in the queue do hidden shares get? What may the public see?

## Options: where to keep the hidden size

| Option | Good | Bad |
|---|---|---|
| Two more fields in `OrderNode` | Simple | The node grows from 32 to 40 bytes. Two nodes no longer fill one cache line exactly, and every order pays for it |
| A hash map from order ID to hidden size | No memory for plain orders | A hash lookup on the hot path; must be cleaned up |
| **A second array, with the same index as the order pool** | Plain orders never touch it; the lookup is one array access | 8 bytes per pool slot, also for plain orders |

## Options: the queue place of the next tip

| Option | Good | Bad |
|---|---|---|
| Keep the place at the front | Best for the iceberg owner | Unfair: hidden shares trade before shares that others showed openly |
| **Go to the back, with a new order ID** | Showing your size is rewarded; the public sees an ordinary new order | The owner must follow a chain of IDs |

## Choice

A new limit order with `0 < display < qty` is an iceberg. `display >= qty` is a plain order. `display` with any other order type is refused with `BadDisplay`.

One byte in the node (`iceberg`) says whether the second array `hidden_` in [matching_engine.hpp](../../../engine/include/le/match/matching_engine.hpp) has something to say about this slot.

| Moment | What happens |
|---|---|
| The order arrives | It matches with its **full** size. What is left rests and shows one tip |
| Part of the tip trades | Nothing special. The tip is not refilled before it is empty |
| The tip is used up | `Trade` with `leaves` 0, then `Replenished`: new ID, back of the queue at the same price |
| Cancel | `Canceled` with visible + hidden shares |
| Replace, same price, not bigger | `Reduced`, same ID, same place. Hidden shares go first. Visible shares go only when nothing hidden is left |
| Any other replace | `Replaced`: new ID, trades with the full new size, rests with the same tip size |
| Fill-or-kill arrives | Hidden shares count, because they really would trade |

On the public feed, `Reduced` with 0 visible shares sends nothing. `Replenished` is sent as a normal add order. The message contains neither the hidden size nor the old ID.

**One limit.** An order may have at most 1,000 tips (`kMaxIcebergTips`). Otherwise somebody could rest 1,000,000 shares and show 1. One order that hits it would then cause 2,000,000 events, and everybody else would wait.

## Why

- The replace rule is the same sentence as for plain orders ([017](017-replace-and-publication.md)): smaller at the same price keeps the place, everything else loses it. A cut in hidden shares harms nobody, so it needs no punishment.
- Plain orders pay for one test of a byte. That byte is in the same cache line as the size we just read.
- `SideLadder::requeue` moves the order inside its level. With remove + append, the level could look empty for a moment, and the price window could move away and back again.

## What it costs us

- 8 bytes more for each possible order: 8 MB for a million orders.
- Plain orders are not completely free. With 1,000 to 100,000 live orders on up to 100 stocks, the best runs of `bench_match` became 0.5 to 2 ns per command slower (about 25 ns before, 40 ns for the largest). This includes the checks for auctions ([024](024-auctions.md)). It was measured on a busy virtual machine, so only the best runs are useful.
- Fill-or-kill is harder. Hidden shares trade after everything visible at their price. If the client's own order is in that level, matching stops there ([016](016-self-trade-policy.md)) and never reaches them. So `can_fill` adds hidden shares only after it has passed the whole level.
- A gateway must follow `Replenished` to know which IDs are alive. To know the total, it starts from `leaves` in `Rested` and subtracts each trade.
- A careful reader of the feed can guess that an iceberg is there: a new order of the same size appears each time right after the old one is used up. Real feeds have the same leak.
- Order IDs are used up faster: every tip takes a new one.

## When it would be the wrong choice

If most orders were icebergs, the second array would no longer be cold, and a bigger node would be better. If hiding must be stronger, exchanges use random tip sizes, or orders that are hidden completely.

## How to check it

- The rules are tests in [test_matching.cpp](../../../engine/tests/test_matching.cpp), from `Matching.AnIcebergShowsOnlyItsTip` to `Matching.ASlotUsedByAnIcebergIsCleanForTheNextOrder`.
- `MatchingFuzz.Icebergs` compares every event with the reference engine. For fill-or-kill the reference plays the match on a copy of the level, so it does not share the counting trick.
- `MarketBook.RebuildsTheVisibleBookWithIcebergsAndAuctions` checks that the public feed gives exactly the visible book.
- Run `bench_match` before and after: its flow has no icebergs, so its numbers should hardly change.
