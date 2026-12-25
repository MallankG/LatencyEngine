# 001: Prices are integers

## Problem

A price like $150.25 must be stored, compared and used as an array position, billions of times. Two prices that a person calls equal must always compare equal.

## Options

| Option | Good | Bad |
|---|---|---|
| `double` (floating point) | Easy to print, any precision | Cannot store most decimals exactly: 0.1 + 0.2 is not 0.3. Equality is a trap |
| Decimal library | Exact | Slow, large, and one more dependency |
| 64-bit integer | Exact, huge range | Doubles the space of every price |
| 32-bit integer in 1/10000 dollar | Exact, small, same unit as the ITCH feed | Limited range; you must remember the unit |

## Choice

`Price` is `std::int32_t`, in units of 1/10000 dollar. $150.25 is `1'502'500`. See [types.hpp](../../../engine/include/le/common/types.hpp).

## Why

- ITCH, the Nasdaq market data format, already sends prices in this unit. Decoding needs no conversion.
- The largest ITCH price is $200,000.0000, which is 2,000,000,000 units. That fits in a signed 32-bit integer (maximum 2,147,483,647).
- It is signed so that a price can be negated. Decision [003](003-bigger-is-better-keys.md) needs that.
- An integer can become an array index with one subtraction and one division by a constant. The price ladder ([002](002-price-ladder.md)) depends on this.

## What it costs us

- You must convert when you print, and remember that `100` means one cent, not 100 dollars.
- Price times quantity overflows 32 bits. Any code that computes money must widen to 64 bits first.
- New orders must be in whole cents (`kPennyTick`). Real US stocks under $1 may use smaller steps. The market data side accepts those; our own exchange does not.

## When it would be the wrong choice

Markets with very large prices or very small steps, such as some crypto pairs, do not fit. Use 64 bits and a unit per instrument there. Statistical research code, where tiny errors do not matter, is happier with `double`. The trading strategy may use floating point for its estimate of fair value, but it must round to an integer price before it sends an order.

## How to check it

The `MatchingFuzz` tests in [test_matching_fuzz.cpp](../../../engine/tests/test_matching_fuzz.cpp) use prices across the full range and require exact equality of every event. `Ladder.PriceLimits` in [test_ladder.cpp](../../../engine/tests/test_ladder.cpp) uses the smallest and largest prices.
