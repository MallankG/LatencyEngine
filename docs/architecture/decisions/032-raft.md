# 032: Three copies that agree, with Raft

## Problem

The exchange ran as one program on one machine. The journal ([015](015-mmap-journal.md)) and the restart ([026](026-warm-restart.md)) bring it back after a crash, but only if the machine comes back too. Trading should go on when a machine dies, and no order that got a reply may be lost.

## Options

| Option | Good | Bad |
|---|---|---|
| A second machine that copies the journal | Simple, fast | When the two lose contact, neither knows whether the other one is dead. If both go on, there are two markets |
| The same, and a person decides who goes on | No wrong guess by a program | A break of minutes |
| The two ask a third party (a lock service) | Little code of our own | The third party is a cluster that has solved this same problem |
| **Three copies, a majority decides: Raft** | Two of three can go on, and there can never be two such groups | Every order waits for one round trip between machines |
| The same with Paxos | Older, proven | The paper leaves many parts open, and it is harder to explain |

A second question is **when to match**:

| Option | Good | Bad |
|---|---|---|
| Match first, agree while matching | Saves waiting time | If the leader dies in between, a trade must be undone that is already in its books |
| **Agree first, then match** | What is matched never changes | The reply waits for the round trip |

## Choice

Each copy keeps the same numbered list of commands, the **shared journal**.

1. One copy **leads**. Clients talk only to it. It gives each command the next number.
2. It sends the command to the other copies.
3. When more than half of the copies have it (two of three, counting the leader), the command is **agreed**.
4. Only then does the leader match it and send the replies and the market data.
5. The other copies match the same commands in the same order. Matching is deterministic ([009](009-single-threaded-matching.md)), so they hold the same books.

If the others hear nothing from the leader for a random time, one of them asks for votes. More than half of the votes make it the new leader. Three rules make this safe:

| Rule | Why |
|---|---|
| One vote per **term** (the number of the election), and it is on the disk before it is sent | Two groups of two among three machines always share one machine. It cannot vote for both |
| No vote for somebody whose list is less complete than mine | An agreed entry is on a majority. Every winner needs a majority. So some voter has the entry, and it refuses anybody who lacks it |
| A new leader counts copies only for entries of its **own** term | An older entry can be on most machines and still be replaced (figure 8 in the paper). So a new leader writes a first entry of its own at once, and that one settles everything before it |

The code is in [raft/node.hpp](../../../engine/include/le/raft/node.hpp), written from the [Raft paper](https://raft.github.io/raft.pdf) without a library. The shared books and accounts are in [cluster/replica.hpp](../../../engine/include/le/cluster/replica.hpp).

Details that the paper leaves to the reader, and what we do:

- **Pre-vote.** Before a copy starts an election, it asks whether it could win one. So a copy with a bad cable does not disturb the others each time it comes back.
- **A leader without followers steps down.** Otherwise it would keep its clients waiting while the others already trade under a new leader.
- **Many entries on the way at once.** The leader does not wait for one answer before it sends the next part. It goes back only once for each loss, not once for each refused message. After an election it may have to search for the place where the two lists agree, and does that one message at a time. A first version did not, and got stuck ([033](033-simulated-cluster.md)).
- **Cluster mode is a program option.** Without it, not one line of this runs, and the numbers in the [benchmarks](../../BENCHMARKS.md) stay as they are.

## Why

A majority is the smallest group that can exist only once. That is the whole idea, and everything else follows from it. With two of three copies gone, no majority is left, so **the exchange stops trading**. That is on purpose: one copy alone cannot know whether the other two are dead or are trading without it.

We write it ourselves because this repository is for learning, and because a library would bring its own threads, clocks and memory.

## What it costs us

- Every order waits for a round trip to a second machine.
- Three machines do the work of one. They make trading safer, not faster.
- For some time after a leader dies, nobody trades.
- **The list is never shortened.** A copy that restarts goes through the whole day again, and the file has a fixed size. Real systems save the state and drop the old part.
- **The group is fixed.** Raft has a procedure for changing the members while running. We do not have it.
- Raft trusts its members. It protects against machines that fall silent, not against machines that lie.

## When it would be the wrong choice

When a break of some seconds is acceptable: then restart from the journal. Or when a round trip is too slow for the business: then send the journal to a second machine without waiting, and accept that the last orders can be lost.

## How to check it

`tests/test_raft.cpp` checks each rule alone, and then runs 100,000 random stories of crashes and lost messages. [033](033-simulated-cluster.md) explains how, and how we know that these tests are strong enough.
