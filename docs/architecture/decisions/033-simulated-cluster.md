# 033: A whole cluster in one test, and bugs planted on purpose

## Problem

A mistake in Raft shows up only when a crash, a late message and an election meet in one special order. On real machines that may take a year, and then nobody can repeat it. How do we find such mistakes, and how do we know that the test would have found them?

## Options

| Option | Good | Bad |
|---|---|---|
| Start real programs and kill them | Tests the real thing | Slow, and a failure can hardly be repeated |
| A formal model, for example in TLA+ | Checks every possible order | Checks the model, not the C++ code |
| **Real code, made-up world** | Thousands of bad days per minute. The same seed gives the same day | The made-up world may be kinder than the real one |

We do the first one too, but later and for another purpose ([038](038-killing-real-programs.md)).

## Choice

`raft::Node` reads no clock, opens no file and no socket. The time comes in as a parameter. Everything else goes through two small interfaces, `Log` and `Host`. The exchange around it, `ClusterNode`, is built in the same way. So the test provides the world, and all of it comes from one seed:

| | [raft/scheduler.hpp](../../../engine/include/le/raft/scheduler.hpp) | [cluster/sim.hpp](../../../engine/include/le/cluster/sim.hpp) |
|---|---|---|
| What runs | Raft alone | The whole exchange, with clients that trade |
| Time | None. A random choice says what happens next | Made-up nanoseconds |
| Trouble | Messages lost, doubled, in any order. Crashes between any two steps. Power failures | The same, and also network cuts, broken client connections, and strikes at the worst moment: at a new leader, at somebody who has just voted |
| Good at | Rare orders of events in Raft | Mistakes between Raft, the exchange and the clients |

After every step a referee checks:

1. There are never two leaders in one term.
2. A new leader has every entry that was agreed in an earlier term.
3. What one machine once called agreed never changes, on any machine.

At the end everything is repaired, and then:

4. All machines have the same books, accounts, replies and market data.
5. The agreed list, played through the simple second engine ([022](022-differential-testing.md)), gives **exactly the replies that the clients got**.
6. Every request of every client counts, and counts once.

### Planted bugs

A test that never fails proves little. So the code contains 14 well-known mistakes, chosen by a template parameter (`enum class Bug` in [raft/types.hpp](../../../engine/include/le/raft/types.hpp)). Normal builds use `Bug::None`, and the compiler removes every trace of the others. For each mistake there is a test that fails if the simulation does **not** notice it.

| Planted | What goes wrong |
|---|---|
| `vote-twice`, `forget-vote` | Two leaders in one term |
| `vote-for-short-log` | A leader that lacks agreed entries |
| `count-old-entries` | Figure 8 of the paper: an entry counts as agreed and is replaced later |
| `count-too-few` | Half of the copies is taken for a majority |
| `skip-match-check`, `commit-unverified` | A follower takes over or believes something it never compared |
| `cut-on-old-message` | A late message makes a follower throw away good entries |
| `ack-before-disk`, `vote-after-loss` | Confirmed entries are gone after a power failure |
| `follow-old-leader` | A leader that was replaced still gives orders |
| `answer-before-agreed` | A client gets a reply for an order that is lost later |
| `no-request-numbers` | An order that was sent again trades twice |
| `local-clock` | The copies disagree about the market data |

## Why

Our first simulation ran the whole exchange, and three planted bugs went unnoticed in hundreds of runs: `forget-vote`, `ack-before-disk` and `follow-old-leader`. Real-looking networks rarely produce the order of events that these need. Making the crashes nastier helped, but `count-old-entries` still got through. Only the second simulation, which has no time at all and picks any message at any moment, catches every Raft mistake within seconds. Without planted bugs we would have called the first one good enough.

The planted bugs also found a mistake in the referee. Rule 2 first said that a new leader has *every* agreed entry. One run in 5,000 broke it with correct code: late votes made somebody leader of an **old** term. That is allowed and harmless, because nobody follows such a leader. The paper promises it only for later terms, and now the rule says so.

### A real bug, found once in 2,000 runs

The planted bugs were all noticed, and the first thousands of runs passed. Then 2 runs of 4,000 ended with "the cluster did not settle". The same seeds failed in the same way each time, so the cause could be read from the messages:

1. A new leader sends many entries at once to a follower that still has leftovers from an old leader.
2. The follower refuses all of them. Each refusal says where to try next, and that is a guess.
3. The refusals arrive in another order. The leader takes the wrong guess and sends everything again, and gets the same mix of refusals.

This went on forever. No agreed order was lost, but one copy never caught up, so the cluster had one spare less, and nobody was told. Now a refusal also says how far the two lists were compared. If the follower only guesses, the leader sends **one message at a time** until they agree. `Raft.AFollowerWithLeftoversCatchesUpInAnyOrder` repeats the case. After that, 12,000 new runs passed.

The first repair was right but slow: it searched after every message that was late, so copies that came back needed longer to catch up. The simulation did not notice, because it checks what is true and not how long it takes. The kill test ([038](038-killing-real-programs.md)) did.

## What it costs us

- The code must never look at a clock or a file by itself. Everything has to be passed in.
- The real sockets and the real disk are not covered here.
- Random runs do not prove that there is no bug. They only make it unlikely that a common one is left.

## When it would be the wrong choice

When several threads share the state: a simulation in one thread does not find data races.

## How to check it

```bash
le_cluster_sim --runs=500                          # correct code: 0 failed
le_cluster_sim --runs=100 --bug=vote-twice         # must fail
le_cluster_sim --bug=list                          # all names
le_cluster_sim --seed=13 --trace=1 --bug=vote-twice   # one run, step by step
```

Some bugs need Raft alone to show up. `RaftBugs.*` in `tests/test_raft.cpp` covers all eleven Raft bugs, `ClusterBugs.*` in `tests/test_cluster_sim.cpp` the three of the exchange.
