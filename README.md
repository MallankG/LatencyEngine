# LatencyEngine

![The simulator in a browser: order book, price chart, trades and an order form](docs/images/simulator.png)

A small stock exchange and a trading system, written from scratch in C++20 for low latency.

**Try it:** [latencyengine.vercel.app](https://latencyengine.vercel.app). The engine runs inside the page, on made-up markets.

The exchange takes orders over TCP, matches them, and sends every change out over UDP in Nasdaq's ITCH 5.0 format. The trader listens, rebuilds the order book, decides, checks its risk and answers with new orders. Packets get lost on purpose, and the system repairs itself. Three exchanges can also work as one, so that trading goes on when a machine dies.

**Contents:** [Why](#why) · [Features](#features) · [Results](#results) · [In your browser](#in-your-browser) · [Quick start](#quick-start) · [Run each part yourself](#run-each-part-yourself) · [Three exchanges as one](#three-exchanges-as-one) · [How it works](#how-it-works) · [Testing](#testing) · [Where to look](#where-to-look) · [What I learned](#what-i-learned) · [Known limits](#known-limits) · [License](#license)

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

To learn how low-latency systems really work, by building every part: memory layout, lock-free queues, binary protocols, loss recovery, and honest measurement. The cluster asks the next question: how do machines agree when any of them may die? Raft is written from scratch here, without a library, because its hard parts stay invisible until one gets them wrong. It is for learning. It does not connect to any real market, and the strategy makes no claim of profit.

## Features

**Exchange**

- **Matching** by best price first, then oldest order first. Order types: limit, market, immediate-or-cancel, fill-or-kill, post-only, and iceberg (only a small part is visible). Orders can be cancelled and replaced.
- **Auctions:** orders collect without trading, then all trade at one price.
- **Accounts:** login, a rate limit per client, heartbeats, and orders that can survive a disconnect.
- **Journal:** every command is written to a file. Replaying it gives exactly the same state.
- **Restart after a crash** from that journal.

**Cluster mode**, off unless switched on

- **Three exchanges keep the same journal** with [Raft](https://raft.github.io/raft.pdf), written from scratch. An order counts when two of three have it. Only then is it matched and answered.
- **If the leader dies, the others vote in a new one.** Clients switch over by themselves, and the market data goes on where it stopped.
- **An order that is sent again never trades twice.**
- **With two of three gone, trading stops.** One copy alone cannot know whether the others are dead or out of reach.

**Market data**

- **ITCH 5.0**, the message format that Nasdaq publishes, sent over two identical UDP feeds. If one loses a packet, the other usually has it.
- **Repair:** if both lose it, the receiver asks only for the missing messages.
- **Snapshots:** a trader that joins late gets the current books instead of the whole day.
- **Kernel bypass**, optional: `AF_XDP` skips most of the kernel's network code when receiving.

**Trader**

- A small **market maker**: it always offers to buy a bit below and sell a bit above the fair price.
- **Risk checks** before every order: size, position, distance from the market, message rate, and a kill switch.
- It pulls its quotes when its data is incomplete, or during an auction.

## Results

Measured on a shared 4-vCPU cloud machine. Conditions, tails and failures are in [BENCHMARKS.md](docs/BENCHMARKS.md).

| | This project | Standard library version |
|---|---|---|
| Matching engine, 100,000 orders in 100 stocks | 42 ns per command | 256 ns |
| Cancel an order, p99, same book | 236 ns | 967 ns |
| Rebuild books from ITCH, 500,000 live orders | 8.0 million messages/s | 1.1 million/s |
| Pass an item between threads | 9.7 ns | 195 ns (mutex) |

**Cluster mode**, three copies on that same machine, order to reply (half of all orders are faster than this):

| One exchange | Three, not waiting for disks | Three, waiting for the disk on each |
|---|---|---|
| 11 µs | 17 µs | 95 to 106 µs |

After the leader dies, a new one is elected in **186 ms** on average. We also repeated the Raft paper's own crash test, with much shorter waiting times. The paper has 35 ms on average, **we have 80 ms**. [Why, and all other numbers](docs/BENCHMARKS.md#three-exchanges-instead-of-one).

It also replays a **full real Nasdaq trading day** (268.7 million messages, 8,906 stocks) in 30 to 35 seconds with no errors. See [BENCHMARKS.md](docs/BENCHMARKS.md#real-nasdaq-data).

## In your browser

The same C++ also runs inside a web page, with no server behind it:

- **Simulator:** trade against simulated traders, and drag your waiting orders in the price chart. A live map shows the messages between exchange and trader: unplug a cable, or switch the exchange off. A short walkthrough and six things to try lead you through it.
- **Cluster:** three exchanges with the real Raft code, slowed down so that you can watch the messages. Switch one off, and the market goes on.
- **Nasdaq replay:** plays a market data file message by message. Switch between demo data (a made-up day) and a past Nasdaq day, which you download from Nasdaq and open in the page. Not live.
- **How it works:** a short tour, and a check that your browser gets exactly the same result as Linux.

![The Nasdaq replay page playing a made-up day: twelve invented companies, the rebuilt order book, the price chart and what the engine did](docs/images/nasdaq-replay.png)

It is built with React and [shadcn/ui](https://ui.shadcn.com). You need Node 22 or newer:

```bash
cd frontend && npm ci && npm run dev
```

The compiled engine is in the repository. After changing the C++, build it again with `engine/wasm/build.sh` (needs [Emscripten](https://emscripten.org/docs/getting_started/downloads.html)).

## Quick start

You need Linux with CMake, Ninja and gcc 13 or clang 18. **All commands from here on run in the `engine/` folder:**

```bash
cd engine
```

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

The demo starts the exchange, a market maker and random traders, loses packets on purpose, and prints what it measured. It must end with `replay matches the live exchange`.

## Run each part yourself

Use one terminal per program. Every program explains its options with `--help`.

**1. Create the accounts.** One line each: id, name, secret, and `operator` for the one who runs auctions.

```bash
(umask 077
{ echo "1 maker $(openssl rand -hex 16)"
  echo "2 late $(openssl rand -hex 16)"
  echo "9 floor $(openssl rand -hex 16) operator"
  for i in 100 101 102 103; do echo "$i random$i $(openssl rand -hex 16)"; done
} > accounts.txt)
```

**2. Start the exchange, and the snapshot service right after it.**

```bash
./build/apps/le_exchange --accounts=accounts.txt --journal=day.journal
```
```bash
./build/apps/le_snapshot
```

**3. Start the market maker, then the random traders.**

```bash
./build/apps/le_trader --accounts=accounts.txt --account=1
```
```bash
./build/apps/le_loadgen --accounts=accounts.txt --seconds=30 --linger=60
```

**4. Join late with a snapshot.**

```bash
./build/apps/le_trader --accounts=accounts.txt --account=2 --snapshot=127.0.0.1:31004 --seconds=5
```

**5. Run an auction.**

```bash
./build/apps/le_admin auction-start AAPL --accounts=accounts.txt
```
```bash
./build/apps/le_admin uncross AAPL --accounts=accounts.txt
```

**6. Crash the exchange, then bring it back.** It prints how many commands it recovered.

```bash
pkill -9 -x le_exchange
```
```bash
./build/apps/le_exchange --accounts=accounts.txt --journal=day.journal --recover=1
```

After a normal stop with Ctrl-C, check that the journal gives the same state twice:

```bash
./build/apps/le_journal_replay --journal=day.journal
```

**Play a real day in the web page.** The tab "Nasdaq replay", then "Past Nasdaq day", opens Nasdaq's `.gz` files as they are, and shows the download command. To play later than 9:45, cut a small file yourself and open that:

```bash
gunzip -c 12302019.NASDAQ_ITCH50.gz | ./build/apps/le_itch_cut --stocks=AAPL,MSFT --until=11 --out=small.itch
```

**Build books from a market data file.** Make one, or use a real [Nasdaq sample](https://emi.nasdaq.com/ITCH/):

```bash
./build/apps/le_itch_gen --out=synthetic.itch
```
```bash
./build/apps/le_itch_replay --file=synthetic.itch
```

**Use the library in another project.** Then only the headers come along: no programs, benchmarks or tests get built (`LE_LIBRARY_ONLY` changes that).

```cmake
include(FetchContent)
FetchContent_Declare(latencyengine
  GIT_REPOSITORY https://github.com/MallankG/LatencyEngine SOURCE_SUBDIR engine
  GIT_TAG <commit>)
FetchContent_MakeAvailable(latencyengine)
target_link_libraries(my_program PRIVATE le)
```

## Three exchanges as one

Each copy gets the same list of addresses and its own number, files and ports. For the very first start add `--new-cluster=1`. This starts all three on one computer:

```bash
for n in 0 1 2; do
  ./build/apps/le_exchange --cluster=127.0.0.1:31080,127.0.0.1:31081,127.0.0.1:31082 --node=$n \
    --new-cluster=1 --journal=copy$n.journal --spin=0 \
    --tcp=127.0.0.1:3109$n --retransmit=127.0.0.1:3107$n &
done
```

Clients get all three addresses and find the leader:

```bash
./build/apps/le_loadgen --tcp=127.0.0.1:31090,127.0.0.1:31091,127.0.0.1:31092 --seconds=20 &
```

Kill any of them while it trades. To bring it back, start it again without `--new-cluster=1`:

```bash
pkill -9 -f -- --node=0
```

Stop the rest with `pkill -x le_exchange`.

**Two ways to be sure.** By default a copy confirms an order when it is in the memory of that machine. Orders then survive any number of crashed programs, and one machine without power. They do not survive if **all** machines lose power at once. With `--wait-for-disk=1` a copy confirms only what is on its disk. Then nothing is lost even in that case, and each order takes about six times as long.

Or let a program do the killing, at random and under load, and check every reply afterwards:

```bash
./build/apps/le_cluster_lab --seconds=10
```

## How it works

What happens to one order:

1. The **IO thread** reads it from TCP, checks the login and the limits, and puts it in a queue.
2. The **matching thread** takes it out, writes it to the journal, and matches it. It does nothing else, so nothing slows it down.
3. The results go back through a second queue. The IO thread answers the client and sends the change to everybody over UDP.
4. The **trader** checks that no message is missing, updates its own order book, decides, checks its risk, and sends an order. All of this happens in one thread.

What makes it fast:

| Idea | Why it helps |
|---|---|
| A price is an array index, and a bitmap marks the used ones | Finding the best price is two bit scans, not a tree walk |
| Memory for orders is reserved at the start | No `malloc` while matching |
| Queues without locks | No thread waits for another |
| Threads that never sleep | Waking up a thread costs microseconds |
| Asking for memory early (prefetching) in the feed handler | It is already in the cache when needed |

Each choice has a page with the other options, the costs, and when it would be wrong: [39 decision records](docs/architecture/README.md#index-of-decisions).

## Testing

359 C++ tests pass with GCC, with Clang, and under the memory checkers (ASan, UBSan) and the thread checker (TSan).

| Kind | What it does |
|---|---|
| Two engines | A simple second engine gets the same random orders. Every event must be equal |
| Fuzzing | Random and damaged bytes go into the parsers and the engine |
| Simulated cluster | Thousands of random runs with crashes, power failures, and messages that are lost, late, doubled or out of order. The same seed repeats a failure exactly. No agreed order may be lost, and all books must be equal |
| Planted bugs | 14 known mistakes, such as voting twice, are built in on purpose. The tests must notice every one |
| Real kills | Three real exchanges are killed at random under load. Every reply that a client got must match the surviving journal, once |
| Whole system | Icebergs, auctions, lost packets and a crash together. All books must agree, and no share or dollar may appear or vanish |
| Real data | A full Nasdaq day must end with no errors and no orders left over |
| Web page | A fixed market must give the same result on Linux and in WebAssembly. A real browser clicks through every tab, as a computer and as a phone |

Run everything with all checkers. This takes several minutes:

```bash
./scripts/check.sh
```

Repeat the benchmarks:

```bash
./scripts/bench.sh
```

Test the web page, from the `frontend/` folder:

```bash
npm test && npx playwright install chromium && npm run e2e
```

## Where to look

| Folder | What is in it |
|---|---|
| [learning/](learning/README.md) | **Start here to understand the project.** 16 chapters, exercises, and a plan to rebuild it yourself |
| [docs/PRD.md](docs/PRD.md) | Requirements, failure cases, and which test proves each requirement |
| [docs/architecture/](docs/architecture/README.md) | How it fits together, and 39 decision records with the options and tradeoffs |
| [docs/BENCHMARKS.md](docs/BENCHMARKS.md) | Numbers, and what did not work |
| `engine/include/le/` | The C++ code. Header-only |
| `engine/labs/` | 7 tiny programs, each showing one hardware effect |
| `engine/tests/`, `fuzz/`, `bench/`, `apps/` | Tests, fuzzers, benchmarks, programs |
| `engine/wasm/` | What the web page can call, and how it is compiled |
| `frontend/` | The web page: React, TypeScript, Tailwind and shadcn/ui |

## Ideas worth reading in the code

- [side_ladder.hpp](engine/include/le/book/side_ladder.hpp): a price is an array index, and two bit scans find the best one.
- [spsc_queue.hpp](engine/include/le/concurrent/spsc_queue.hpp): a queue between two threads without a lock, in about 60 lines.
- [id_map.hpp](engine/include/le/memory/id_map.hpp): a hash map that deletes without leaving marks behind.
- [matching_engine.hpp](engine/include/le/match/matching_engine.hpp): order ids that contain their own memory slot, so no lookup is needed.
- [test_matching_fuzz.cpp](engine/tests/test_matching_fuzz.cpp): the fast engine and a simple one must agree on every event.
- [raft/node.hpp](engine/include/le/raft/node.hpp): Raft without a clock, a file or a socket, so that a test can play the whole world around it.

## What I learned

- Cache misses cost more than instructions. Changing the memory layout helped more than clever code.
- Measure before believing. My first prefetching idea sounded right and did nothing.
- After the code is fast, the kernel's network stack is most of the delay.
- Code that reads no clock and no random numbers runs the same everywhere, even in a browser.
- A simple second version is the best test for a complicated first one.
- A test that never fails proves nothing. With 14 bugs planted on purpose, the first simulation missed three of them.
- Rare bugs need many runs. The simulation found a real mistake in the Raft code only after about 2,000 runs: one copy could stay behind forever.
- A copy that forgot something it had confirmed is more dangerous than one that is dead.
- The way of writing to the disk mattered more than the disk: 1,900 µs per order through a mapped file, about 105 µs with plain writes.

## Known limits

No encryption: login secrets travel as plain text, so use it only on a trusted network. A power loss can lose the newest commands, unless a cluster waits for its disks. In the cluster, the journal is never shortened, a lost disk cannot be replaced while running, and the copies trust each other's addresses. It was tested only as programs on one computer, not on three machines. The kernel bypass was tested on a virtual cable, never on a real network card. The full list is in the [PRD](docs/PRD.md) and [SECURITY.md](docs/SECURITY.md).

## License

[MIT](LICENSE)
