# 010: Two exchange threads that never sleep

## Problem

The exchange must read sockets, write sockets, publish market data, keep a journal and match orders. How many threads should do this, and how do they wait for work?

## Options

**How many threads**

| Option | Good | Bad |
|---|---|---|
| One thread | No queues at all | A socket call stops matching while it runs. One slow system call delays every order |
| **Two: IO and matching** | Matching makes no socket calls; one clear owner for every piece of state | Two hand-offs between cores per order |
| Many: gateway, matching, journal, publisher | Each stage is short | More cores, more hand-offs, more shutdown and failure cases |

**How to wait for sockets**

`epoll` is the Linux call that answers "which of my sockets have something to read?" for many sockets at once. You can tell it how long to sleep if there is nothing.

| Option | Good | Bad |
|---|---|---|
| Blocking `recv`, one thread per client | Simple code | Many threads, and a wake-up through the kernel each time |
| `epoll` that sleeps until something arrives | No CPU while idle | The thread must be woken, and its core may have gone into a power-saving state |
| Busy polling with one `recv` per client | No wake-up delay | One system call per client per loop, even if all are silent |
| **Busy polling with `epoll`, timeout 0** | No wake-up delay; one call covers all clients | Uses 100% of a core even when idle; a ready socket costs two calls |

## Choice

An IO thread and a matching thread, joined by two SPSC queues ([008](008-spsc-queue.md)). Both can be pinned to a core, which means the OS may not move them. The code is in [exchange.hpp](../../../engine/include/le/exchange/exchange.hpp).

```
              commands (SPSC, 65,536 slots)
  IO thread  ------------------------------>  matching thread
             <------------------------------
               events (SPSC, 65,536 slots)
```

**Avoiding deadlock.** A deadlock would happen if the IO thread waited for room in the command queue while the matching thread waited for room in the event queue. So **neither thread ever blocks on a push**:

- The IO thread asks `has_room()` *before* it takes a message out of a client's buffer. If there is no room, it leaves the bytes there and goes on to drain events.
- The matching thread puts events that do not fit in a private `backlog_`. It starts no new command until the backlog is empty.

This gives **backpressure** for free. Unread bytes stay in our buffer, then in the kernel's TCP buffer. When that is full, TCP tells the client to slow down.

The same rule means that one thread can drive both sides step by step, with `io_poll()` and `match_poll()`. Tests use this to get repeatable runs with no real threads.

**Natural batching.** The IO thread turns whatever events are ready into as few packets as possible. When the queue is empty, it sends what it has. When it is quiet, a lone message leaves at once. When it is busy, packets fill up and the cost per event falls. There is no timer.

**Output before input.** Each turn drains events first (at most 1,024), then reads new orders. So the exchange finishes work before it takes on more.

## Why

A system call takes much longer than matching a typical order. Moving all socket work to another core keeps the matching time short and even. Two hand-offs are the price.

## What it costs us

- Two cores running at 100%, always.
- On a machine with fewer free cores than threads, busy polling is bad: the waiting thread uses the time the working thread needs.
- The IO thread does several jobs. A burst of market data, or a new client whose buffers must be allocated, can delay everybody's reports.
- At most 16 clients (`kMaxSessions`).
- If one huge order creates more events than the queue can hold, the backlog grows and allocates memory on the matching thread.

## When it would be the wrong choice

On a laptop on battery or a shared cloud machine, let `epoll` sleep. With more spare cores and heavier load, split the IO thread into gateway and publisher.

## How to check it

Compare round-trip latency with threads pinned (`--io-cpu`, `--match-cpu`) and not pinned, and with a loaded machine. Test the deadlock rule by flooding the exchange with orders that make many events while a client reads slowly. The exchange must keep answering other clients. See [BENCHMARKS.md](../../BENCHMARKS.md) for results.
