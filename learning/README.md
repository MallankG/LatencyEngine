# Learn LatencyEngine

This folder teaches you the project from zero. You need basic C++ and data structures. You do not need to know anything about trading, networks or CPU caches.

## How to use it

Do the chapters in order. For each one:

1. **Read** the chapter (15 to 30 minutes).
2. **Run** the lab it names, and guess the result before you look.
3. **Open the real code** it points to and find what the chapter described.
4. **Do the exercises.** "Break it" exercises are the most useful: change the code, watch a test fail, understand why.
5. **Answer the questions** at the end without looking. Answers are in [answers.md](answers.md).

You own the project once you can rebuild a part with the file closed. [rebuild-it.md](rebuild-it.md) is a plan for that.

| # | Chapter | You will understand | Lab |
|:--|:---|:---|:---|
| 1 | [Why computers are slow](01-why-computers-are-slow.md) | Caches, cache lines, branches, page faults | lab01, lab03, lab07 |
| 2 | [The C++ you need](02-the-cpp-you-need.md) | RAII, moves, templates, layout, undefined behaviour | |
| 3 | [How a market works](03-how-a-market-works.md) | Bids, asks, order types, market makers | |
| 4 | [The order book](04-the-order-book.md) | The ladder, the bitmap, the moving window | lab05 |
| 5 | [Memory without malloc](05-memory-without-malloc.md) | Pools, indices, the hash map | lab04 |
| 6 | [The matching engine](06-the-matching-engine.md) | Price-time priority, order ids, determinism | |
| 7 | [Threads without locks](07-threads-without-locks.md) | Atomics, acquire/release, false sharing, the queue | lab02, lab06 |
| 8 | [Bytes on the wire](08-bytes-on-the-wire.md) | ITCH, UDP, TCP, lost packets | |
| 9 | [The whole system](09-the-whole-system.md) | Threads, back-pressure, crashes, the trader | |
| 10 | [Measuring honestly](10-measuring-honestly.md) | Percentiles, timers, common lies | lab04 |
| 11 | [Proving it is correct](11-proving-it-is-correct.md) | Differential tests, fuzzing, sanitizers | |
| 12 | [Icebergs and auctions](12-icebergs-and-auctions.md) | Hidden size, one fair price | |
| 13 | [Coming back after a crash](13-coming-back-after-a-crash.md) | Identity, recovery, joining late | |
| 14 | [Skipping the kernel](14-skipping-the-kernel.md) | Kernel bypass with AF_XDP | `xdp_bench.sh` |
| 15 | [The same code in a browser](15-the-same-code-in-a-browser.md) | WebAssembly, simulated time, proving that two builds agree | The web page |
| 16 | [Three machines that agree](16-three-machines-that-agree.md) | Raft, majorities, sending twice and trading once, planted bugs | `le_cluster_sim`, `le_cluster_lab` |

## Run the labs

The C++ is in the `engine/` folder. All commands in this course run there:

```bash
cd engine
```

```bash
cmake -S . -B build -G Ninja && cmake --build build
```
```bash
./build/labs/lab01_cache_latency
```

## Suggested pace

About 10 hours a week: chapters 1 to 3 in week 1, 4 and 5 in week 2, 6 in week 3, 7 in week 4, 8 and 9 in weeks 5 and 6, 10 and 11 in week 7, 12 to 15 in week 8, 16 in week 9. Then start [rebuild-it.md](rebuild-it.md).

Why each design was chosen over the alternatives is in [docs/architecture](../docs/architecture/README.md). The chapters explain *how things work*. The decision records explain *why this and not that*.
