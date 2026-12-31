# Architecture

This page shows how the parts fit together. Each design choice has its own short page in [decisions](decisions/), and the [index](#index-of-decisions) is at the end. The requirements are in the [PRD](../PRD.md). To learn the ideas from zero, start with the [learning folder](../../learning/README.md).

## The big picture

There are two main programs. The **exchange** accepts orders, matches buyers with sellers, and tells everybody what changed. The **trader** listens to those changes and sends orders back.

```mermaid
flowchart LR
  subgraph Clients
    T[le_trader<br/>market maker]
    L[le_loadgen<br/>random traders]
  end
  subgraph Exchange[le_exchange]
    IO[IO thread<br/>all sockets]
    M[Matching thread<br/>MatchingEngine]
    J[(Journal<br/>mmap file)]
    IO -- "Command queue (SPSC)" --> M
    M -- "Event queue (SPSC)" --> IO
    M -- append --> J
  end
  T -- "TCP orders" --> IO
  L -- "TCP orders" --> IO
  IO -- "TCP exec reports" --> T
  IO -- "TCP exec reports" --> L
  IO -- "UDP feed A" --> T
  IO -- "UDP feed B" --> T
  T <-. "UDP retransmit" .-> IO
  J -. "after the run, or --recover" .-> R[le_journal_replay]
  IO -- "UDP feeds" --> S[le_snapshot]
  S -. "current books, TCP" .-> T
  A[le_admin<br/>market operator] -- "auctions, TCP" --> IO
```

Two helpers run next to them. `le_snapshot` follows the feed and gives the current books to traders that join late. `le_admin` lets the market operator start and end an auction.

With `--cluster`, three exchanges work as one: see [Three exchanges as one](#three-exchanges-as-one).

Four smaller programs work on files:

| Program | Job |
|---|---|
| `le_journal_replay` | Runs a journal through a fresh engine twice and compares the results |
| `le_itch_gen` | Writes a synthetic market data file |
| `le_itch_cut` | Copies a few stocks out of a day file, for the web page |
| `le_itch_replay` | Builds all books from a market data file, as fast as possible. Works with real Nasdaq ITCH 5.0 files |

Two programs test the cluster: `le_cluster_sim` runs random stories in made-up time, and `le_cluster_lab` starts real exchanges and kills them.

## Threads

```
le_exchange                                      le_trader
+------------------+     +------------------+    +---------------------------+
| IO thread        |     | matching thread  |    | hot thread                |
|                  | cmd |                  |    |                           |
| 1 drain events   |---->| 1 empty backlog  |    | 1 read feed A, feed B     |
| 2 epoll, no wait |     | 2 pop a command  |    | 2 repair a gap if any     |
| 3 read orders    |     | 3 journal it     |    | 3 read exec reports       |
| 4 close sessions |<----| 4 match it       |    | 4 feed silent? pull quotes|
| 5 send reports   | evt | 5 push events    |    |                           |
| 6 heartbeat      |     |                  |    | book -> strategy -> risk  |
+------------------+     +------------------+    | -> send, inside 1 and 3   |
  + a main thread that sleeps                    +---------------------------+
```

Rules:

- **Each piece of data has one owner thread.** The only shared data are the two queues and three stop flags.
- **No hot thread sleeps**, and no hot thread waits for another one. See [010](decisions/010-two-threads-busy-polling.md).
- **The matching thread does no socket work.** It makes system calls only in rare cases: the first use of a ladder side (`mmap`), a page fault, or memory for a growing vector.

## Code map

| Folder | What is inside | Depends on |
|---|---|---|
| [common](../../engine/include/le/common) | Basic types, clock, histogram, thread pinning | nothing |
| [memory](../../engine/include/le/memory) | `MappedArray`, `OrderPool`, `IdMap` | common |
| [concurrent](../../engine/include/le/concurrent) | `SpscQueue` | common |
| [book](../../engine/include/le/book) | `SideLadder` (used by both sides), `MarketBook` (the trader's view) | memory, itch |
| [match](../../engine/include/le/match) | `Command`, `Event`, `MatchingEngine` | book |
| [itch](../../engine/include/le/itch) | Read and write ITCH messages | common |
| [net](../../engine/include/le/net) | Sockets, MoldUDP64, order protocol | itch, match messages |
| [exchange](../../engine/include/le/exchange) | The exchange, journal, event to ITCH | all above |
| [trading](../../engine/include/le/trading) | Trader, strategy, risk | all but the exchange itself |
| [raft](../../engine/include/le/raft) | Raft: elections and the shared list, without clock, file or socket. Also its random test | common |
| [cluster](../../engine/include/le/cluster) | The exchange as one of several copies: shared state, journal, messages between copies, the client that switches over, the simulation | raft, exchange, net |
| [demo](../../engine/include/le/demo) | A whole market in one thread and simulated time, for the browser | all without sockets and threads |
| [baseline](../../engine/include/le/baseline) | Simple reference engine, random order flow | match messages |

## Main data structures

```
SideLadder (one per side per symbol)
  summary_ 8 B --> words_ 512 B --> hot_ 64 KiB (4096 levels x 16 B)     cold_ vector
                                        |
                                        v  head / tail (32-bit slot numbers)
OrderPool:  [unused][order][order][order] ...           32 B each, 2 per cache line
                       ^ prev / next links between orders at one price

IdMap (trader):    [id | slot] [id | slot] ...           16 B each, 4 per cache line
SpscQueue:         [tail, head copy] [head, tail copy] [slots ...]    128 B apart
```

Memory with the default settings, calculated from the sizes in the code:

| What | Size | When it is touched |
|---|---|---|
| Exchange order pool, 1,048,576 orders | 32 MiB | Startup |
| Exchange message history, 1,048,576 messages | 64 MiB | Startup |
| Command queue + event queue | 3 MiB + 4 MiB | Startup |
| Ladder window, per side of each symbol | 64 KiB | First use, page by page |
| Per client: input, output | 16 KiB + 1 MiB | Login |
| Journal (optional), 4,194,304 commands | 256 MiB | Startup |
| Trader order pool + ID map, 1,048,576 orders | 32 MiB + 32 MiB | Startup |

## The life of an order

A client buys 100 shares at $150.00. Somebody sells 60 at that price.

| Step | Thread | What happens | Code |
|---|---|---|---|
| 1 | client | Writes a 32-byte `NewMsg` to TCP | `OrderClient::send_new` |
| 2 | IO | `epoll` says that the socket is ready. `recv` copies the bytes into the session's buffer | `serve_session` |
| 3 | IO | Is there room in the command queue? Is a full message there? If yes, build a 48-byte `Command`. The IO thread adds the owner (the account that logged in) and the time | `decode` |
| 4 | IO | Too many open orders for this client? Refuse now. Otherwise push the command | `submit` |
| 5 | matching | Pop the command. Append it to the journal | `match_poll` |
| 6 | matching | Check the fields, take a pool slot, make an order ID. Emit `Accepted` | `on_new` |
| 7 | matching | The best sell is $150.00: trade 60 shares. Remove the sell order. Emit `Trade` | `match_and_rest` |
| 8 | matching | 40 shares are left and nothing more matches. Add them to the buy side. Emit `Rested` | `SideLadder::append` |
| 9 | IO | `Accepted`: send a report to the client. Nothing public | `on_event` |
| 10 | IO | `Trade`: publish ITCH `E` for the sell order. Report a fill to the seller and to the buyer | `on_event` |
| 11 | IO | `Rested`: publish ITCH `A` with 40 shares | `encode_event` |
| 12 | IO | The event queue is empty, so send the packet on feeds A and B. Then send the reports over TCP | `flush_feed`, `flush_sessions` |

Two details are worth knowing:

- Every command ends with exactly one final event: `Rejected`, `Rested`, `Canceled`, `Reduced`, `AuctionStarted`, `Uncrossed`, or a `Trade` that leaves the incoming order with 0 shares. The IO thread counts on this to know how many commands of a client are still in progress.
- Market data can arrive before the private report about the same trade. They travel on different paths. The trader must cope with either order.

## The life of a market data packet

| Step | What happens | Code |
|---|---|---|
| 1 | `recv` on feed A returns a packet. The trader's clock starts here | `Trader::receive` |
| 2 | Check the header and **all** message lengths first. A broken packet has no effect at all | `MoldReceiver::on_packet` |
| 3 | Compare the sequence number with the one we expect: older is a duplicate, newer is a gap (the packet is kept for later), equal is good | `MoldReceiver::on_packet` |
| 4 | Parse each new message and update the book | `MarketBook::apply` |
| 5 | Is there a gap? Pull the quotes and ask for the missing messages | `recover` |
| 6 | Find the best prices **without our own orders**. Otherwise we would react to ourselves | `others_bbo` |
| 7 | Compute the bid and ask we want | `make_quotes` |
| 8 | Compare with the orders we have. If one must change, ask the risk gate | `reconcile`, `RiskGate::approve` |
| 9 | Send a new order, a replace or a cancel. The clock stops after `send` returns | `reconcile` |
| 10 | The same packet arrives on feed B. It is a duplicate, and is dropped | `MoldReceiver::on_packet` |

### The strategy in one paragraph

The **microprice** is an estimate of the fair price. It starts from the middle of the best bid and best ask and moves towards the side with fewer shares, because that side is likely to run out first. The trader bids a little below it and offers a little above it. If it already holds shares, it moves both prices down, so that it sells more easily than it buys. This is called **inventory skew**. The strategy is a simple example. It exists to exercise the system, not to make money.

### The states of a quote

The trader has at most one bid and one ask. For each it has at most one request under way.

```mermaid
stateDiagram-v2
  [*] --> Idle
  Idle --> PendingNew: send new
  PendingNew --> Live: Accepted
  PendingNew --> Idle: Rejected
  Live --> PendingReplace: send replace
  Live --> PendingCancel: send cancel
  Live --> Idle: filled
  PendingReplace --> Live: Replaced, or Rejected with shares left
  PendingReplace --> Idle: Rejected with no shares left, or Canceled
  PendingCancel --> Idle: Canceled, or Rejected with no shares left
```

If the wish changes while a request is under way, the trader waits for the answer and then acts on the newest wish.

## Start and stop

- **Start:** the exchange reserves its memory, opens its sockets, queues the "start of messages" event and the stock directory, and then starts its threads. A trader that starts later gets the current books from `le_snapshot`. Without that service it sees a gap from message 1 and asks for the missing part, which works as long as the history ring still holds message 1.
- **Stop:** the IO thread stops reading orders. The matching thread finishes what is in the queue. The remaining events are sent. Then the exchange announces the end of the session three times, because UDP can lose packets.
- **Restart:** with `--recover=1` the exchange runs its old journal through the engine, cuts off a damaged end, cancels the orders nobody asked to keep, publishes the rest again and goes on writing to the same file. See [026](decisions/026-warm-restart.md).

## Three exchanges as one

`le_exchange --cluster=...` starts one copy. Without this option, nothing in this section runs.

```mermaid
sequenceDiagram
  participant C as Client
  participant A as Exchange 1, leads
  participant B as Exchange 2
  participant D as Exchange 3
  C->>A: order, my request 32
  A->>A: write it as entry 100
  par
    A->>B: entry 100
  and
    A->>D: entry 100
  end
  B->>A: I have everything up to 100
  Note over A: two of three have it: agreed
  A->>A: match it
  A->>C: reply, number 58
  A-->>B: agreed up to 100
  Note over B: match it, send nothing
```

| Part | Job | Code |
|---|---|---|
| `raft::Node` | Elections, the shared list, what is agreed | [node.hpp](../../engine/include/le/raft/node.hpp) |
| `Replica` | What all copies must have in common: books, accounts, request numbers, feed messages | [replica.hpp](../../engine/include/le/cluster/replica.hpp) |
| `ClusterNode` | Raft, replica and client connections together. Still without sockets | [cluster_node.hpp](../../engine/include/le/cluster/cluster_node.hpp) |
| `ClusterExchange` | The same with real sockets and a real file, in **one thread** | [cluster_exchange.hpp](../../engine/include/le/cluster/cluster_exchange.hpp) |
| `ClusterClient` | Finds the leader, and sends again what is missing | [cluster_client.hpp](../../engine/include/le/cluster/cluster_client.hpp) |

When the leader dies: the others hear nothing for 150 to 300 ms, one of them wins an election, writes an entry of its own, and with it learns what is agreed. Then it accepts logins and goes on with the feed at the next number. Listeners that miss something ask any copy, because all have the same history.

The decisions are [032](decisions/032-raft.md) to [039](decisions/039-cluster-in-the-browser.md).

## The browser version

`frontend/` is a web page that runs this engine without any server. See [030](decisions/030-browser-version.md).

```mermaid
flowchart LR
  P[React page] -- clicks --> W[Web Worker]
  W -- "state as JSON, 15 times a second" --> P
  W <-- function calls --> B["bindings.cpp (WebAssembly)"]
  B --> S[Simulator]
  B --> R[Replay]
  S --> E[MatchingEngine, ITCH, MoldUDP64 repair, MarketBook, strategy, RiskGate]
  R --> K[MarketBook, strategy]
```

| Real code | Simulated in [demo](../../engine/include/le/demo) |
|---|---|
| Matching, messages, packets and their repair, order book, strategy, risk checks | Network (delay and loss), clock, traders, journal in memory |

The market maker in the page is simpler than `le_trader`: when a price must change it cancels, waits, and sends a new order.

## Index of decisions

Each page has the same parts: problem, options, choice, why, what it costs, when it would be wrong, and how to check it.

| # | Decision | In one line |
|---|---|---|
| 001 | [Integer prices](decisions/001-integer-prices.md) | 32-bit, 1/10000 dollar |
| 002 | [Price ladder](decisions/002-price-ladder.md) | Array window + bitmap + cold vector |
| 003 | [Bigger is better](decisions/003-bigger-is-better-keys.md) | Flip the sign of ask prices |
| 004 | [Intrusive lists](decisions/004-intrusive-lists.md) | 32-bit links inside the order |
| 005 | [Preallocated memory](decisions/005-preallocated-memory.md) | `mmap` pool, huge pages |
| 006 | [ID map](decisions/006-id-map.md) | Linear probing, backward-shift delete |
| 007 | [Order IDs](decisions/007-order-ids-carry-the-slot.md) | Counter + slot, no lookup table |
| 008 | [SPSC queue](decisions/008-spsc-queue.md) | Acquire/release, cached indices |
| 009 | [Single-threaded matching](decisions/009-single-threaded-matching.md) | No locks, repeatable |
| 010 | [Two threads, busy polling](decisions/010-two-threads-busy-polling.md) | Neither side blocks on a push |
| 011 | [Run to completion](decisions/011-run-to-completion-trader.md) | One thread from packet to order |
| 012 | [Static dispatch](decisions/012-static-dispatch.md) | Templates, so calls can be inlined |
| 013 | [Market data transport](decisions/013-market-data-transport.md) | Multicast, A/B, retransmission |
| 014 | [Wire formats](decisions/014-wire-formats.md) | ITCH for data, own format for orders |
| 015 | [Journal](decisions/015-mmap-journal.md) | Memory-mapped file of commands |
| 016 | [Self-trades](decisions/016-self-trade-policy.md) | Cancel the rest of the incoming order |
| 017 | [Replace and publication](decisions/017-replace-and-publication.md) | Publish delete + add |
| 018 | [Measuring latency](decisions/018-latency-measurement.md) | CPU counter and percentiles |
| 019 | [Prefetch](decisions/019-prefetch-lookahead.md) | Overlap cache misses in replay |
| 020 | [Header-only](decisions/020-header-only.md) | The compiler sees everything |
| 021 | [Kernel sockets](decisions/021-kernel-sockets.md) | Works anywhere, so it is the default |
| 022 | [Differential testing](decisions/022-differential-testing.md) | A simple engine checks the fast one |
| 023 | [Iceberg orders](decisions/023-iceberg-orders.md) | Hidden size in a second array; next tip goes to the back |
| 024 | [Auctions](decisions/024-auctions.md) | One price, most shares; the middle when prices are equal |
| 025 | [Login](decisions/025-login-and-identity.md) | Orders belong to accounts, not connections |
| 026 | [Warm restart](decisions/026-warm-restart.md) | Replay the journal, then go on |
| 027 | [Reorder buffer](decisions/027-reorder-buffer.md) | Keep early packets, ask only for the holes |
| 028 | [Snapshot service](decisions/028-snapshot-service.md) | A separate program, no work for the exchange |
| 029 | [AF_XDP](decisions/029-af-xdp-receive.md) | Receive packets without a system call each |
| 030 | [Browser version](decisions/030-browser-version.md) | The same C++ as WebAssembly, in simulated time |
| 031 | [Look of the page](decisions/031-page-look.md) | shadcn/ui, copied into the repository, under a strict security header |
| 032 | [Raft](decisions/032-raft.md) | Three copies, a majority decides; agree first, then match |
| 033 | [Simulated cluster](decisions/033-simulated-cluster.md) | Real code in a made-up world, and bugs planted on purpose |
| 034 | [Exactly once](decisions/034-exactly-once.md) | Requests and reports are numbered |
| 035 | [Waiting for the disk](decisions/035-waiting-for-the-disk.md) | Two modes; votes always wait |
| 036 | [Copies talk over UDP](decisions/036-copies-talk-over-udp.md) | One packet per message, one thread per copy |
| 037 | [The feed goes on](decisions/037-the-feed-goes-on.md) | Every copy builds the same feed, only the leader sends it |
| 038 | [Killing real programs](decisions/038-killing-real-programs.md) | Random kills under load, then every reply is compared |
| 039 | [Cluster in the browser](decisions/039-cluster-in-the-browser.md) | The same three exchanges in one worker, slowed down |
