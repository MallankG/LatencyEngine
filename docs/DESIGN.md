# Code conventions, on one page

These rules describe how the code in this repository is written. "Hot path" means code that runs for every order or every packet. "Cold path" means everything else.

## Names

| Thing | Style | Example |
|---|---|---|
| Type | `CapitalWords` | `SideLadder` |
| Function, variable | `small_words` | `best_key` |
| Private member | trailing underscore | `free_head_` |
| Constant | `k` + `CapitalWords` | `kPennyTick` |
| Macro | `LE_` prefix, only when C++ has no other way | `LE_UNLIKELY` |
| File | same idea as its main type | `spsc_queue.hpp` |

Everything is in namespace `le`, with `le::itch` and `le::net` inside it. Formatting is done by `clang-format`.

## Comments

- Say **why**, not what. The code already says what.
- Put rules the compiler cannot check next to the code: preconditions, invariants, "producer thread only".
- Explain a trick once, where it is used.
- Do not write numbers that nobody measured.

## Types and memory

- Use the names in [types.hpp](../engine/include/le/common/types.hpp): `Price`, `Qty`, `OrderId`. Never use floating point for a price.
- Widen to 64 bits before you multiply price and quantity.
- Structs that go through queues, files or sockets are trivially copyable. A `static_assert` fixes their size.
- Read bytes from the network with `memcpy`. Never cast a pointer to another type and read through it.
- One object owns each resource and frees it in its destructor (`Fd`, `MappedArray`).

## Hot path rules

1. No `new`, no `malloc`, no container that grows. Known exceptions are listed in the [PRD](PRD.md#6-non-functional-requirements) (NFR-4).
2. No locks. Threads talk only through `SpscQueue`.
3. No exceptions. Return a small result instead.
4. No printing. Count things and print the counts at the end.
5. No virtual calls. Pass a callable as a template parameter.
6. Move rare work into a separate `LE_COLD` function.
7. Use `LE_LIKELY` and `LE_UNLIKELY` only when it is obvious which way is rare.
8. The matching engine reads no clock and no random numbers. That keeps it repeatable.

On the cold path, choose the clearest code. Standard containers are welcome.

## Errors

| Kind of error | What to do | Example |
|---|---|---|
| Setup fails (socket, file, memory) | Throw. `app::run` prints one line and exits with code 1 | `net::throw_errno` |
| Bad options from the user | Print a clear message, exit with code 2 | `Args::fail` |
| Bad data from the network | Return a status, count it, go on or hang up | `ParseResult::BadLength` |
| A command that breaks the rules | Send `Rejected` with a reason. Change nothing | `Reason::BadPrice` |
| Full queue, pool or buffer | Return `false` or `kNil`. The caller decides | `try_push` |
| A bug (broken invariant) | Find it in tests, not at run time | `check_invariants` |

Check input once, at the edge. The code behind the edge may trust it.

## Tests and changes

- A matching rule exists twice: in `MatchingEngine` and in `ReferenceEngine`. Change both.
- A bug fix comes with a test that fails without it.
- Random tests use fixed seeds, so that a failure can be repeated.
- A change that claims to be faster comes with numbers from before and after.
- Warnings are on (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion`). Keep the build free of them (`-DLE_WERROR=ON`).
- A new design choice gets a page in [decisions](architecture/README.md#index-of-decisions).
