# 16. Three machines that agree

After chapter 13 the exchange can come back after a crash, if its machine comes back. This chapter removes the "if". Three exchanges keep the same journal, and any one of them may die.

## Why not two?

Two machines, A and B. B hears nothing from A any more. Is A dead, or is only the cable broken?

B cannot know. If B goes on and A is alive, there are two markets, and both sell the same shares. This is called **split brain**. No clever message solves it, because the cable is what is broken.

With three machines there is an answer: **go on only if you are in a group of more than half.** Two of three is such a group. And there can never be two such groups at the same time, because two groups of two among three machines must share one. That sentence is the whole chapter. The rest is detail.

## The shared journal

You know from chapter 13: the same commands in the same order give the same books. So the machines do not have to agree about books. They have to agree about **a numbered list of commands**.

```
          1     2     3     4     5
A leader [new] [new] [cxl] [new] [new]
B        [new] [new] [cxl] [new]           entry 4 is on A and B: agreed
C        [new] [new]                       entry 5 is only on A: not agreed
```

One machine leads. It gives each order the next number and sends it to the others. When two of three have it, it is **agreed** (the paper says *committed*). Only then is it matched and answered.

Why this order? Look at entry 5. If A had matched it at once and told the client "you bought 100 shares", and then died, B and C would go on without it. The client would have bought shares that nobody sold.

## Choosing a leader

Time is divided into **terms**: 1, 2, 3... Each term has at most one leader.

1. The leader speaks at least every 30 ms, even if it has nothing to say.
2. Each follower waits a random time between 150 and 300 ms. Every message from the leader starts the wait again.
3. Whoever wakes up first says: "Term 5. Please vote for me."
4. More than half of the votes, its own included, make it the leader.

Why random? If all woke up together, all would vote for themselves, and nobody would win. This is a **split vote**. Then they wait again, for a new random time.

## Three rules, and the accident behind each one

**Rule 1: one vote per term, and the vote is on the disk before it is sent.**
Without the disk: B votes for A, crashes, comes back, has forgotten it, and votes for C in the same term. Two leaders.

**Rule 2: no vote for somebody whose list is less complete than mine.**
Without it: C from the picture above could win and lead without entries 3 and 4. But 4 was agreed, and a client got a reply. With the rule, C needs a vote from A or B. Both have entry 4, and both refuse.

**Rule 3: a new leader counts copies only for entries of its own term.**
This is the famous hard one, figure 8 in the paper. An entry of an *earlier* term can be on most machines and still be thrown away, because a machine with a newer last entry can win against it. So a new leader writes an entry of its own first. When that one is agreed, everything before it is safe too.

Find all three in [raft/node.hpp](../engine/include/le/raft/node.hpp). Each has a planted bug next to it that switches the rule off.

## Sending an order twice, trading it once

Your order was on its way when the leader died. No reply came. Is it in the list or not? You cannot know, so you must send it again, and it must not count twice.

The trick is the one from chapter 8: **numbers**. The client numbers its requests. The number of the last one is part of the shared books, so every new leader knows it. Request 32 arrives and the last was 32? Skip it. The replies are numbered in the same way, so a client can say "I have everything up to 57", and gets the rest.

## Memory or disk?

"B has it" can mean in memory or on the disk.

- **A program that crashes** loses nothing in either case. What it wrote already belongs to the kernel.
- **One machine without power** may lose its newest entries. The other two still have them. But careful: when it comes back, it must not vote as if nothing had happened. It confirmed entries that it no longer has. So it stays silent until a leader has given them back.
- **All machines without power at the same time**: only what was on the disks is left.

On our test machine the disk makes an order six to seven times slower. The numbers are in [BENCHMARKS.md](../docs/BENCHMARKS.md#three-exchanges-instead-of-one).

## How do you test this?

You need a crash between two lines of code, together with a late message, during an election. On real machines you may wait a year.

So the Raft code never looks at a clock, a file or a socket. Everything comes in from outside. A test can then play the outside: it holds all messages in a bag and picks one at random, or loses it, or crashes somebody. One number, the seed, decides everything. If run 4711 fails, run 4711 fails tomorrow too.

And how do you know that the test is good? **Break the code on purpose.** We planted 14 known mistakes. Our first simulation missed three of them, although it looked thorough. That is why there are two.

It also found a mistake that nobody had planted, once in about 2,000 runs. Read the story in [decision 033](../docs/architecture/decisions/033-simulated-cluster.md), and try to find the flaw yourself after step 2.

## Try it

In the web page, tab "Cluster": send an order and switch off the leader before the answer comes.

Then with real programs, in the `engine/` folder:

```bash
./build/apps/le_cluster_sim --seed=13 --trace=1 --bug=vote-twice
```
```bash
./build/apps/le_cluster_lab --mode=kill --seconds=10
```

## Exercises

1. **On paper:** five machines. How many may die? How many with four machines? Why does nobody use four?
2. **Break it:** in `raft/node.hpp`, remove rule 2, without looking at how the planted bug does it. Which test fails first? Read its message until you can tell the story of what happened.
3. **Measure it:** run `le_cluster_lab --mode=election --trials=200` with `--peer-delay-us=0` and then with `7500`. Why does the time grow by much more than the delay?
4. **Build it:** when the leader is stopped with Ctrl-C, it could tell a follower to start an election at once. How much shorter is the silence?

## Questions

1. Why can there never be two groups that both go on?
2. Why is an order matched only after it is agreed?
3. Why must a vote be on the disk before it is sent, even in the mode that does not wait for the disk?
4. A new leader finds an old entry on two of three machines. Why may it not call it agreed yet?
5. Two of three machines are gone. Why does the last one stop, although it has all the orders?
6. Why does the opening time of the market data come from the shared journal?
