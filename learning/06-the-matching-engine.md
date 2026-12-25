# 6. The matching engine

Code: [matching_engine.hpp](../engine/include/le/match/matching_engine.hpp). Read `on_new` and `match_and_rest` side by side with this page.

## Shape

One command in, zero or more events out:

```
Command (48 bytes)  ->  process()  ->  Event, Event, ... (64 bytes each)
```

The engine knows nothing about sockets, threads, files or the time. That makes it easy to test, and it can be replayed.

## The life of a new order

1. **Validate.** Is the stock known? Size between 1 and 1,000,000? Price positive and in whole cents?
2. **Checks that need the book.** Post-only: would it trade? Reject. FOK: can it fill fully? If not, reject.
3. **Take a pool slot.** Full? Reject. Up to here nothing has changed, so every reject is clean.
4. **Emit `Accepted`.**
5. **Match.** While shares are left and the best opposite price is good enough: trade with the *oldest* order at that price.
6. **Finish.** Fully traded: free the slot. Limit order with shares left: join the book, emit `Rested`. IOC or market: emit `Canceled` for the rest.

## The matching loop, simplified

```cpp
while (taker.qty != 0 && !opp.empty()) {
    key = opp.best_key();
    if (key < limit) break;                 // price no longer good enough
    maker = first order at that level;      // oldest = time priority
    if (maker.owner == taker.owner) stop;   // never trade with yourself
    q = min(maker.qty, taker.qty);
    ... reduce both, emit Trade ...
}
```

`limit` is the taker's price turned into an opposite-side key. A market order uses the smallest possible number, so nothing stops it. One comparison covers buy, sell and market.

## Trading with yourself

If your sell meets your own buy, that is called a self-trade (or wash trade). It creates fake volume and exchanges give ways to prevent it. Here the simple rule is: stop, and cancel what is left of the incoming order. FOK has to know this rule too: your own order in the way means it cannot fill.

## Replace: when do you lose your place?

| Change | Place in the queue | Event |
|:---|:---|:---|
| Same price, smaller size | Kept | `Reduced` |
| New price, or bigger size | Lost: new id, back of the queue | `Replaced` |

Why does a bigger size lose its place? Otherwise people would rest 1 share early to hold a place, then grow it to 10,000 when it became useful.

A replace is one step. With a separate cancel and new, another order could slip in between.

## Determinism

The same commands always give the same events, with the same ids. The engine never reads a clock (the timestamp arrives in the command) and never uses random numbers or addresses.

This gives you a lot:

- **Crash recovery:** save the commands, replay them, and you have the same book.
- **Debugging:** replay the exact sequence that caused a bug.
- **Proof:** `state_hash()` of the live engine and of the replayed one must match.

## Why one thread?

Matching one stock cannot run in parallel: order 2 depends on what order 1 did. With locks, you would spend most of your time passing the lock between cores. One thread with everything in its own cache is faster, simpler and deterministic. To grow, give different stocks to different engines.

## Exercises

1. **Trace it:** open [test_matching.cpp](../engine/tests/test_matching.cpp), pick three tests and draw the book before and after.
2. **Break it:** take from `tail` instead of `head`. How many steps does the fuzz test need to notice?
3. **Build it:** change the self-trade rule to "cancel the resting order and continue". Change both engines, and FOK.
4. **Build it:** iceberg orders, which show only part of their size.

## Questions

1. Why does the maker's price decide the trade price?
2. Name three things that would destroy determinism.
3. Why does `can_fill` look at single orders and not only level totals?
