# Benchmarks

Everything here was measured. Raw output is in [scripts/numbers](../engine/scripts/numbers). Read [chapter 10](../learning/10-measuring-honestly.md) first if percentiles are new to you.

## Conditions

| | |
|---|---|
| Machine | Cloud virtual machine, 4 vCPUs, Intel Xeon 2.1 GHz, 15 GB RAM |
| Software | Ubuntu 24.04, gcc 13.3, `-O3 -march=native` |
| Date | 2026-12-25 |
| Data | Synthetic and seeded ([order_flow.hpp](../engine/include/le/baseline/order_flow.hpp)), except the Nasdaq section |

**What this means for the numbers:**

- A shared virtual machine is noisy. Other customers and the hypervisor can interrupt us. p99.9 and max mostly show that, not our code.
- There were no hardware counters (`perf`), so explanations about cache misses come from timing, not from direct proof.
- Compare rows within a table. Do not compare these numbers with somebody else's machine.
- Reading the timer costs about 25 ns, and that is **included** in every percentile.

None of this was measured in a browser. The web page runs the same code, but a browser's clock is too coarse to time single orders.

Repeat it all, from the `engine/` folder (about 5 minutes):

```bash
./scripts/bench.sh
```

## Matching engine

`bench_match`: one million commands: new orders, cancels and replaces. The reference is the simple engine made of `std::map` and `std::list`.

| Resting orders | Stocks | MatchingEngine | Reference | Faster by |
|---|---|---|---|---|
| 1,000 | 1 | **25.0 ns** per command | 92.1 ns | 3.7x |
| 10,000 | 10 | **26.6 ns** | 114.3 ns | 4.3x |
| 100,000 | 100 | **42.4 ns** | 255.7 ns | 6.0x |
| 100,000 | 1,000 | **101.0 ns** | 570.6 ns | 5.6x |

The last row changes a lot between runs: from 63 to 119 ns within this one. Its data does not fit in our share of the cache, so it depends on what the neighbours on the machine do.

**What icebergs and auctions cost normal orders:** about 0 to 2 ns per command, comparing the best runs of the old and the new engine. That is close to the noise. In some rounds the whole machine became up to twice as slow, for both versions.

Each command timed on its own, with 100,000 orders in 100 stocks:

| Command | Ours p50 | Ours p99 | Reference p50 | Reference p99 |
|---|---|---|---|---|
| New, rests | 57 ns | 190 ns | 153 ns | 548 ns |
| New, trades | 96 ns | 285 ns | 354 ns | 1,440 ns |
| Cancel | 96 ns | 236 ns | 445 ns | 967 ns |
| Replace | 111 ns | 291 ns | 540 ns | 1,462 ns |

The gap grows with the book. That is what you expect if the cost is cache misses: the reference follows more pointers, and fewer of them are in cache.

## Rebuilding books from ITCH

`bench_itch`: 5 million messages, 2,000 stocks, 500,000 live orders. Measured with version 1.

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

These are runs of version 1. Version 2 was checked again on the first 31.6 million messages of the same file: 118.4 ns each, no errors.

The correctness result matters more than the speed: no unreadable message, no order we did not know, no contradiction, and **0 orders left at the end of the day**. After the close every order must be gone, so one missed message would show up here.

To repeat it, download and unpack a file whose name contains `ITCH50`, then, from the `engine/` folder:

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

`engine/scripts/demo.sh`: exchange, market maker and random traders at 20,000 orders per second, over real sockets on one machine.

| Measured | p50 | p99 |
|---|---|---|
| Matching thread: command taken, all events queued | 0.39 µs | 10.6 µs |
| Trader: packet received, decision made | 0.50 µs | 4.6 µs |
| Trader: packet received, order sent (tick-to-trade) | 7.3 µs | 38.0 µs |
| Client: order sent, reply received | 15.7 µs | 1,100 µs |
| Trader: message missing, then repaired | 52 µs | 249 µs |

Did the new features make the trader slower? Five runs each, old and new taking turns, median of the five p50 values:

| | Version 1 | Version 2 |
|---|---|---|
| Packet received, decision made | 0.35 µs | 0.42 µs |
| Packet received, order sent | 6.8 µs | 5.8 µs |

The decision became a little slower. The time until the order is sent moves by more than that from run to run, so we cannot claim a difference there.

**One measurement was wrong before.** When a packet made the trader change both quotes, the second one was timed too, although it had waited for the first send (about 5 µs). Now only the first order after a packet counts. Older decision times, above all their p99, are therefore not comparable. The table above uses the corrected clock for both versions.

Honest remarks:

- **The kernel dominates.** Deciding takes about half a microsecond. Sending takes about 6 more. Making our own code faster would hardly change tick-to-trade. Kernel bypass would. See [decision 021](architecture/decisions/021-kernel-sockets.md).
- **Tick-to-trade starts when `recv` returns.** Time the packet spent in the kernel before that is not included. Measuring it needs a network card with timestamps.
- **The tails are bad.** The demo keeps 4 busy threads on 4 virtual CPUs, so nothing is left for the operating system.

## Losing packets on purpose

The demo with `DROP_A=10 DROP_B=10` throws away every 10th packet on both feeds. Version 1 asked again for everything after a gap. Version 2 keeps early packets and asks only for the holes ([decision 027](architecture/decisions/027-reorder-buffer.md)).

| | Runs | Gaps | Requests per gap | Messages sent again per gap |
|---|---|---|---|---|
| Version 1 | 2 | 11,730 and 13,087 | 1.2 to 1.5 | 2.5 to 3.1 |
| Version 2 | 3 | 12,022 to 13,849 | 1.0 | **1.1 to 1.2** |

A gap is closed after about 20 µs (p50).

## Receiving without the kernel's network code

`sudo scripts/xdp_bench.sh`, on a cable made of software, not on a real card. Our program gets a packet 1.1 µs earlier (p50, both at 10,000 and at 100,000 packets per second), and the receiving core works about 14 times less per packet: 66 instead of 938 ns. The table and its limits are in [decision 029](architecture/decisions/029-af-xdp-receive.md).

## Things that did not work, or surprised us

- **One-step prefetching** (hash slot only) gave no reliable gain. The wait only moved to the next cache miss.
- **Prefetching inside the matching engine** made small books slower, so it is not there.
- **128 bytes instead of 64** between the queue's variables made no difference that we could measure here. We keep it as a precaution.
- **`std::map` is faster at only *reading* the best price** in a tight loop: 0.4 ns against 2.1 ns. It keeps a pointer to it. The ladder wins at adding and removing levels: 11 ns against 114 ns with 1,000 levels.
- **`IdMap` is not better in every column.** Timed one at a time, `std::unordered_map` has a lower p50 for insert (85 against 198 ns at one million), because it writes to fresh, neighbouring memory. Its p99 is about 3 times worse.
