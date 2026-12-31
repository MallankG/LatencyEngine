# LatencyEngine: product requirements

| | |
|---|---|
| Status | Version 1.0 |
| Platform | Linux on x86-64 or arm64 |
| Language | C++20, header-only library plus programs |
| Related pages | [One-page product summary](PRODUCT.md), [Architecture](architecture/README.md), [Code conventions](DESIGN.md), [Security](SECURITY.md), [Benchmarks](BENCHMARKS.md), [Learning folder](../learning/README.md) |

This document says **what** the system must do and how we know that it does it. The [decision pages](architecture/README.md#index-of-decisions) say **why** it is built the way it is.

## Contents

1. [Problem](#1-problem)
2. [Goals and non-goals](#2-goals-and-non-goals)
3. [Users](#3-users)
4. [Glossary](#4-glossary)
5. [Functional requirements](#5-functional-requirements)
6. [Non-functional requirements](#6-non-functional-requirements)
7. [Protocols](#7-protocols)
8. [Failure scenarios](#8-failure-scenarios)
9. [Latency budget](#9-latency-budget)
10. [Test and acceptance](#10-test-and-acceptance)
11. [Milestones](#11-milestones)
12. [Risks](#12-risks)
13. [Assumptions and limits](#13-assumptions-and-limits)
14. [The browser version](#14-the-browser-version)
15. [Future work](#15-future-work)

## 1. Problem

An electronic exchange must do three hard things at once:

- **Be fair and exact.** Orders are matched by strict rules. One wrong share is a serious bug.
- **Be fast, every time.** A program that is usually quick and sometimes slow is not good enough. The slow moments tend to come when the market is busiest.
- **Keep everybody in sync.** Many programs rebuild the same order book from a stream of small messages, over a network that can lose some of them.

It is easy to read about the techniques: lock-free queues, cache-friendly data, feed recovery. It is hard to see how they fit together, and to tell which of them really help. LatencyEngine is a complete small system where each technique can be read, changed, broken and measured.

## 2. Goals and non-goals

### Goals

| # | Goal |
|---|---|
| G1 | A working exchange and a working trader that talk over real network protocols |
| G2 | Correct matching, checked against a second, simple engine |
| G3 | Low and steady latency on ordinary hardware, with honest measurements |
| G4 | Recovery from lost packets, broken clients and a crashed process |
| G5 | Runs that can be repeated exactly |
| G6 | Code and documents that a programmer without systems experience can learn from |
| G7 | Optional: three exchanges that act as one, so that trading goes on when a machine dies |

### Non-goals

| Not a goal | Why |
|---|---|
| Trading real money, or connecting to a real exchange | Needs certification, supervision and legal review |
| A profitable strategy | The strategy is only there to use the system |
| Login, encryption, use on an open network | See [SECURITY.md](SECURITY.md) |
| Surviving a power loss without losing anything, with **one** exchange | Needs more machines: the cluster mode. See [035](architecture/decisions/035-waiting-for-the-disk.md) |
| Stop orders, fees, clearing | More rules, no new systems ideas |
| Windows, macOS, 32-bit or big-endian machines | The code uses Linux calls and little-endian layouts. Other systems can use the Dockerfile |

## 3. Users

| User | Wants to | Needs |
|---|---|---|
| **The owner**: a computer science student who knows data structures and algorithms, and is new to systems programming | Understand each part well enough to rebuild it | Small files, reasons for each choice, labs and exercises |
| **A code reader** | Find one good example, such as a lock-free queue | Clear names, short files, tests that show the behaviour |
| **An experimenter** | Change one thing and see the effect | Repeatable input, benchmarks, a baseline |

## 4. Glossary

**Market words**

| Word | Meaning |
|---|---|
| Order | "I want to buy (or sell) this many shares at this price" |
| Bid / ask | An offer to buy / an offer to sell |
| BBO | Best bid and offer: the highest bid and the lowest ask |
| Spread | The gap between the best ask and the best bid |
| Order book | All waiting orders for one stock, sorted by price, then by arrival time |
| Level | All orders at one price |
| Resting order, or maker | An order waiting in the book |
| Incoming order, or taker | A new order that trades with resting ones |
| Price-time priority | The best price trades first. At the same price, the oldest order trades first |
| To cross | To have a price that can trade right now |
| Market maker | Somebody who offers to buy and to sell at the same time, and hopes to earn the spread |
| Position, inventory | Shares held. Negative means more shares sold than owned |
| Tick (price) | The smallest price step. Here: one cent |

**Systems words**

| Word | Meaning |
|---|---|
| Latency | How long one thing takes |
| Throughput | How many things are done per second |
| p50, p99, p99.9 | The time that 50%, 99% or 99.9% of cases do not exceed |
| Tail, jitter | The slowest cases, and how much the time varies |
| Hot path | Code that runs for every order or packet |
| Cache line | 64 bytes: the unit in which most CPUs move memory |
| System call | Asking the Linux kernel to do something. It is much slower than a normal function call |
| Page fault | The kernel must step in because memory was touched for the first time |
| SPSC | Single producer, single consumer: a queue with one writer thread and one reader thread |
| Deterministic | The same input always gives exactly the same output |
| Multicast | Send one packet, and the network delivers it to everyone who asked for it |
| Sequence number | A counter on each message, so that a receiver can see what is missing |
| Gap | One or more missing sequence numbers |
| Copy | One of the exchanges of a cluster. All keep the same journal and the same books |
| Leader | The copy that takes orders and answers. The others follow |
| Term | The number of an election. Each term has at most one leader |
| Agreed | On more than half of the copies, so that no later leader can lack it. The Raft paper says "committed" |

## 5. Functional requirements

"Must" means the release is not done without it. All of these are must.

### 5.1 Matching

| ID | Requirement |
|---|---|
| FR-1 | Match by price-time priority. The trade price is the price of the resting order |
| FR-2 | Support five order types: **limit** (trade what you can, rest the remainder), **IOC** (immediate-or-cancel: never rests), **FOK** (fill-or-kill: all or nothing), **post-only** (rejected if it would trade at once), **market** (any price, never rests) |
| FR-3 | Cancel a resting order by its ID |
| FR-4 | Replace a resting order's price and remaining size in one step. Same price and same or smaller size keeps the place in the queue and the ID. Anything else goes to the back with a new ID, and may trade at once |
| FR-5 | Never match two orders of the same owner. Cancel what is left of the incoming order ([016](architecture/decisions/016-self-trade-policy.md)) |
| FR-6 | Check every command: symbol, side, type, size from 1 to 1,000,000 shares, price from $0.01 to $200,000 in whole cents. Reject with a reason and change nothing |
| FR-7 | Only the owner can cancel or replace an order. An old ID never reaches a newer order |
| FR-8 | Keep a separate book for each symbol, from 1 to 65,534 symbols |
| FR-9 | When the order pool is full, reject new orders with `BookFull` and keep working |

### 5.2 Order entry

| ID | Requirement |
|---|---|
| FR-35 | **Iceberg orders**: a limit order can show only part of its size. When the visible part is used up, the next part goes to the back of the queue with a new ID ([023](architecture/decisions/023-iceberg-orders.md)) |
| FR-36 | **Auctions**: the market operator can stop matching for one symbol, collect orders, then trade them all at the one price that trades the most shares ([024](architecture/decisions/024-auctions.md)) |
| FR-10 | Accept up to 16 clients over TCP. Close further connections at once |
| FR-11 | Handle messages that arrive in pieces or many at a time |
| FR-12 | Close the connection on a message with a wrong type or size |
| FR-13 | Report each accept, reject, fill, cancel and replace to the clients concerned. Echo the client's own token. Never show one client the other's token |
| FR-14 | Cancel all orders of a client that disconnects, including orders still on their way to the book, unless it asked at login to keep them |
| FR-15 | Limit the open orders of each client (16,384 by default) |
| FR-16 | Disconnect a client that does not read its reports, when its output buffer is full |
| FR-37 | Require a login with account number and secret. Allow one connection per account. After the login, list the orders the account still has ([025](architecture/decisions/025-login-and-identity.md)) |
| FR-38 | Exchange heartbeats in both directions. Close a connection that is silent for about 5 seconds (default) |
| FR-39 | Limit the message rate of each client by reading its messages later, without dropping any |
| FR-40 | Accept auction commands only from the operator account |
| FR-17 | When the exchange is overloaded, slow the sender down. Never drop a command silently |

### 5.3 Market data

| ID | Requirement |
|---|---|
| FR-18 | Publish each change to a resting order as an ITCH 5.0 message. Do not publish an incoming order before it rests |
| FR-19 | Number the messages and send them in MoldUDP64 packets on two feeds, A and B |
| FR-20 | Answer requests for lost messages, as long as they are in the history (1,048,576 messages by default) |
| FR-21 | Send a heartbeat when nothing was published for 100 ms (default). Announce the end of the session |
| FR-41 | Offer the current books to a trader that joins late, from a separate program ([028](architecture/decisions/028-snapshot-service.md)) |
| FR-22 | Be able to skip packets on purpose on each feed, for testing |

### 5.4 Trader

| ID | Requirement |
|---|---|
| FR-23 | Rebuild the books of all symbols from the feed, including each order's place in its queue |
| FR-24 | Use the first copy of each message from A or B. Notice gaps and ask for the missing part |
| FR-25 | Quote one symbol around a fair price: the microprice, moved by the position held |
| FR-26 | Check every new or replaced order before it is sent: size, position including open orders, distance from a reference price, message rate |
| FR-27 | Have a kill switch: no new orders from the moment it is set, and cancels for all quotes |
| FR-28 | Pull the quotes during a gap, when the feed is silent for one second (default), and at the end of the session. Stop for good if the order connection is lost |
| FR-42 | Do not quote a symbol while it is in an auction |
| FR-43 | Optionally receive the feeds through `AF_XDP` ([029](architecture/decisions/029-af-xdp-receive.md)) |
| FR-29 | Keep correct positions when fills and requests cross each other on the way |

### 5.5 Journal and tools

| ID | Requirement |
|---|---|
| FR-30 | Optionally write every command to a journal before anyone sees its result. Keep room for one cancel per possible resting order. When only that room is left, refuse new orders and changes but still accept cancels |
| FR-31 | Replay a journal and print a hash of the final book. It must equal the hash of the live exchange |
| FR-44 | Continue after a crash: rebuild the books from the journal, cut off a damaged end, publish the resting orders again and never repeat an order ID ([026](architecture/decisions/026-warm-restart.md)) |
| FR-32 | By default, refuse a journal file that is damaged, cut short, or from another version. Never overwrite an existing one |
| FR-33 | Generate a synthetic ITCH file, and replay any uncompressed ITCH 5.0 file in Nasdaq's format (2-byte length before each message) |
| FR-34 | Generate load on a fixed schedule and report the round-trip time as percentiles |

### 5.6 Cluster mode

Off unless `--cluster` is given.

| ID | Requirement |
|---|---|
| FR-45 | Three exchange programs (or any odd number up to 7) keep the same journal. A command is matched and answered only when more than half of them have it ([032](architecture/decisions/032-raft.md)) |
| FR-46 | When the leader dies, the others elect a new one without a person. No command that got a reply is lost |
| FR-47 | Without a majority, stop trading |
| FR-48 | An order that a client sends again after a takeover counts once, and the client gets every reply once ([034](architecture/decisions/034-exactly-once.md)) |
| FR-49 | Market data goes on in the same session with the next number, whoever leads ([037](architecture/decisions/037-the-feed-goes-on.md)) |
| FR-50 | Offer both: confirm at once, or confirm when the disk has it. Votes always wait for the disk ([035](architecture/decisions/035-waiting-for-the-disk.md)) |
| FR-51 | A copy that lost entries in a power failure has no vote until it has them back |

## 6. Non-functional requirements

| ID | Area | Requirement |
|---|---|---|
| NFR-1 | Latency | Meet the targets in [section 9](#9-latency-budget). Report percentiles, not averages |
| NFR-2 | Jitter | Hot threads never sleep, never take a lock, and can be pinned to a core. Large tables are touched at startup |
| NFR-3 | Determinism | The matching engine reads no clock and no random numbers. The same commands give the same events, byte for byte |
| NFR-4 | Memory | No allocation on the hot path, with the exceptions listed below |
| NFR-5 | Correctness | The fast engine and the reference engine give the same events for every test input. The build is clean under the address, undefined-behaviour and thread sanitizers |
| NFR-6 | Robustness | No input from the network can crash a program or make it read outside its buffers |
| NFR-7 | Isolation | A slow, broken or silent client cannot stop the exchange for others. It can slow it down: see [SECURITY.md](SECURITY.md) |
| NFR-8 | No deadlock | Neither exchange thread ever blocks on a full queue |
| NFR-9 | Portability | Linux, x86-64 and arm64, GCC and Clang, little-endian. No special hardware and no root rights needed, except for the optional `AF_XDP` path |
| NFR-10 | Dependencies | The library needs only the standard library and Linux. Tests also use GoogleTest |
| NFR-11 | Readability | Each design choice has a decision page. Each invariant is written next to the code and checked in a test |

### NFR-4: the honest list of exceptions

These places can allocate memory, call the kernel or take page faults after startup:

| Where | When | Why we accept it |
|---|---|---|
| Ladder window (64 KiB) | The first order on each side of each symbol. New pages of the window fault in as prices reach them | Most symbols are quiet. Touching all windows at startup would waste memory |
| Cold levels vector | Reserved with the first window. Grows if one side has more than 256 far-away levels | Rare in normal flow |
| `Book` object in the trader | First add for a symbol | Once per symbol |
| Ticker names in the trader | First directory message | Once |
| Event backlog, matching thread | One command makes more events than the queue can hold, and the backlog passes 4,096 entries | Very rare, and better than a deadlock |
| Journal pages, matching thread | A page fault can follow after the kernel wrote the page to disk | Only when a journal is used |
| Client buffers, IO thread | Each login | Not the matching thread, but it does delay other clients for a moment |

**First recenter.** The first order on a side is also the first recenter, so it pays for the window. Later recenters allocate only if the cold vector must grow, but they move many levels at once and are much slower than a normal add.

## 7. Protocols

### 7.1 Order entry

TCP. Fixed-size, little-endian messages. Byte 0 is the type and byte 1 is the size. The exact structs are in [order_entry.hpp](../engine/include/le/net/order_entry.hpp).

| Message | Size | Main fields |
|---|---|---|
| `L` Login | 40 | account, secret, "keep my orders" |
| `A` / `J` Login accepted / rejected | 16 | account, reason |
| `H` Heartbeat | 8 | none, both directions |
| `N` New | 32 | token, symbol, side, order type, size, price, visible size |
| `X` Cancel | 24 | token, order ID |
| `R` Replace | 32 | token, order ID, new remaining size, new price |
| `B` / `U` Start auction / uncross | 24 | token, ticker (operator only) |
| `E` Exec report | 48 | kind, reason, side, symbol, token, order ID, new order ID, price, last size, remaining size |

Kinds of report: `Accepted`, `Rejected`, `Fill`, `Canceled`, `Replaced`, `OrderStatus`, `EndOfStatus`, `AuctionStarted`, `Uncrossed`.

Rules:

- The first message must be a login. After `LoginAccepted`, the exchange lists the account's open orders and then sends `EndOfStatus`.
- When an iceberg shows its next part, its owner gets `Replaced` with token 0 and the new ID.
- The **token** is any number the client likes. It comes back on the replies to that request. On a fill of a resting order it is 0, because no request of that client caused it.
- A client can cancel an order only after `Accepted` has told it the ID.
- `symbol` counts from 0. It equals the ITCH "stock locate" number minus 1.
- Extra reject reasons come from the exchange, not the engine: `TooManyOrders` and `JournalFull`.

### 7.2 Market data

[MoldUDP64](../engine/include/le/net/mold_udp.hpp) packets that carry [ITCH 5.0](../engine/include/le/itch/codec.hpp) messages. All numbers are big-endian. A packet is at most 1,400 bytes, so it fits in one normal Ethernet frame.

```
| session (10 bytes) | sequence (8) | count (2) | length (2) | message | length (2) | message | ...
```

| Count | Meaning |
|---|---|
| 1 or more | That many messages follow. `sequence` belongs to the first |
| 0 | Heartbeat. `sequence` is the next number that will be used |
| 65,535 | End of session |

ITCH messages the exchange sends:

| Type | Meaning | Sent when |
|---|---|---|
| `S` | System event | Start of the run (code `O`) |
| `R` | Stock directory | Once per symbol at the start |
| `A` | Add order | An order rests in the book |
| `E` | Order executed | A resting order trades |
| `X` | Partial cancel | A replace made an order smaller |
| `H` | Trading state | An auction starts (`Q`) or ends (`T`) |
| `Q` | Cross trade | The price and size of an auction |
| `C` | Executed at another price | Each resting order that trades in an auction |
| `D` | Delete | An order is cancelled, or replaced ([017](architecture/decisions/017-replace-and-publication.md)) |

The parser also knows `F` and `U`, which real files contain. It checks the length of all other ITCH 5.0 types and skips them.

**Retransmit request:** a bare 20-byte MoldUDP64 header sent by UDP: "send me `count` messages from `sequence`". At most 2,048 per request. Answers are normal packets, sent only to the one who asked.

### 7.3 Journal file

A header page of 4,096 bytes, then one 64-byte record after another: a 48-byte `Command`, its sequence number and a checksum. The header holds a magic text, a version, the size of a record, the number of symbols and a fingerprint of their names, the pool size, a checksum of these fields, the number of commands, and whether the last run ended cleanly.

## 8. Failure scenarios

| # | What goes wrong | What the system does |
|---|---|---|
| F1 | A packet is lost on one feed | Nothing is noticed. The other copy fills in |
| F2 | The same packet is lost on both feeds | Trader pulls its quotes, asks for the messages, catches up, quotes again |
| F3 | The very last packet is lost | The next heartbeat shows a higher number. Then as F2 |
| F4 | The retransmit answer is lost too | Trader asks again after 5 ms (default) |
| F5 | The gap is older than the history | No answer. The trader keeps asking and never quotes. Restart it with `--snapshot`, so that it gets the current books |
| F6 | Packets arrive twice or in the wrong order | Duplicates are dropped. An early packet is kept in a buffer until the missing part arrives |
| F7 | A packet is broken | It has no effect. It is counted |
| F8 | The feed goes silent | After one second (default) the trader pulls its quotes |
| F9 | A client closes its connection | All its orders are cancelled. Other clients see this on the feed |
| F10 | A client's machine disappears without closing | No heartbeat for about 5 seconds: the connection is closed. Then as F9. This also catches a program that is frozen |
| F11 | A client sends garbage | It is disconnected. Then as F9 |
| F12 | A client does not read its reports | When its buffer is full, it is disconnected. Then as F9 |
| F13 | Clients send faster than matching can work | Commands wait in the queue, then in TCP buffers. Clients take turns, so one busy client cannot shut out the others. Latency goes up. Nothing is lost |
| F14 | One order causes more events than the event queue can hold | The rest waits in the backlog. No new command starts until it is empty |
| F15 | The order pool is full | New orders get `BookFull`. Cancels still work |
| F16 | The journal is full | New orders and changes get `JournalFull`. Cancels still work, including cancel-on-disconnect. A message is printed. A person must act |
| F17 | The disk is full at startup | The exchange refuses to start |
| F18 | The exchange process crashes | The journal keeps every command that was appended. Start it again with `--recover=1`: the books come back. Orders of accounts that did not ask to keep them are cancelled |
| F19 | The machine loses power | The newest commands may be lost. Checksums find the damaged end, and `--recover=1` goes on from the last good command |
| F23 | Cluster: a follower dies | Trading goes on. When it comes back, it gets what it missed |
| F24 | Cluster: the leader dies | Nobody trades until a new leader is elected and clients have found it. Clients send unanswered requests again. Nothing is lost, nothing counts twice |
| F25 | Cluster: two of three die | Trading stops. It goes on when one of them is back |
| F26 | Cluster: the network between the copies is cut | The side with two goes on. The other one stops |
| F27 | Cluster: one machine loses power | Nothing is lost. The copy has no vote until a leader has given it the missing entries |
| F28 | Cluster: all machines lose power together | With `--wait-for-disk=1` nothing is lost. Without it, the newest orders may be missing, and the cluster waits for a person to start it with `--accept-loss=1` |
| F29 | Cluster: a disk is lost for good | That copy cannot come back in this version. The other two go on, but a second failure then stops trading |
| F20 | The trader loses its order connection | It sets the kill switch and stops. Its last fills may be unknown, so its position is uncertain |
| F21 | A fill and a replace or cancel cross each other | The trader gets the fill first, then the reject. It keeps the right position and the right count of open shares |
| F22 | The trader's book has no room left, or the feed contradicts it | The trader sets the kill switch, cancels its quotes and `le_trader` prints why. It does not start again by itself |

## 9. Latency budget

**All numbers in this section are targets, not results.** They were chosen before measuring, for a recent desktop or server CPU with pinned threads and a quiet machine. Measured results and their conditions are in [BENCHMARKS.md](BENCHMARKS.md).

### Parts that are our code

| ID | Part | Target p50 | Target p99 |
|---|---|---|---|
| T1 | Match one command, about 10,000 resting orders | 100 ns | 500 ns |
| T2 | Apply one market data message to the book, on its own | 100 ns | 500 ns |
| T3 | One hand-off between two cores through the queue | 150 ns | 500 ns |
| T4 | Trader: packet received to decision | 1 us | 5 us |

| ID | Throughput | Target |
|---|---|---|
| T5 | Book building in `le_itch_replay` | More than 10 million messages per second |
| T6 | `MatchingEngine` compared with `ReferenceEngine` | Faster at every book size we test |

### Parts that are mostly the kernel

Order round trip on one machine, from the client's send to the first reply:

| Step | Who does the work | Target p50 |
|---|---|---|
| Client `send`, kernel TCP, exchange `epoll` + `recv` | Kernel | 10 us |
| Decode and push | Us | 0.1 us |
| Hand-off, journal, match, hand-off | Us | 0.5 us |
| Market data `send` on A and B | Kernel | 5 us |
| Exec report `send`, kernel TCP, client `recv` | Kernel | 10 us |
| **Total (T7)** | | **about 25 us** |

The table shows the main lesson: with normal sockets, the kernel is almost the whole budget. Kernel bypass would remove most of it ([021](architecture/decisions/021-kernel-sockets.md)).

These numbers do not include a network card or a cable. They cannot be compared with published numbers of real exchanges.

## 10. Test and acceptance

### Release checklist

- [ ] All tests pass with GCC and with Clang.
- [ ] All tests pass with the address + undefined-behaviour sanitizers, and with the thread sanitizer.
- [ ] Both fuzzers run for their time limit without a finding.
- [ ] `engine/scripts/demo.sh` ends with "replay matches the live exchange".
- [ ] BENCHMARKS.md has results for every target, with the conditions. A missed target is written down, not hidden.

The first three are what the CI workflow in `.github/workflows` runs.

### Which test covers which requirement

A name like `Matching.*` means all tests in that group.

| Requirement | Checked by |
|---|---|
| FR-1 | `Matching.BetterPriceTradesFirst`, `Matching.SamePriceTradesInArrivalOrder`, `Matching.TheRestingOrderSetsThePrice`, `MatchingFuzz.*` |
| FR-2 | `Matching.Ioc*`, `Matching.Fok*`, `Matching.PostOnlyIsRejectedIfItWouldTrade`, `Matching.MarketOrderTakesAnyPriceAndNeverRests`, `MatchingFuzz.EveryOrderType` |
| FR-3 | `Matching.CancelRemovesARestingOrder` |
| FR-4 | `Matching.MakingAnOrderSmallerKeepsItsPriority`, `Matching.MakingAnOrderBiggerSendsItToTheBack`, `Matching.AReplaceThatCrossesTradesImmediately`, `System.ReplaceReportsOldAndNewId` |
| FR-5 | `Matching.SelfTradeCancelsTheIncomingRemainder`, `Matching.FokCannotCountOnReachingPastItsOwnOrder` |
| FR-6 | `Matching.EveryValidationReason`, `Matching.AnInvalidReplaceLeavesTheOrderAlone`, `System.RejectsSayWhy` |
| FR-7 | `Matching.OnlyTheOwnerMayTouchAnOrder`, `Matching.AnOldIdDoesNotReachTheOrderNowUsingItsSlot`, `Matching.MadeUpIdsAreRejected` |
| FR-8 | `Matching.SymbolsHaveSeparateBooks` |
| FR-9 | `MatchingCapacity.AFullPoolRejectsNewOrdersUntilSpaceIsFreed` |
| FR-10 | `System.SessionLimitAndSlotReuse` |
| FR-11, FR-12 | `OrderEntry.EveryFieldSurvivesAndOneByteAtATimeWorks`, `OrderEntry.OnlyTheExactTypeAndLengthIsAccepted`, `System.GarbageGetsDisconnectedAndOrdersCancelled` |
| FR-13 | `System.FillsAreReportedToBothSides`, `System.ReplaceReportsOldAndNewId`, `System.RejectsSayWhy` |
| FR-14 | `System.CancelOnDisconnect` |
| FR-15 | `System.OpenOrderLimitPerSession` |
| FR-16 | `System.SlowConsumerIsCutOff` |
| FR-17, NFR-8 | `System.HugeSweepOverflowsTheEventQueueWithoutDeadlock` covers a full event queue, `System.FullCommandQueueSlowsClientsDownFairlyAndLosesNothing` a full command queue |
| FR-18 | `MarketBook.RebuildsTheEnginesBookFromItsFeed`, `System.TraderBookEqualsExchangeBookDespitePacketLoss` |
| FR-19 | `Mold.HeaderBytesFollowTheSpec`, `Mold.RoundTripAndPacketsStayUnderTheLimit` |
| FR-20 | `Mold.HistoryKeepsTheNewestMessages`, `System.LateJoinerRebuildsTheBookFromRetransmissions`, `System.BadRetransmitRequestsAreIgnored` |
| FR-21 | `Mold.HeartbeatRevealsALostLastPacket`, `Mold.EndOfSession` |
| FR-22, FR-24 | `Mold.ArbitrationAndRecoveryUnderRandomLoss`, `Mold.RequestsAreRateLimitedAndCapped`, `System.TraderBookEqualsExchangeBookDespitePacketLoss` |
| FR-23 | `MarketBook.*`, `System.TraderBookEqualsExchangeBookDespitePacketLoss` |
| FR-25 | `Strategy.*` |
| FR-26 | `Risk.*` |
| FR-27 | `Risk.KillSwitch`, `TraderScript.KillSwitchCancelsAndStaysOff` |
| FR-28 | `TraderScript.GapPullsQuotesAndRecoveryBringsThemBack`, `TraderScript.SilentFeedPullsQuotes`, `TraderScript.LostConnectionStopsQuoting` |
| FR-29 | `TraderScript.FillRacesWithReplace`, `TraderScript.PartialFillThenReplaceSucceeds`, `TraderScript.FillRacesWithCancel` |
| FR-30 | `Journal.FullIsReportedAndNothingIsOverwritten`, `System.FullJournalStillAllowsCancels` |
| FR-35 | `Matching.*Iceberg*`, `MatchingFuzz.*`, `EngineEvents.IcebergShowsItsNextPart` |
| FR-36, FR-40 | `Matching.*Auction*`, `MatchingFuzz.*`, `EngineEvents.AuctionTradesHaveTwoRestingOrders`, `Operator.*` |
| FR-37 | `Login.*`, `Accounts.*` |
| FR-38, FR-39 | `Heartbeat.*`, `RateLimit.*` |
| FR-41 | `Snapshot.*` |
| FR-42 | `WholeSystem.*` |
| FR-43 | `Xdp.*`, `XdpFrame.*`. The first group needs root and is skipped without it |
| FR-44 | `Recovery.*` |
| FR-31, NFR-3 | `Journal.ReplayRebuildsTheSameState`, `MatchingState.HashIsRepeatableAndNoticesEveryDifference`, `System.ThreadedStartStop`, `engine/scripts/demo.sh` |
| FR-32 | `Journal.TruncatedFilesAreRefused`, `Journal.EveryCorruptHeaderFieldIsNoticed`, `Journal.NeverOverwritesAnExistingFile` |
| FR-33 | By hand: `le_itch_gen`, then `le_itch_replay`. "Unreadable", "unknown order" and "inconsistent" must all be 0 |
| FR-34 | By hand: `le_loadgen`, also part of `engine/scripts/demo.sh` |
| FR-45, FR-46 | `Raft.*`, `RaftRandom`, `RaftBugs.*`, `ClusterRandom`, `ClusterBugs.*`, `ClusterKill.*` |
| FR-47 | `Raft.ALeaderWithoutFollowersStepsDown`, `ClusterSystem.WithOneCopyLeftTradingStops` |
| FR-48 | `Replica.ARepeatedRequestTradesOnce`, `ClusterSession.*`, `ClusterKill.*` |
| FR-49 | `ClusterSystem.TheMarketMakerTradesOnAcrossATakeover`, `ClusterKill.*` |
| FR-50, FR-51 | `ClusterFile.*`, `Raft.NoVoiceUntilTheLostEntriesAreBack`, `RaftBugs.AckBeforeDisk`, `RaftBugs.VoteAfterLoss` |
| NFR-1 | `bench_match`, `bench_itch`, `bench_queue`, and the tables printed by `le_trader`, `le_exchange` and `le_loadgen` |
| NFR-2 | Compare p99.9 and max in the same tables, pinned and not pinned |
| NFR-4 | Review of the code, plus counting page faults with `perf stat`. There is no automatic test |
| NFR-5 | `MatchingFuzz.*`, `Ladder/*`, `IdMap.Differential*`, `fuzz_engine`, sanitizer builds in CI |
| NFR-6 | `Itch.RandomBytesNeverCrash`, `Mold.RandomBytesNeverCrash`, `Mold.MalformedPacketsHaveNoEffect`, `fuzz_itch` |
| NFR-7 | `System.SlowConsumerIsCutOff`, `System.GarbageGetsDisconnectedAndOrdersCancelled` |
| NFR-9 | CI builds with GCC and Clang on x86-64. There is no arm64 machine in CI yet |

### Checks by hand

1. **Crash:** start the exchange with a journal, send load, `kill -9` the exchange, replay the journal. Both replay runs must agree. Then start it again with `--recover=1`.
2. **Loss:** run the demo with `DROP_A=10 DROP_B=10`, so that the same packets are lost on both feeds. The trader must report gaps and must not report missing data at the end.
3. **Real data:** replay a Nasdaq sample file. The number of inconsistent messages must be 0.

## 11. Milestones

| # | Milestone | Done when |
|---|---|---|
| M1 | Core | Ladder, engine, reference engine and ITCH codec exist, and `MatchingFuzz.*` passes |
| M2 | Networking | MoldUDP64, order protocol and journal exist, and `Mold.*`, `OrderEntry.*` and `Journal.*` pass |
| M3 | Whole system | Exchange and trader run together, and `System.*` and `TraderScript.*` pass |
| M4 | Hardening | Sanitizers and fuzzers run clean in CI |
| M5 | Measurement | BENCHMARKS.md is complete, with conditions and a comparison with the baseline |
| M6 | Teaching | Learning chapters, labs and decision pages match the code |
| M7 | Cluster | Every planted bug is noticed, and `ClusterKill.*` passes with real programs |

## 12. Risks

| Risk | Effect | What we do |
|---|---|---|
| Both engines contain the same misunderstanding | The differential test cannot see it | Hand-written tests state each rule in plain words |
| A memory-ordering bug shows up only on some CPUs | Rare, strange failures | Thread sanitizer. Testing on arm64 is still open |
| Benchmarks run on a shared or virtual machine | Noisy, misleading numbers | Print the load, the CPU and the spread. Compare only runs from the same machine |
| Synthetic order flow is unlike a real market | Wrong conclusions about recenters and caches | Replay real Nasdaq files as well |
| The machine has too few cores for spinning threads | Latency becomes much worse | Say it clearly. The demo pins threads only if there are at least 4 cores |
| Optimising what does not matter | Complicated code for no gain | Measure first. Section 9 shows where the time goes |

## 13. Assumptions and limits

| Limit | Value | Where it comes from |
|---|---|---|
| Clients at the same time | 16 | `kMaxSessions` |
| Accounts | 4,096 | `kMaxAccounts` |
| Early messages a receiver can keep | 4,096 | reorder buffer |
| Command and event queue | 65,536 each | `kQueue` |
| Resting orders | 1,048,576 (default) | `--max-orders` |
| Window of a ladder | 4,096 rows: $40.96 in cents | `kWindow` |
| Order size | 1,000,000 shares | `kMaxOrderQty` |
| Price | $200,000 | ITCH maximum |
| Journal | 4,194,304 commands (default) | `--journal-capacity` |
| Copies in a cluster | 3, 5 or 7. The shared journal is never shortened, and the members cannot change while running | `--cluster` |
| Order IDs | About 4.3 billion before the counter repeats | 32-bit counter |
| Time stamps | Nanoseconds since midnight UTC. A run over midnight sees them start again at 0 | `ns_since_midnight` |

We assume a trusted network, a clock that is good enough for time stamps (matching does not depend on it), and one exchange process, or one cluster, per set of addresses.

## 14. The browser version

| ID | Requirement | Proved by |
|---|---|---|
| WEB-1 | The page needs no server. Everything runs in the visitor's browser | `frontend/vercel.json` allows no other address; the build is only files |
| WEB-2 | A fixed market gives exactly the same result on Linux and in WebAssembly | `DemoGolden.*` and `frontend/tests/unit/engine.test.ts`, with the same three numbers |
| WEB-3 | A visitor can trade, lose packets, crash the exchange and run an auction | `DemoSimulator.*` and `frontend/tests/e2e` |
| WEB-4 | After loss and crashes, the trader's book equals the exchange's book | `DemoSimulator.ManyCrashesWithLoss` |
| WEB-5 | Made-up data and estimates always say so on the screen | `frontend/tests/e2e` |
| WEB-6 | It works on a phone, with a keyboard, in light and dark | `frontend/tests/e2e` runs as computer and as phone |
| WEB-7 | The replay switches between demo data and a past Nasdaq day. It reads Nasdaq's packed files directly, also when only the first part was downloaded | `ItchCut.*` and `frontend/tests/e2e` |
| WEB-8 | A visitor sees messages travel, get lost and be repaired, and can cause it with one click. A first visit starts with a short walkthrough that can be skipped, and six guided things to try show every main feature | `frontend/tests/e2e` |
| WEB-9 | A visitor can switch off any of three exchanges and see that the others go on, and that an order sent again counts once | `ClusterDemo.*`, `frontend/tests/unit` and `frontend/tests/e2e` |

## 15. Future work

| Idea | What it would teach | Size |
|---|---|---|
| **Kernel bypass on a real card**, then for sending and TCP too | Drivers, zero copy, and how much of a TCP stack one needs | Large |
| **Encrypted logins and traffic** (TLS) | Security without losing much latency | Medium |
| **Sharding**: several matching threads, split by symbol | Scaling without locks, merging feeds | Medium |
| **Shorten the shared journal** by saving the books, and let a new machine join | The other half of Raft | Large |
| **Three real machines** for the cluster | What a real network and three real disks do to the numbers | Medium, needs machines |
| **Hardware timestamps** from the network card | Measuring what really happens on the wire | Medium, needs hardware |
| **FPGA** feed handler | Hardware design, steady latency | Very large |
| **arm64 in CI** | Memory ordering on a second kind of CPU | Small |
