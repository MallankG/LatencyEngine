# 003: Bigger keys are always better

## Problem

For buyers, a higher price is better. For sellers, a lower price is better. Every rule in the book ("find the best", "does this cross?", "is this outside the window?") comes in two mirrored versions. Mirrored code is where bugs hide, because people fix one copy and forget the other.

## Options

| Option | Good | Bad |
|---|---|---|
| Two classes, `BidLadder` and `AskLadder` | Clear names | Every rule is written twice |
| One class with `if (side == Buy)` inside | Written once | A branch in every operation, and it depends on the data, so the CPU often guesses wrong |
| Template on side | No run-time branch | Callers still branch to pick the type; two copies of machine code use more instruction cache |
| **Flip the sign of ask prices** | Written once, no side branch in the ladder | You must convert at the edges |

## Choice

`price_to_key(side, price)` returns `price` for buys and `-price` for sells. The ladder only knows keys. `key_to_price` converts back. Both are in [types.hpp](../../../engine/include/le/common/types.hpp).

| Side | Prices | Keys | Best |
|---|---|---|---|
| Buy | 100, 101 | 100, 101 | key 101 is price 101 |
| Sell | 103, 102 | -103, -102 | key -102 is price 102 |

"Does this order cross?" becomes one test for both sides: `best_key >= limit_key`, where `limit_key` is the incoming order's price written as a key of the opposite side. A market order uses the smallest 32-bit integer as its limit, so every key passes.

## Why

One ladder, one matching loop, one set of tests. Negation is one cheap instruction, and the compiler can turn the choice into a conditional move, not a jump.

## What it costs us

- Keys can confuse you in a debugger: ask keys are negative.
- "Up" in the hot window means a higher price for bids and a lower price for asks.
- Negating the smallest 32-bit integer would overflow. Valid prices are 1 to 2,000,000,000, so it cannot happen, but only because prices are checked at the edge.

## When it would be the wrong choice

Markets where a price can be zero or negative, such as spreads or some energy contracts, still work with the sign trick, but the price checks would need to change. If the two sides had truly different rules, sharing code would be a mistake.

## How to check it

`PriceKey.BiggerKeyIsAlwaysTheBetterPrice` in [test_common.cpp](../../../engine/tests/test_common.cpp) checks the rule itself. Every fuzz test sends orders to both sides at random and compares with the reference engine. A sign mistake shows up as a wrong best price or a wrong trade within a few commands.
