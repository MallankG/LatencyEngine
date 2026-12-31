# 038: Killing real programs

## Problem

The simulation ([033](033-simulated-cluster.md)) is thorough, but its network, disk and clock are made up. Do the real programs survive too: with real sockets, real files, and a real `kill -9`? And how long is the market closed when the leader dies?

## Options

1. **Trust the simulation.** It runs the same Raft code. But not the journal file, the packets, or the client's connections.
2. **A few hand-written cases**: kill the leader, look what happens.
3. **Random kills under load**, and then compare everything with everything.

## Choice

Option 3, in one program: `le_cluster_lab`.

**`--mode=kill`** starts three real exchanges and four clients that trade all the time. The messages between the copies are slow, uneven, and 1% get lost. Two or three times a second, a random copy is killed, mostly the leader, and sometimes two copies at once. Each comes back after a short, random time. At the end:

1. All journals are the same, byte for byte.
2. All copies end in the same state.
3. The agreed list is played through the simple second engine. It must give exactly the replies that each client got: the same ones, in the same order, none missing, none twice.
4. Every request is in the list, and it counted once.
5. A listener got every message of market data once, in one session.

**`--mode=election`** repeats the test from section 9.3 of the [Raft paper](https://raft.github.io/raft.pdf): kill the leader of five again and again, and measure how long it takes until there is a new one.

## Why

Checks 3 and 4 do not ask the cluster whether it did well. They compare what clients really received with a second, simple program that has no Raft in it.

**Can this test fail at all?** Four bugs were planted in the real programs. Three were noticed at once. The fourth, "answer before it is agreed", was not: on one computer the copies are so close together that a kill almost never hits the short moment when only the leader has an order. That is why the network is slow in this test. With 0.5 to 1 ms between the copies, it was noticed in three runs out of three.

## What it costs us

- Real programs do not repeat exactly. A failure here gives journals and logs to look at, but not the same run again. For that there is the simulation.
- It cannot switch off the power. `kill -9` leaves everything in the kernel's memory, so this test says **nothing** about the difference between the two disk modes ([035](035-waiting-for-the-disk.md)). Only the simulation tests that.
- All programs share one computer. A real network can fail in more ways, for example in one direction only. The simulation does that too.

## When it would be the wrong choice

As the only test. Rare mistakes need thousands of runs, and this takes seconds for one.

## How to check it

```bash
cd engine
./build/apps/le_cluster_lab --mode=kill --seconds=20 --seed=7
./build/apps/le_cluster_lab --mode=election --trials=1000 --peer-delay-us=7500
```

Short versions run with the other tests (`ClusterKill.*`). The results are in the [benchmarks](../../BENCHMARKS.md).
