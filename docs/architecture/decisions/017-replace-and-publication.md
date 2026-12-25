# 017: What "replace" means, and how it is published

## Problem

A client wants to change the price or size of a resting order. Two questions follow. Does it keep its place in the queue? And which market data messages should the world see?

## Options: queue position

| Option | Good | Bad |
|---|---|---|
| Always lose the place | One rule | Punishes a client who only makes the order smaller |
| Always keep the place | Nice for the client | Unfair: join small and early, then grow to a huge size in front of others |
| **Keep it only when the order gets smaller at the same price** | Fair; common on real exchanges | Two code paths |

## Options: publication

ITCH has a message `U` (replace: old ID, new ID, new size, new price). It also has `D` (delete) and `A` (add).

| Option | Good | Bad |
|---|---|---|
| Send `U` | One message | Wrong when the new price trades at once: the order that rests may be smaller, or not rest at all |
| `U` when nothing trades, otherwise `D` + `A` | Fewest bytes | Needs to look ahead; two paths to test |
| **Always `D`, then any trades, then `A` for what rests** | One rule, right in every case | One extra message for each replace |

## Choice

`on_replace` in [matching_engine.hpp](../../../engine/include/le/match/matching_engine.hpp):

| Change | Event | Order ID | Queue place | Market data |
|---|---|---|---|---|
| Same price, same size or smaller | `Reduced` | Same | Kept | `X` (partial cancel), or nothing if the size did not change |
| Anything else | `Replaced`, then trades, then `Rested` or `Canceled` | New | Back of the queue | `D`, then `E` for each resting order hit, then `A` if it rests |

`qty` in a replace is the new **remaining** size, not the original total.

The replace is one command. No other order can get in between the removal and the return.

An incoming order is never shown before it rests. The public sees the resting orders being executed (`E`), and then the remainder being added (`A`). At no moment does the published book have a buyer at or above a seller.

## Why

The events describe exactly what the engine did, in order. The publisher (`encode_event` in [itch_encode.hpp](../../../engine/include/le/exchange/itch_encode.hpp)) turns each into zero or one message ([auctions](024-auctions.md) need two) and keeps no memory of earlier events. A receiver that applies the messages one by one always has a correct book.

## What it costs us

- More bytes than `U` for the common replace.
- A receiver cannot see that the delete and the add belong together. For a short time it sees the order missing.
- "Remaining" can surprise a client: if some shares trade while the replace is on its way, the client may end up trading more in total than planned.

## When it would be the wrong choice

If bandwidth is tight, or receivers want to follow one order through its changes. Real Nasdaq data does contain `U`, so our parser and `MarketBook` support it. Only our publisher does not send it.

## How to check it

- `MatchingFuzz` compares `Reduced` and `Replaced` with the reference engine, including replaces that cross.
- `MarketBook.RebuildsTheEnginesBookFromItsFeed` in [test_market_book.cpp](../../../engine/tests/test_market_book.cpp) builds a book from the published messages and compares it with the engine's own book, order by order, many times during the run.
