# 011: The trader does everything in one thread

## Problem

The trader must receive a packet, update the book, decide, check risk and send an order. **Tick-to-trade** is the time from the packet arriving to the order leaving. We want it short and steady.

## Options

| Option | Good | Bad |
|---|---|---|
| **Pipeline**: feed thread, strategy thread, order thread | Handles more messages per second when each stage is heavy | Each hand-off moves data between cores, and each queue can grow. Latency is the sum of all stages plus the hand-offs |
| Thread per symbol | Parallel | The feed is one ordered stream, so it must be split first; risk limits are shared |
| **Run to completion**: one thread does all steps for a packet, then takes the next | No hand-offs, data stays in one core's cache, easy to reason about | While it works on one packet, the next one waits |

## Choice

One hot thread runs this loop:

```
UDP A/B -> sequence check -> MarketBook -> strategy -> risk check -> TCP send
   ^                                                                    |
   +--------------------------------------------------------------------+
```

Each turn also reads execution reports from the TCP connection and checks if the feed has gone silent. The code is in [trader.hpp](../../../engine/include/le/trading/trader.hpp).

## Why

Each step here is short. The hand-offs between cores would be a large part of the total. In a pipeline the order would only leave sooner if a stage were slow enough to need splitting, and none is.

A second benefit is simplicity: positions, open orders and the book all belong to one thread. They need no locks and are always consistent with each other.

## What it costs us

- Each turn makes at least three system calls (feed A, feed B, orders), even if nothing arrived.
- All work adds to the delay of the next packet. Printing or writing a file here would hurt.
- The kernel's receive buffer is the only queue in front of us. If a burst lasts too long, UDP packets are dropped and we must recover them ([013](013-market-data-transport.md)).
- One core is the limit.

## When it would be the wrong choice

When a stage is heavy, such as a large model or thousands of symbols with complex signals. Then either split symbols between several complete traders, or move the slow work to a side thread that publishes its latest result for the hot thread to read.

## How to check it

The trader keeps two histograms: packet received to decision, and packet received to order sent ([018](018-latency-measurement.md)). The second one includes the `send` system call. Neither includes the time a packet waited in the kernel before we read it. To compare, put an `SpscQueue` and a second thread between the book and the strategy and measure again.
