# 028: A separate program that hands out snapshots

## Problem

A trader that starts late needs all resting orders. It could only ask the exchange to repeat every message since the start. That is slow, and once the history ring has overwritten the first message, it is impossible.

## Options

| Option | Good | Bad |
|---|---|---|
| A larger history | Nothing new | Only moves the limit. Joining gets slower all day |
| The exchange sends snapshots | It always has the newest book | Extra work in the program that must be fastest |
| Snapshots by multicast, again and again | Any number of listeners for the same cost | Uses the network all day, and a lost packet means waiting for the next round |
| **A separate program that listens to the feed, and TCP** | No work for the exchange. TCP takes care of loss | One more program to run |

## Choice

`le_snapshot` ([snapshot.hpp](../../../engine/include/le/exchange/snapshot.hpp)) is an ordinary feed listener with a book. A client connects by TCP and gets the session name, the directory, every resting order as an ITCH "add" message with the best queue place first, and the number `next` of the first message that is **not** included.

The hard part is to join the snapshot and the live feed without a hole. The trader (`--snapshot`) does it in this order:

1. Open the feeds and collect the live messages in the reorder buffer ([027](027-reorder-buffer.md)). Deliver nothing.
2. Connect to the service. The service makes the snapshot **after** the client arrived.
3. Load the snapshot, throw away live messages before `next`, and go on from there.

If the service is a little behind the trader, the small hole is repaired by retransmission as usual. If there is no service, or it answers wrongly or not at all, the trader uses retransmission for everything, as before.

**Bad clients.** All who wait share one snapshot, and there are at most ten per second. Sending never waits. After 10 seconds a client that has not read everything is cut off. There are 16 places. What a client sends is never read.

## Why

A crash or an overload of this program does not touch the exchange or the traders that are already running.

## What it costs us

- The service itself must start while the first messages are still in the history ring.
- While it makes a snapshot, it does not read the feed. The socket buffer must bridge this time.
- 16 slow clients can take all places for 10 seconds. Everybody else uses retransmission for that time.
- Memory for up to 16 snapshots in the worst case.
- If more than 4,096 live messages arrive before the snapshot is loaded, the rest comes by retransmission.
- No login. The data is public anyway, but a forged service could show a wrong book.
- A trader that falls behind the history ring later in the day does not ask for a new snapshot. It must be restarted.

## When it would be the wrong choice

With hundreds of listeners that all start at the same moment. Then snapshots by multicast are better.

## How to check it

`Snapshot.WorksAfterTheHistoryWasOverwritten` is the case that was impossible before. `Snapshot.LateTraderHasTheSameBooks`, `Snapshot.WithoutTheServiceRetransmissionDoesTheJob` and `Snapshot.SlowAndHostileClientsDoNotHurt` cover the rest, all in [test_snapshot.cpp](../../../engine/tests/test_snapshot.cpp). The demo starts a late trader at the end.
