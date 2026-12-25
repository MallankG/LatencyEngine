# 022: Test against a simple second engine

## Problem

The fast engine uses bitmaps, index links and a sliding window. It is easy to get wrong in a way that shows up only after a strange sequence of a thousand orders. Nobody writes that test by hand.

## Options

| Option | Good | Bad |
|---|---|---|
| Hand-written unit tests | Clear; explain the rules | Cover only what you thought of |
| Property tests ("the book is never crossed") | Random input, no second engine | Many wrong results still satisfy the properties |
| Recorded output compared with new output | Catches changes | The recording may be wrong from the start |
| Formal proof | Strongest | Far too much work here |
| **Differential testing**: two programs, same input, compare | Any difference is found, down to one field | You must write the program twice; a shared misunderstanding is not found |

## Choice

`ReferenceEngine` in [reference_engine.hpp](../../../engine/include/le/baseline/reference_engine.hpp) follows the same rules with `std::map` and `std::list`. It is slow and easy to read. `OrderFlow` in [order_flow.hpp](../../../engine/include/le/baseline/order_flow.hpp) makes random commands from a seed. The test in [test_matching_fuzz.cpp](../../../engine/tests/test_matching_fuzz.cpp) sends each command to both engines and compares every event, byte by byte.

The two engines give out different order IDs, so the test keeps a translation table. At intervals it also compares the best prices and the number of live orders, and calls `check_invariants()`.

| Test | What it stresses |
|---|---|
| `MatchingFuzz.RealisticFlow` | Normal flow on 3 symbols, 300,000 commands |
| `MatchingFuzz.WildPricesHitColdPathAndRecenter` | Far-away prices, cold levels, moving the window |
| `MatchingFuzz.TinyBookEmptiesOften` | 30 seeds, about 6 resting orders, checked after every command |
| `MatchingFuzz.EveryOrderType` | Invalid, IOC, FOK, market and post-only orders |
| `MatchingFuzz.Icebergs` | Hidden shares, together with every order type |
| `MatchingFuzz.Auctions`, `MatchingFuzz.TinyAuctions` | Collect, uncross, trade on; big books and nearly empty ones |

There is also `fuzz_engine`, a **coverage-guided** fuzzer. It changes its input to reach new parts of the code, and makes the same comparison.

## Why

Comparing every event means a bug is reported at the step where it first matters, with the seed that produces it. The seed makes it repeatable. The same reference engine also serves as the baseline for benchmarks: "how much faster than the obvious solution?"

## What it costs us

- Every rule change must be made twice.
- Both engines share `validate_new` and `price_to_key`. A mistake there is not found by this test.
- Random flow only finds what it generates. The generator needs options such as `wild` and `weird` to reach rare paths.
- The flow is synthetic. It is not a model of a real market.

## When it would be the wrong choice

If the simple version would be as complex as the real one. If the correct answer is not unique, for example with threads or timing.

## How to check it

Test the test. Break the fast engine on purpose, for example by removing the `clear_bit` call, and see that the test fails. If it does not, the test is too weak.
