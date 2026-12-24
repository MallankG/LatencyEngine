# 012: Templates instead of virtual functions

## Problem

The engine must hand each event to somebody: a queue, a test, a benchmark. The ITCH parser must hand each message to somebody: a book, a counter, a printer. How does the general code call the specific code?

## Options

**Dispatch** means choosing which function to run. Static dispatch chooses when compiling. Dynamic dispatch chooses while running.

| Option | Good | Bad |
|---|---|---|
| Virtual function | Familiar; can swap at run time; one copy of the code | An indirect call the compiler usually cannot inline |
| `std::function` | Accepts any callable | Indirect call; may allocate memory |
| Return a `std::vector<Event>` | Very simple to use | Allocation, and nobody sees the first event until the last is ready |
| Function pointer + `void*` | Plain C style | Not inlined; not type safe |
| **Template parameter** | Direct call, can be inlined | Code must be in headers; slower builds; long error messages |

## Choice

`MatchingEngine::process(command, emit)` takes `emit` as a template parameter. `itch::parse(p, len, handler)` takes the handler the same way. Callers pass a lambda or an object with the right functions.

## Why

The gain is not mainly the call itself. It is **inlining**: copying the function body into the caller. After that the compiler can see both sides. It can keep values in registers and remove work nobody uses, such as filling event fields that the handler ignores.

## What it costs us

- The templates must be visible to every user, which is one reason the library is header-only ([020](020-header-only.md)).
- Each different handler makes another copy of the machine code.
- The required functions of a handler are listed in a comment, not in an interface class. If you forget one, the compiler error can be hard to read.

## When it would be the wrong choice

When the choice really is made at run time (for example, loading a plugin from a config file). When the function does a lot of work, so the call cost is lost in it. Or when build time matters more than nanoseconds.

## How to check it

Look at the machine code: `objdump -d --no-show-raw-insn <program>` and search for indirect calls (`call *`) in the hot loop. Or write a version with a virtual `emit`, and compare the two on the same command stream.
