# 009: One thread does all the matching

## Problem

Many clients send orders at the same time. The result must be fair (first come, first served at each price) and repeatable. Should several threads match at once?

## Options

| Option | Good | Bad |
|---|---|---|
| One lock around the engine | Simple to add | Threads wait for each other, and the lock's cache line bounces between cores. Order of entry depends on who wins the lock |
| One lock per symbol | Different symbols run at the same time | Same problem on busy symbols; order of events across symbols is not repeatable |
| **Sharding**: one thread per group of symbols | No locks, scales with cores | Shared pool must be split; output of several engines must be merged into one feed |
| Lock-free book | Impressive | Extremely hard to get right; still slow under contention |
| **One thread for everything** | No locks, warm cache, one clear order of events | Limited to what one core can do |

## Choice

`MatchingEngine` is used by exactly one thread. It has no locks and no atomics. Commands come in through one queue and events leave through another ([008](008-spsc-queue.md)).

## Why

- Matching one order is a short job. The cost of passing cache lines between cores is of the same size as the job itself, so sharing the work gains little.
- One thread gives one order of events. Price-time priority needs that anyway.
- The engine reads no clock and no random numbers. The timestamp arrives inside the command. So **the same commands always give the same events**. That is called determinism. It makes the journal ([015](015-mmap-journal.md)) and the differential tests ([022](022-differential-testing.md)) possible.

## What it costs us

- Throughput stops at one core. One slow command delays everybody behind it.
- A crash in the engine stops all symbols.
- Any work that is not matching must be kept off this thread.

## When it would be the wrong choice

When the measured load is more than one core can handle. Then shard by symbol: each shard keeps the same single-threaded design. That is a natural next step, because symbols never interact inside the engine.

## How to check it

Compare the throughput in [BENCHMARKS.md](../../BENCHMARKS.md) with the load you need. Check determinism with `le_journal_replay`: it replays a journal twice and compares `state_hash()`. `MatchingState.HashIsRepeatableAndNoticesEveryDifference` checks that the hash itself is trustworthy. Check thread safety of the surrounding queues with a build using `-DLE_SANITIZE=thread`.
