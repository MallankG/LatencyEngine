# 016: Self-trades stop the incoming order

## Problem

A client has a sell order resting at $10.00. The same client now sends a buy at $10.00. If they match, the client trades with itself. No ownership changes, but the public sees volume that is not real. Regulators call this a wash trade when it is done on purpose. Exchanges offer **self-trade prevention** to stop it.

## Options

| Option | Good | Bad |
|---|---|---|
| Allow it | Simplest | Fake volume, wasted fees |
| Cancel the resting order, go on | The newest intention wins | Removes orders the client may want; one command can cancel many orders |
| Cancel both | Clear | Loses both sides |
| Reduce both by the same amount | No fake trade, keeps the rest | More rules and more events |
| Skip own orders | The client still trades with others | The best price is then no longer at the front, and the book can stay crossed |
| **Cancel the rest of the incoming order** | One simple rule; the book never changes in a surprising way | The incoming order may miss other sellers behind the client's own order |

## Choice

When the next resting order belongs to the same owner, matching stops. What is left of the incoming order is cancelled with the reason `SelfTrade`. Trades that already happened stay. The rule is in `match_and_rest` in [matching_engine.hpp](../../../engine/include/le/match/matching_engine.hpp).

This matters in three other places:

- **Fill-or-kill** must know before it starts. `can_fill` walks single orders, not level totals, and stops at the client's own order.
- **Replace** can also cross. The old order is already gone, so a self-trade leaves the client with neither.
- **Post-only** is rejected if it would cross at all, even against the client's own order.

## Why

It is one comparison per match, on data we are reading anyway. It never touches resting orders, so nobody's queue position changes.

## What it costs us

- The client must react to an unexpected cancel.
- A strategy that quotes both sides must cancel or move the old quote first. Our trader does this in `meets()`.
- "Same owner" means the same account. A person with two accounts can still trade with themselves.
- In an auction this check is not used: see [024](024-auctions.md).
- `can_fill` may walk a long list of orders before it decides.

## When it would be the wrong choice

Real market makers often prefer that the old order is cancelled, because the new one has newer information. A real exchange lets the client choose the policy for each order.

## How to check it

See `Matching.SelfTradeCancelsTheIncomingRemainder`, `Matching.FokCannotCountOnReachingPastItsOwnOrder` and `Matching.AReplaceIntoYourOwnOrderCancelsTheReplacedOne` in [test_matching.cpp](../../../engine/tests/test_matching.cpp). The `MatchingFuzz` tests use only 8 owners, so self-trades happen often. The reference engine has its own separate version of the rule, and all events must match. Fill-or-kill is included in `MatchingFuzz.EveryOrderType`.
