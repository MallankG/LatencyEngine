# 030: The same C++ in a web page

## Problem

To see the project work, somebody needs Linux, a compiler and five terminals. Most people will not do that. A web page would show it in seconds, but the exchange uses sockets, threads and a memory-mapped file, and a browser has none of these in the usual form.

## Options

| Option | Good | Bad |
|---|---|---|
| Run the real programs on a server, the page only shows them | Everything is real | Costs money, must be protected, and all visitors share one market or need one each |
| Write the engine again in JavaScript | Easy to put in a page | It would show a copy, not this project. Two versions to keep equal |
| Compile everything with Emscripten's threads and fake sockets | Little new code | Needs special headers, and the timing would be different on every run |
| **Compile the core to WebAssembly, and simulate what is around it** | The interesting code is the real one. No server. Runs can be repeated | The network, the clock and the journal file are not the real ones |

## Choice

Everything that has no socket and no thread is compiled as it is: engine, ITCH, MoldUDP64 framing and repair, `MarketBook`, `make_quotes`, `RiskGate`. Three files got a small branch for the browser: the platform check, the clock and `MappedArray`.

[simulator.hpp](../../../engine/include/le/demo/simulator.hpp) puts a market around it, in one thread and in **simulated time**. Orders, reports, packets and requests wait in queues until their arrival time. `step(ms)` moves the clock forward and handles whatever is due. Losing a packet means not putting it into the queue. A crash deletes the engine and keeps only the list of commands.

[replay.hpp](../../../engine/include/le/demo/replay.hpp) plays an ITCH file by its own time stamps. Jumping back starts again from the first message, which takes about 30 ms for the made-up day.

The page runs the C++ in a Web Worker, so drawing and matching do not wait for each other. State travels as JSON text, about 5 KB, 15 times a second.

**Real data.** Nasdaq publishes sample days, but we found no terms that allow us to publish them again. So the page comes with a made-up day in the same format, made by the same engine, and says so. The page cannot load the files from Nasdaq itself either: Nasdaq's server does not send the header that lets another website read them (CORS). So the visitor downloads a day and opens it. The page unpacks it piece by piece, keeps up to 5 stocks until 9:45 ([cut.hpp](../../../engine/include/le/itch/cut.hpp)) and then stops reading, so the first part of a file is enough. On our test machine it read 23.6 million messages of 30 December 2019 in about 3 seconds. Nothing leaves the visitor's computer.

**Estimated trades.** Old orders cannot react to ours. So the market maker in the replay counts a fill only when the market traded at a price *worse* than its quote. That leaves out fills at exactly our price, which depend on the place in the queue.

## Why

The part worth showing is the real code, and the page can prove it: one fixed run must give the same hashes on Linux and in the browser.

## What it costs us

- The generated `engine.wasm` is in the repository, because the web host has no Emscripten. If somebody changes the C++ and forgets to build it again, the page is old. The tests notice this only if the fixed run changes.
- No speed can be shown in the page. A browser's clock is too coarse, on purpose. The page shows numbers measured on Linux and says so.
- The market maker is simpler than the one in `le_trader`.
- Simulated traders are random. Nothing here says anything about real profit.

## When it would be the wrong choice

If visitors should trade with each other. Then there must be one exchange on a server.

## How to check it

`DemoGolden.SameResultEverywhere` in [test_demo.cpp](../../../engine/tests/test_demo.cpp) and `gives exactly the same result as Linux` in [engine.test.ts](../../../frontend/tests/unit/engine.test.ts) compare with the same numbers. `DemoSimulator.ManyCrashesWithLoss` crashes the exchange 60 times on a bad network and then compares the books.
