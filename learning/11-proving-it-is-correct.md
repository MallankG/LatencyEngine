# 11. Proving it is correct

Fast and wrong is worthless. Clever code has more places for bugs to hide, so it needs stronger tests.

## 1. Example tests

"Two buys at the same price. A sell arrives. The older buy trades first." Easy to read and good as documentation. But they only cover cases you thought of. See [test_matching.cpp](../engine/tests/test_matching.cpp).

## 2. Differential tests

The most valuable tests here. Write the program **twice**:

- `MatchingEngine`: fast and complicated
- `ReferenceEngine`: `std::map` and `std::list`, slow and obvious

Give both the same random commands and compare **every event**. If they ever differ, one is wrong. See [test_matching_fuzz.cpp](../engine/tests/test_matching_fuzz.cpp).

Details that make it work:

- **Fixed seeds.** A failure can be repeated exactly.
- **Difficult settings.** One test keeps only about 6 orders alive, so the book empties all the time. Another uses wild prices to force recentering. Purely realistic data would rarely reach that code.
- **Its limit:** if I misunderstand a rule and write it wrong in *both*, the test passes. Example tests cover that.

## 3. Invariants

`check_invariants()` walks the whole ladder and checks I1 to I3 from chapter 4. This finds a bug at the step that *caused* it, not 10,000 steps later when something looks odd.

## 4. Fuzzing

A fuzzer (libFuzzer) creates inputs, watches which lines of code they reach, and changes the ones that reach new lines. It is very good at breaking parsers. See `fuzz/`.

## 5. Sanitizers

The compiler adds checks to the program. It runs slower, but it stops at the exact line of the mistake.

| Sanitizer | Finds |
|:---|:---|
| AddressSanitizer | Reading outside an array, use after free |
| UndefinedBehaviorSanitizer | Overflow, bad shifts, bad alignment |
| ThreadSanitizer | Two threads using the same memory without proper ordering |

One blind spot: our pool is one big `mmap`. AddressSanitizer cannot see that you used a *released* slot, because the memory is still valid. The invariants and the differential test cover that.

## 6. The whole system

The system tests run a real exchange and a real trader over local sockets, and drop packets on purpose. At the end, the trader's book must equal the exchange's book, order by order. That one check covers the engine, the encoder, the network code, recovery, the parser and the trader's book.

```bash
./scripts/check.sh
```

## Exercises

1. Put a small bug into the engine and see which kind of test finds it first. Try five different bugs.
2. Find a bug that **no** test catches. Then write that test. (This is a real contribution to the project.)

## Questions

1. What kind of bug can a differential test never find?
2. Why use a fixed seed?
3. Why can AddressSanitizer not find a use-after-release in our pool?
