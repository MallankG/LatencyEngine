# Benchmarks

Everything here was measured. Raw output is in [scripts/numbers](../scripts/numbers). Read [chapter 10](../learning/10-measuring-honestly.md) first if percentiles are new to you.

## Conditions

| | |
|---|---|
| Machine | Cloud virtual machine, 4 vCPUs, Intel Xeon 2.1 GHz, 15 GB RAM |
| Software | Ubuntu 24.04, gcc 13.3, `-O3 -march=native` |
| Date | 2026-12-25 |
| Data | Synthetic and seeded ([order_flow.hpp](../include/le/baseline/order_flow.hpp)), except the Nasdaq section |

**What this means for the numbers:**

- A shared virtual machine is noisy. Other customers and the hypervisor can interrupt us. p99.9 and max mostly show that, not our code.
- There were no hardware counters (`perf`), so explanations about cache misses come from timing, not from direct proof.
- Compare rows within a table. Do not compare these numbers with somebody else's machine.
- Reading the timer costs about 25 ns, and that is **included** in every percentile.

Repeat it all (about 5 minutes):

```bash
./scripts/bench.sh
```

## Matching engine

`bench_match`: one million commands: new orders, cancels and replaces. The reference is the simple engine made of `std::map` and `std::list`.

| Resting orders | Stocks | MatchingEngine | Reference | Faster by |
|---|---|---|---|---|
| 1,000 | 1 | **24.6 ns** per command | 85.5 ns | 3.5x |
| 10,000 | 10 | **26.1 ns** | 109.7 ns | 4.2x |
| 100,000 | 100 | **41.3 ns** | 275.4 ns | 6.7x |
| 100,000 | 1,000 | **72.7 ns** | 475.2 ns | 6.5x |

Each command timed on its own, with 100,000 orders in 100 stocks:

| Command | Ours p50 | Ours p99 | Reference p50 | Reference p99 |
|---|---|---|---|---|
| New, rests | 58 ns | 154 ns | 154 ns | 647 ns |
| New, trades | 90 ns | 268 ns | 413 ns | 1,554 ns |
| Cancel | 87 ns | 223 ns | 601 ns | 1,241 ns |
| Replace | 105 ns | 274 ns | 685 ns | 1,683 ns |

The gap grows with the book. That is what you expect if the cost is cache misses: the reference follows more pointers, and fewer of them are in cache.

## Rebuilding books from ITCH

`bench_itch`: 5 million messages, 2,000 stocks, 500,000 live orders.

| | ns per message | Messages per second |
|---|---|---|
| Parsing only, no book | 15.3 | 65 million |
| `MarketBook`, no prefetch | 263.6 | 3.8 million |
| `MarketBook`, two-step prefetch (8 then 4) | **124.6** | **8.0 million** |
| `std::unordered_map` + `std::map` | 895.4 | 1.1 million |

With only 10 stocks and 2,000 orders, prefetching made it **slower**: 33 ns without, 44 ns with. Everything already fits in cache, so the hints are wasted work. See [decision 019](architecture/decisions/019-prefetch-lookahead.md).

### Real Nasdaq data

One full trading day, 30 December 2019: all 8,906 stocks, 268.7 million messages, 8.25 GB. It is a free sample file from [emi.nasdaq.com](https://emi.nasdaq.com/ITCH/).

| | ns per message | Messages per second | Whole day |
|---|---|---|---|
| Two-step prefetch (two runs) | 112.5 and 131.4 | 8.9 and 7.6 million | 30 and 35 s |
| No prefetch (one run) | 206.4 | 4.8 million | 55 s |

The correctness result matters more than the speed: no unreadable message, no order we did not know, no contradiction, and **0 orders left at the end of the day**. After the close every order must be gone, so one missed message would show up here.

To repeat it, download and unpack a file whose name contains `ITCH50`, then:

```bash
./build/apps/le_itch_replay --file=data/12302019.itch --max-orders=16000000
```

## Queue between two threads

`bench_queue`

| | 8-byte items | 64-byte events | Round trip p50 | Round trip p99 |
|---|---|---|---|---|
| `SpscQueue` | **9.7 ns** per item | **61 ns** | **838 ns** | **1,219 ns** |
| Simple ring, shared cache line, `seq_cst` | 173 ns | 212 ns | 1,226 ns | 1,729 ns |
| `std::mutex` + `std::deque` | 195 ns | 245 ns | 3,169 ns | 31,451 ns |

A round trip is two hand-overs, so one costs about 420 ns here. That is slow compared with a physical desktop CPU, and probably comes from the virtual machine and the server's core-to-core network.

## Order ID lookup

`bench_idmap` with one million IDs:

| | insert | find | take (find and remove) |
|---|---|---|---|
| `IdMap` | **35 ns** | **20 ns** | **68 ns** |
| `std::unordered_map` | 138 ns | 88 ns | 403 ns |

## The whole system

`scripts/demo.sh`: exchange, market maker and random traders at 20,000 orders per second, over real sockets on one machine.

| Measured | p50 | p99 |
|---|---|---|
| Matching thread: command taken, all events queued | 0.24 µs | 3.0 µs |
| Trader: packet received, decision made | 0.37 µs | 18.4 µs |
| Trader: packet received, order sent (tick-to-trade) | 6.6 µs | 23.3 µs |
| Client: order sent, reply received | 17.7 µs | 273 µs |

Three honest remarks:

- **The kernel dominates.** Deciding takes 0.37 µs. Sending takes about 6 more. Making our own code faster would hardly change tick-to-trade. Kernel bypass would. See [decision 021](architecture/decisions/021-kernel-sockets.md).
- **Tick-to-trade starts when `recv` returns.** Time the packet spent in the kernel before that is not included. Measuring it needs a network card with timestamps.
- **The tails are bad.** The demo keeps 4 busy threads on 4 virtual CPUs, so nothing is left for the operating system.

## Things that did not work, or surprised us

- **One-step prefetching** (hash slot only) gave no reliable gain. The wait only moved to the next cache miss.
- **Prefetching inside the matching engine** made small books slower, so it is not there.
- **128 bytes instead of 64** between the queue's variables made no difference that we could measure here. We keep it as a precaution.
- **`std::map` is faster at only *reading* the best price** in a tight loop: 0.4 ns against 2.1 ns. It keeps a pointer to it. The ladder wins at adding and removing levels: 11 ns against 114 ns with 1,000 levels.
- **`IdMap` is not better in every column.** Timed one at a time, `std::unordered_map` has a lower p50 for insert (85 against 198 ns at one million), because it writes to fresh, neighbouring memory. Its p99 is about 3 times worse.
