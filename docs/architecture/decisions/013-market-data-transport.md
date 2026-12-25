# 013: UDP multicast, two feeds, and retransmission

> **Changed later.** The first version used go-back-N. The receiver now keeps early packets and asks only for the holes: see [027](027-reorder-buffer.md). There is also a snapshot for late joiners: see [028](028-snapshot-service.md). The reasoning below is the original one, kept because it shows why the simple version came first.

## Problem

Every trader needs the same stream of book changes, at the same time, with nothing missing. If you miss one message, your book is wrong for the rest of the day.

## Options

**Sending**

| Option | Good | Bad |
|---|---|---|
| TCP to each trader | Reliable and ordered | The exchange sends one copy per trader, one after the other, so somebody is always last. A slow reader needs a buffer. A lost packet holds up everything behind it |
| **UDP multicast** | Send once; the network copies it to all receivers | Packets can be lost, repeated or reordered. We must handle that ourselves |

**Recovering**

| Option | Good | Bad |
|---|---|---|
| Second copy of the feed (A and B) | Hides most losses with no waiting at all | Twice the packets; both copies can be lost |
| Ask for only the missing messages (selective repeat) | Sends the least data | The receiver must store and sort later packets |
| **Ask again from the first missing one (go-back-N)** | The receiver needs no storage: it drops everything until the gap is filled | Resends messages that had already arrived |
| Snapshot channel: a full copy of the book from time to time | You can join late, or recover from a huge gap | A second protocol, and the snapshot must be matched to a position in the stream |

## Choice

- Messages are ITCH 5.0, packed in MoldUDP64 packets of at most 1,400 bytes. MoldUDP64 is Nasdaq's simple envelope: a 10-byte session name, the sequence number of the first message, and a message count.
- The session name is new for each run of the exchange. So numbers from two runs are never mixed.
- Each packet is sent on two feeds, A and B. The receiver takes whichever copy comes first and ignores the other. This is called **arbitration**.
- If both copies are lost, the receiver sees a jump in the numbers. It sends a request with the first missing sequence number to a retransmit server. The exchange answers from a **history ring**, a fixed-size buffer of recent messages (about 1 million by default). One request asks for at most 2,048 messages. If the answer does not close the gap, the receiver asks again after 5 ms.
- When it is quiet, the exchange sends **heartbeats** every 100 ms: packets with no messages that carry the next sequence number. Without them, a receiver could not notice that the last packet was lost.

All three sources (A, B and the retransmit answers) go into one function, `MoldReceiver::on_packet` in [mold_udp.hpp](../../../engine/include/le/net/mold_udp.hpp). The first copy of a number wins. So arbitration needs no code of its own.

```
seq:  1  2  3  4  5  6
A:    x  x  .  x  .  x
B:    x  x  x  .  .  x
      ok ok B  A  ^gap: request from 5, drop 6, then receive 5 and 6 again
```

## Why

Loss on a healthy local network is rare, and the A/B copies hide most of it. So the recovery path should be simple, not fast. Go-back-N has almost no state: one number, the next sequence we expect.

## What it costs us

- Double network traffic and double receive work.
- During a gap, the trader is working with an old book. So the trader pulls its quotes until the gap is closed. It also pulls them when the feed is silent for one second.
- The history ring is finite. If a receiver falls behind by more than the ring, it cannot recover. The exchange does not answer such a request, and the trader stays out of the market.
- A trader that starts late can only build a correct book if the whole day still fits in the ring. The [snapshot service](028-snapshot-service.md) was added for this.
- Both feeds go through the same program and, in the demo, the same network card. So A and B protect against single packet loss, not against a broken machine.

## When it would be the wrong choice

On the public internet or in most clouds, multicast is not available. For a few receivers that do not care about microseconds, TCP is simpler. If loss is common, use selective repeat, or add error-correcting packets.

## How to check it

`le_exchange` has `--drop-a=N` and `--drop-b=N`, which skip every N-th packet on a feed. With the same N on both, the same packet is lost twice, and only a retransmit can help. In tests, drop, repeat and reorder packets on purpose, and check that the receiver's book equals the exchange's book at the end. Test a gap at the very end of the stream, where only a heartbeat can reveal it. Test a gap larger than the history ring.
