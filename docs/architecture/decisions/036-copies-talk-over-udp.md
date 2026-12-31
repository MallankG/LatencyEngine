# 036: The copies talk over UDP, and each copy is one thread

## Problem

Every order waits until a second machine has it. So the way from copy to copy is on the path of every order. How do the messages travel, and which thread handles them?

## Options for the network

1. **TCP.** Nothing is lost and nothing comes in the wrong order.
2. **UDP.** Messages can get lost, come twice, or overtake each other.

## Options for the threads

1. **Two threads**, like the single exchange ([010](010-two-threads-busy-polling.md)): one for sockets, one for matching.
2. **One thread** for everything.

## Choice

UDP and one thread. One message is one packet: 48 bytes of header and up to 20 orders of 64 bytes. That fits into one Ethernet frame.

## Why

- Raft was made for a network that loses, repeats and reorders. With TCP we would pay for a promise that we do not need.
- TCP would even hurt. If one packet is lost, TCP holds back everything after it until the old one was sent again. For Raft the newer message is often enough.
- A dead connection must be noticed and opened again. UDP has no connection.
- With one thread there is no queue between network and matching. Matching takes tens of nanoseconds, the way to another copy takes many microseconds. A second thread would have almost nothing to do.
- One thread is also what the simulation runs ([033](033-simulated-cluster.md)). Real and simulated copies are the same code.

## What it costs us

- We have to notice lost messages ourselves. Raft does it: the leader knows from each answer how far a copy is, and sends the rest again.
- A message has at most 20 orders. A copy that comes back after a long time needs many messages.
- While a copy waits for its disk, it does nothing else. With `--wait-for-disk=1` orders that arrive meanwhile share the next trip.
- **No encryption and no password between copies.** A copy checks that a message comes from the address of a member. That finds wrong settings, not attackers. See [SECURITY.md](../../SECURITY.md).

On one computer the network is much better than a real one. So this layer can make itself worse on purpose: `--peer-delay-us`, `--peer-jitter-us` and `--peer-loss`.

## When it would be the wrong choice

Between data centres far apart, where many messages are on the way at once and somebody must take care not to flood the line. That is TCP's strength. And on a network you do not control: there you need encryption.

## How to check it

`ClusterNet.*` tests the packets. The kill test ([038](038-killing-real-programs.md)) runs with delay, uneven timing and 1% loss.
