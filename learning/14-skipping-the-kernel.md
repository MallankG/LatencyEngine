# 14. Skipping the kernel

Code: [xdp_receiver.hpp](../engine/include/le/net/xdp_receiver.hpp), [xdp_program.hpp](../engine/include/le/net/xdp_program.hpp), [xdp_frame.hpp](../engine/include/le/net/xdp_frame.hpp)

## Where the time goes

The **kernel** is the core of Linux. It owns the network card. When a packet arrives, a normal program gets it like this:

1. The card writes the packet into kernel memory.
2. The kernel checks the Ethernet, IP and UDP headers and finds the right socket.
3. Our program calls `recv`. That is a **system call**: the CPU switches from our program to the kernel and back.
4. The kernel copies the bytes into our buffer.

Steps 3 and 4 happen for **every packet**. Our own order book needs about 100 ns for a message, so the kernel's part is much bigger than ours. Making our code faster hardly helps any more.

**Kernel bypass** means receiving packets without most of this work.

## AF_XDP: shared memory with the kernel

We share one block of memory with the kernel and cut it into 2048-byte **frames**. Two rings say who owns which frame:

```
        "these frames are empty"
  us  ------- fill ring ------->  kernel
  us  <------- rx ring ---------  kernel
        "these frames hold a packet"
```

You already know these rings. They are the SPSC queue from [chapter 7](07-threads-without-locks.md), with the kernel as the other thread. The same acquire and release rules apply.

Checking for a packet is now one memory read. No system call.

## The filter

Taking *all* packets from the card would break ssh and everything else on the machine. So a small program runs **inside the kernel** for each packet:

- Is it UDP, for our feed's address and port? Send it to our rings.
- Anything else? Let the kernel handle it as usual.

Such a program is written in **BPF**, a tiny instruction set. The kernel checks it before it may run (the **verifier**): every read must come after a check against the packet's end, and it must finish. A broken filter is refused, so it cannot crash the kernel.

We wrote the 47 instructions by hand so that you can read them. People normally write this in C and compile it.

## What we must now do ourselves

The kernel used to give us just the payload. Now we get the raw frame:

```
Ethernet (14) | IPv4 (20 to 60) | UDP (8) | payload
```

So we check each header ourselves, and never trust a length written in the packet before comparing it with the real size.

## What it brought

Measured between two virtual network cards on one machine. The numbers are in [decision 029](../docs/architecture/decisions/029-af-xdp-receive.md):

- The typical delay fell by a bit more than one microsecond.
- The receiving core did about 14 times less work per packet.

**Be careful how you say this.** There was no real network card, so it is not a claim about real networks. Saying that by yourself in an interview is worth more than the number.

## What it costs

It needs root, a core that never sleeps, and more code. If our program is too slow, frames run out and packets are lost, just like before.

Real trading firms often use special cards (Solarflare with `ef_vi`) or **DPDK**, which takes over the whole card. The idea is the same: shared memory, rings, and polling.

## Exercises

1. **Run it** (needs root on Linux): `sudo scripts/xdp_bench.sh`
2. **Read it:** find the three places in the filter where it compares with `data_end`. What would the verifier say if you removed one?
3. **Break it:** in `poll()`, stop giving frames back to the fill ring. After how many packets does it stop?

## Questions

1. Why is `recv` in a loop still slow, even when it never sleeps?
2. Why does the fill ring need a release store?
3. Why do we keep a normal socket open next to it?
