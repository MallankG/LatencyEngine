# 9. The whole system

Diagrams are in [docs/architecture](../docs/architecture/README.md). This chapter is the story.

```mermaid
flowchart LR
  C[Clients / Trader] -- TCP orders --> IO
  subgraph Exchange
    IO[IO thread] -- command queue --> M[Matching thread]
    M -- event queue --> IO
    M --> J[(Journal)]
  end
  IO -- TCP reports --> C
  IO -- UDP feed A + B --> T[Trader]
```

## Two exchange threads

- **IO thread:** all sockets. Reads orders, sends reports and market data.
- **Matching thread:** only the engine. It touches no socket, so the network cannot delay it. (The first order on a new ladder side does ask the kernel for memory. See chapter 5.)

Each one owns its data. They share nothing except two SPSC queues.

## The deadlock we designed out

Think about both queues being full:

- The matching thread waits for room in the event queue.
- The IO thread waits for room in the command queue.

Each waits for the other, forever. The rule that prevents it: **the IO thread never waits.** It checks for room *before* it reads an order. No room? It leaves the bytes in the socket and goes to empty the event queue instead.

The nice result: unread bytes fill the TCP buffer, and TCP then makes the *client* slow down. That is **back-pressure**, passed all the way to the source.

## When a client misbehaves

| Problem | What happens |
|:---|:---|
| Sends garbage | Disconnected |
| Does not read its reports | Its buffer fills up, then it is disconnected. Others are not affected |
| Disconnects | All its resting orders are cancelled, because nobody is managing them any more. A client can ask at login to keep them |
| Freezes | No heartbeat for about 5 seconds: disconnected |
| Sends too much | Its messages are read more slowly. The others are not affected |
| Uses another client's order id | Rejected. The gateway sets the owner from the login, not from the message |

**Cancel on disconnect** has a trap. An order may still be in the queue when its client goes away, and will rest *after* we cancelled everything. So the IO thread also cancels any order that rests for a dead session.

## The journal

Before a command is matched, it is copied into a file mapped into memory (`mmap`). It is just a `memcpy`, with no system call.

- If the **program** crashes, the kernel still has the data. Replay gives back the same book. [Chapter 13](13-coming-back-after-a-crash.md) shows how.
- If the **machine** loses power, recent data may be lost. Real exchanges copy to a second machine for this.

## The trader

One thread does everything, start to finish:

```
receive packet -> check sequence -> update book -> did the BBO change?
   -> strategy -> risk checks -> send order
```

Why not one thread per step? Every hand-over between cores costs time, and each step here is short. Splitting helps when a step is long. This style is called **run to completion**.

**Risk checks** are always on the path: maximum order size, maximum position (counting orders still open), price not far from the market, message rate, and a kill switch. In 2012, Knight Capital lost about $440 million in under an hour because of faulty trading software. The checks take very little time compared with what they protect.

**The order state machine.** Between sending an order and hearing back, you do not know what is true. Each quote is in one state: `Idle`, `PendingNew`, `Live`, `PendingReplace` or `PendingCancel`. The hard cases are races: you send a replace while a fill is already on its way to you.

## Where the time really goes

Our own code takes nanoseconds. The kernel's network code takes **microseconds**. So why optimise our part at all? Real firms skip the kernel using special network cards and libraries (DPDK, Onload). Then your code *is* the time. [Chapter 14](14-skipping-the-kernel.md) does this with a tool built into Linux.

## Exercises

1. **Run it:** `./scripts/demo.sh` and explain every line of the output.
2. **Trace it:** follow one order from the client's `send()` to the trader's book. Write down each function.
3. **Crash it:** run with a journal, `kill -9` the exchange, then replay the journal.
4. **Build it:** a third thread that prints statistics without slowing down the other two.

## Questions

1. Why must the IO thread never wait on a full queue?
2. What does the journal protect against, and what does it not?
3. Why does position risk count orders that have not traded yet?
