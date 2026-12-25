# LatencyEngine

A small stock exchange and a trading system, written from scratch in C++20 for low latency.

The exchange takes orders over TCP, matches them, and sends every change out over UDP in Nasdaq's ITCH 5.0 format. The trader listens, rebuilds the order book, decides, checks its risk and answers with new orders. Packets get lost on purpose, and the system repairs itself.

It also has iceberg orders, auctions, logins, restart after a crash, a snapshot service for traders that join late, and an optional receive path that skips most of the kernel (`AF_XDP`).

```mermaid
flowchart LR
  C[Clients] -- orders, TCP --> IO
  subgraph Exchange
    IO[IO thread] -- lock-free queue --> M[Matching thread]
    M -- lock-free queue --> IO
    M --> J[(Journal)]
  end
  IO -- ITCH over UDP, feeds A and B --> T
  subgraph Trader
    T[Gap repair] --> B[Order book] --> S[Strategy] --> R[Risk checks]
  end
  R -- orders, TCP --> IO
```

## Why

To learn how low-latency systems really work, by building every part: memory layout, lock-free queues, binary protocols, loss recovery, and honest measurement. It is for learning. It does not connect to any real market, and the strategy makes no claim of profit.

## Results

Measured on a shared 4-vCPU cloud machine. Conditions, tails and failures are in [BENCHMARKS.md](docs/BENCHMARKS.md).

| | This project | Standard library version |
|---|---|---|
| Matching engine, 100,000 orders in 100 stocks | 41 ns per command | 275 ns |
| Cancel an order, p99, same book | 223 ns | 1,241 ns |
| Rebuild books from ITCH, 500,000 live orders | 8.0 million messages/s | 1.1 million/s |
| Pass an item between threads | 9.7 ns | 195 ns (mutex) |

It also replays a **full real Nasdaq trading day** (268.7 million messages, 8,906 stocks) in 30 to 35 seconds with no errors. See [BENCHMARKS.md](docs/BENCHMARKS.md#real-nasdaq-data).

## Run it

You need Linux with CMake, Ninja and gcc 13 or clang 18.

```bash
cmake -S . -B build -G Ninja && cmake --build build
```
```bash
./build/le_tests
```
```bash
./scripts/demo.sh
```

**On a Mac or Windows**, use Docker. This builds everything and runs the tests:

```bash
docker build -t latencyengine . && docker run --rm latencyengine
```

Run all tests again with the memory and thread checkers:

```bash
./scripts/check.sh
```

## Where to look

| Folder | What is in it |
|---|---|
| [learning/](learning/README.md) | **Start here to understand the project.** 14 chapters, exercises, [interview questions](learning/interview.md), and a plan to rebuild it yourself |
| [docs/PRD.md](docs/PRD.md) | Requirements, failure cases, and which test proves each requirement |
| [docs/architecture/](docs/architecture/README.md) | How it fits together, and 29 decision records with the options and tradeoffs |
| [docs/BENCHMARKS.md](docs/BENCHMARKS.md) | Numbers, and what did not work |
| `include/le/` | The code. Header-only |
| `labs/` | 7 tiny programs, each showing one hardware effect |
| `tests/`, `fuzz/`, `bench/`, `apps/` | Tests, fuzzers, benchmarks, programs |

## Ideas worth reading in the code

- [side_ladder.hpp](include/le/book/side_ladder.hpp): a price is an array index, and two bit scans find the best one.
- [spsc_queue.hpp](include/le/concurrent/spsc_queue.hpp): a queue between two threads without a lock, in about 60 lines.
- [id_map.hpp](include/le/memory/id_map.hpp): a hash map that deletes without leaving marks behind.
- [matching_engine.hpp](include/le/match/matching_engine.hpp): order ids that contain their own memory slot, so no lookup is needed.
- [test_matching_fuzz.cpp](tests/test_matching_fuzz.cpp): the fast engine and a simple one must agree on every event.

## What I learned

- Cache misses cost more than instructions. Changing the memory layout helped more than clever code.
- Measure before believing. My first prefetching idea sounded right and did nothing.
- After the code is fast, the kernel's network stack is most of the delay.
- A simple second version is the best test for a complicated first one.

## Known limits

No encryption: login secrets travel as plain text, so use it only on a trusted network. A power loss can lose the newest commands. The kernel bypass was tested on a virtual cable, never on a real network card. The full list is in the [PRD](docs/PRD.md) and [SECURITY.md](docs/SECURITY.md).
