# 014: ITCH for market data, our own format for orders

## Problem

Programs must agree on the exact bytes they send. A multi-byte number can be stored with the biggest part first (**big-endian**) or the smallest part first (**little-endian**). x86-64 and arm64 Linux are little-endian. Many network formats are big-endian.

## Options

| Option | Good | Bad |
|---|---|---|
| Text (FIX, JSON) | Readable, easy to debug | Slow to parse; every number is converted from text |
| Protobuf and similar | Tools, versioning | Variable-length numbers, generated code, a dependency |
| SBE (Simple Binary Encoding) | Fixed layout, a finance standard | A schema compiler and more to learn |
| Nasdaq ITCH (data) and OUCH (orders) | Real formats with public specifications | Big-endian; OUCH has many fields we would ignore |
| **Our own fixed little-endian layout** | Copy the bytes and you have the struct | Nobody else speaks it |

## Choice

- **Market data: ITCH 5.0.** See [codec.hpp](../../../engine/include/le/itch/codec.hpp). The same parser can then read real Nasdaq files.
- **Orders: our own little-endian messages** over TCP. See [order_entry.hpp](../../../engine/include/le/net/order_entry.hpp). Each has a fixed size and is copied to and from a struct. The first byte is the type and the second is the size.

| Message | Direction | Type byte | Size |
|---|---|---|---|
| Login | client to exchange | `L` | 40 |
| Login accepted / rejected | exchange to client | `A` / `J` | 16 |
| Heartbeat | both | `H` | 8 |
| New | client to exchange | `N` | 32 |
| Cancel | client to exchange | `X` | 24 |
| Replace | client to exchange | `R` | 32 |
| Start auction / uncross | operator to exchange | `B` / `U` | 24 |
| Exec report | exchange to client | `E` | 48 |

There is no "owner" field. The exchange fills it in from the login, so a client cannot claim to be somebody else.

Both read numbers with `memcpy`, never by casting the pointer. A cast like `*(uint32_t*)p` is undefined behaviour in C++: the address may not be aligned, and the compiler is allowed to assume such reads do not happen. The compiler turns a small `memcpy` into one load instruction.

## Why

Real data is the best test for a book builder, so market data uses a real format. The byte swap this needs is one cheap instruction.

For orders, there is no real exchange to talk to. A plain format lets you see the ideas (framing, validation, sessions) without fields that have no meaning here.

Both formats have a known size for each type. So the check "is this message complete and the right length?" happens once, before any field is read.

## What it costs us

- Two formats and two sets of tests.
- No other software can send orders to this exchange.
- Fixed layouts are hard to change. A new field means a new version.
- The code refuses to compile on a big-endian machine.

## When it would be the wrong choice

If outside clients must connect, use a published protocol. If messages change often, use a format that supports versions.

## How to check it

All of these are in [test_itch.cpp](../../../engine/tests/test_itch.cpp):

- `Itch.EncodeThenParseGivesTheSameValues`: the round trip.
- `Itch.EncodersProduceTheDocumentedBytes`: compares with bytes written by hand. Encoding and decoding with the same mistake would pass the first test but not this one.
- `Itch.OnlyTheExactLengthIsAccepted` and `Itch.RandomBytesNeverCrash`: bad input. Run them with `-DLE_SANITIZE=address`. The `fuzz_itch` program goes further.
