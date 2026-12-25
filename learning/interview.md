# Interview practice

Questions an interviewer could ask about this project, with short answers. Cover the answer, say yours out loud, then compare. If you cannot explain the *why*, go back to the chapter.

**How to answer:** first the short answer, then the reason, then the cost. Say what you measured and on what machine.

## The first question: "Tell me about this project"

> It is a small stock exchange and a trading client in C++20. The exchange takes orders over TCP, matches them on one thread, and publishes every change over UDP in Nasdaq's ITCH format. The client rebuilds the order book from that feed and quotes prices. I focused on predictable latency: no memory allocation while running, no locks, and data laid out for the cache. I checked it against a second, simple implementation and on a full day of real Nasdaq data.

Then stop talking. They will pick what interests them.

**Be honest about how it was built.** AI tools wrote much of this code. If asked, say so, and say what you did: what you studied, rebuilt, changed and measured. Do not claim that you wrote a part by hand if you did not. You will be asked to change it live.

## Order book

**Why not `std::map`?**
Each step in a tree is a jump to another place in memory, often a cache miss. The array of levels turns "find this price" into one subtraction, and a bitmap finds the next non-empty price in a few instructions. *Cost:* memory for empty prices, and a slower path for prices far from the market. ([002](../docs/architecture/decisions/002-price-ladder.md))

**What if someone sends a price far away?**
It goes into a small sorted list, the "cold" part. The best price is never there while the window has orders. If the market moves, the window moves with it. That is slow, but rare.

**How do you cancel in constant time?**
The order id contains the slot number of the order. One lookup, check that the id still matches, and unlink it from a doubly linked list.

**Why check the id again?**
The slot may have been reused. The other half of the id is a counter, so an old id does not match a new order.

**Why 32-bit indices instead of pointers?**
Half the size, so two orders fit in one cache line. They also stay valid if the memory moves, and can be written to a file.

## Threads

**Why is there one matching thread?**
All orders for one stock must be handled in one order anyway. One thread gives that without locks, and the same input always gives the same output. To grow, you give different stocks to different threads.

**Why does the queue need no lock?**
There is exactly one writer and one reader, and each index has one owner. The writer fills the slot, then stores the index with *release*. The reader loads it with *acquire*, so it also sees the slot.

**x86 already keeps this order. Why bother?**
The compiler may still reorder. And on ARM the CPU does too.

**What is false sharing?**
Two threads write different variables on the same cache line, so the line moves back and forth between cores. We put the two indices on separate lines.

**Why keep a cached copy of the other index?**
Reading the real one pulls a cache line from the other core. An old copy is safe: there is at least that much room.

**What if the queue is full?**
The IO thread stops reading from clients. TCP then slows them down. Nothing is dropped. The IO thread never waits inside the queue, or both threads could wait for each other forever.

## Network

**Why UDP for prices and TCP for orders?**
Prices go to many receivers, and nobody should wait for a slow one. Orders must arrive, once, in order.

**You lost a packet. What happens?**
Each packet carries a sequence number, so I see the gap. First, the same data comes on a second feed. If both lost it, I ask for it again. Until the gap is filled the trader pulls its quotes, because its book may be wrong.

**What if the last packet before a quiet period is lost?**
Heartbeats carry the next sequence number, so I still notice.

**Why must you handle a partial read on TCP?**
TCP is a stream of bytes. One `recv` can return half a message or three of them.

**What does kernel bypass bring?**
No system call per packet. See [chapter 14](14-skipping-the-kernel.md), and say that it was measured on a virtual cable, not a real card.

## Measuring

**How fast is it?**
Give a number *with* its conditions. Take it from [BENCHMARKS.md](../docs/BENCHMARKS.md) and say: which operation, how many orders in the book, what machine, median or p99.

**Why p99 and not the average?**
The average hides the slow cases, and those tend to come when the market is busy, which is when they cost the most.

**What is coordinated omission?**
A test that waits for each answer sends nothing while the system is stuck, so it measures one slow request instead of the hundred that should have been sent. ([Chapter 10](10-measuring-honestly.md))

**What made the biggest difference?**
Layout and prefetching. In the feed handler we know the next messages already, so we ask for their memory early. On real Nasdaq data that nearly halved the time per message.

**Tell me about something that did not work.**
Prefetching one step gave no reliable gain, because finding the order needs *two* memory jumps: hash table, then order. Doing it in two steps worked. On a small book it is slower, because the data is in the cache already. ([019](../docs/architecture/decisions/019-prefetch-lookahead.md))

## Correctness

**How do you know it matches correctly?**
A second engine, written in the simplest way, gets the same millions of random orders. Every event must be equal. Also fuzzing, memory and thread checkers, and a full real trading day that ended with zero orders left over.

**What would those tests miss?**
A rule that I misunderstood the same way in both engines. For that there are small tests with the expected result written by hand.

**What happens after a crash?**
Every command is in a journal before it is handled. Matching gives the same output for the same input, so replaying the journal gives the same state. *Limit:* a power cut can lose the last commands, because we do not wait for the disk.

## They may ask you to write

Practise these on paper, 20 to 30 minutes each:

1. An SPSC ring buffer with acquire and release.
2. A fixed-size object pool with a free list.
3. An order book with add, cancel, and best price. Then discuss making it faster.
4. A matching loop for limit orders with price-time priority.
5. A function that takes a TCP byte stream and returns whole messages.

## The browser version

**How do you know the browser runs the same thing as Linux?**
One fixed market with lost packets, an auction and a crash is squeezed into a few hashes. The Linux test and the browser test must both get the same numbers. A visitor can press a button and check it too.

**Why no server?**
Nothing needs one. The engine is 170 KB of WebAssembly, every visitor gets a private market, and there is nothing to pay for or to attack.

## Questions that go beyond the project

**What would you change for real production use?**
Encrypted logins, a second exchange process that takes over when the first dies, a real network card with bypass, cores reserved for the hot threads, and monitoring.

**What is the slowest part now?**
The network path through the kernel, not our code. That is why the next big step is bypass and not a faster order book.
