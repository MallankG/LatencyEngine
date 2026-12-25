# 029: An optional AF_XDP path for receiving market data

## Problem

[Decision 021](021-kernel-sockets.md) says that the kernel is the largest part of our network path, and names `AF_XDP` as the first experiment. With a normal UDP socket, every packet costs a system call and a copy, even when we ask again and again without sleeping (**busy polling**). Can we receive the feed without them, and what does it really bring?

## How AF_XDP works

**XDP** is a hook in the kernel: a small program runs for each packet of one network card, before the normal network code. It answers "pass it on" or "send it somewhere else". An **AF_XDP socket** is such a "somewhere else". It shares a block of memory with our program:

1. We put empty frames (2048 bytes each) on the **fill ring**.
2. The kernel, or the card itself, writes a packet into a frame and puts it on the **rx ring**.
3. We read the packet from that memory, then put the frame back on the fill ring.

Both are single-producer single-consumer rings, like our [SpscQueue](008-spsc-queue.md). Looking for a packet is one memory read, not a system call.

## Options

| Option | Good | Bad |
|---|---|---|
| UDP socket, busy polling | Works everywhere, no rights needed | A system call and a copy per packet |
| Same with `recvmmsg` | One call for many packets | Helps only when packets are already waiting |
| **`AF_XDP`, own code** | No system call per packet; other traffic keeps working; you can see every step | Needs root; we parse Ethernet, IP and UDP |
| `AF_XDP` with libbpf and libxdp | Less code of our own | Two libraries and a second compiler step |
| DPDK, `ef_vi` | Faster on the right hardware | Takes over the card, or needs a special one |

## Choice

`AF_XDP` with our own small code, as an **option**. Normal sockets stay the default.

| File | Job |
|---|---|
| [xdp_receiver.hpp](../../../engine/include/le/net/xdp_receiver.hpp) | Memory, rings, choice of mode, `poll()` |
| [xdp_program.hpp](../../../engine/include/le/net/xdp_program.hpp) | The filter inside the kernel, written as a table of instructions |
| [xdp_frame.hpp](../../../engine/include/le/net/xdp_frame.hpp) | From raw frame to UDP payload; a pure function |
| [xdp_veth_lab.hpp](../../../engine/include/le/net/xdp_veth_lab.hpp) | A private toy network for the test and the benchmark |

There are three modes. We try them from best to worst, and `mode()` says which one we got.

| Mode | What happens |
|---|---|
| Native, zero copy | The card writes into our memory. Needs support in the driver |
| Native, copy | The filter runs in the driver, then the kernel copies the packet to us |
| Generic, copy | Works on any card, but only after the kernel built its own packet object |

## Details that matter

- **Only our feed is taken.** The filter compares destination address and port. Everything else, and everything unclear, goes to the kernel as before.
- **Nothing stays behind.** The filter is attached with a `bpf_link`. If our program dies, the kernel removes it. If somebody else's filter is already on the card, we stop with an error and do not replace it.
- **A normal socket stays open next to it.** To receive a multicast group, somebody must tell the switch with an IGMP message. The kernel does that when a normal socket joins. The same socket catches what the filter leaves alone: fragments, and packets on another receive queue. `poll()` looks there once in 16,384 calls, and `stats().fallback` counts what it finds.
- **Memory order.** We read the kernel's index with *acquire*, so we also see the packet it wrote before. We write our index with *release*, so the kernel cannot reuse a frame that we are still reading.
- **The UDP checksum is not checked.** On veth and loopback the sender leaves it unfinished, so a check would refuse good packets. The IP header checksum is checked.
- **One VLAN tag is accepted, its number is ignored.** The same address and port in two VLANs would be mixed up.

## What we measured

A sender and a receiver on two cores of a shared 4-core virtual machine (Linux 6.18, 2.1 GHz Xeon, gcc 13), 128-byte payload, 5 interleaved repeats. Time from just before `send()` until our code has the payload:

| Load | Receiver | p50 | p99 | p99.9 | Received |
|---|---|---|---|---|---|
| 10,000 packets/s | UDP socket | 3.14 us | 16.2 us | 139 us | all |
| | AF_XDP native, copy | 2.00 us | 16.6 us | 1490 us | all |
| | AF_XDP generic, copy | 1.86 us | 10.1 us | 138 us | all |
| 100,000 packets/s | UDP socket | 2.50 us | 24.5 us | 80 us | all |
| | AF_XDP native, copy | 1.42 us | 16.7 us | 168 us | all |
| | AF_XDP generic, copy | 1.29 us | 12.3 us | 92 us | all |
| No pause between packets | UDP socket | 2.44 us | 31.9 us | 451 us | all, 479,000/s |
| | AF_XDP native, copy | 1.40 us | 6.1 us | 43 us | all, 582,000/s |
| | AF_XDP generic, copy | 1.26 us | 8.9 us | 112 us | all, 601,000/s |

Work of the receiving core alone, emptying a buffer of 2000 waiting packets: **938 ns** per packet with the socket, **66 ns** with AF_XDP (native), 70 ns (generic).

**What this shows.** The median is 1.0 to 1.3 us lower, and the receiving core does about 14 times less work per packet. The p99 and p99.9 are mostly noise from the shared machine; do not compare them.

**What it does not show.**

- There is no real network card here. A **veth pair** is a cable made of software: no hardware, no DMA (the card writing to memory by itself), no interrupts. The packet still goes through the sender's whole kernel stack.
- On veth, the *sender's* core also runs the kernel's receive work. The packets/s in the last rows are limited by the sender. They are not the limit of the receiver.
- Zero copy was refused by veth (`EOPNOTSUPP`), so that mode is written but **never tested**. The same is true for a real card.
- Native was not faster than generic here. Do not expect the same on a real card: veth gets a finished kernel packet and must turn it back into a raw one for native mode.
- The socket was read with one `recv` per packet, as the trader does. `recvmmsg` would make the last comparison closer.

## What it costs us

- Root rights (network admin, BPF, raw sockets). Not possible in most containers.
- One core that never sleeps, as with busy polling before.
- Room for 4096 packets by default. When another program took our core in a run on a busier machine, AF_XDP lost 2 to 3% of the packets at full speed, and the UDP socket lost none. Raise `frames` if that can happen, or better, keep the core free.
- Packets above about 1750 bytes do not fit a frame. They are dropped and counted.
- One filter per card, so all feeds of a card share one `XdpReceiver`.
- We listen to one receive queue. A card with many queues must be told to put the feed there (`ethtool -N`).
- `tcpdump` does not see the packets that the filter takes away.

## When it would be the wrong choice

If the program must run without root, or the time inside our own code is much larger than two microseconds. On a card without native support, measure first. With a Solarflare card, `ef_vi` is the usual choice.

## How to check it

`sudo scripts/xdp_bench.sh` builds and runs the comparison. It uses its own network namespaces and never touches a real card.

In [test_xdp.cpp](../../../engine/tests/test_xdp.cpp):

- `XdpFrame.*` needs no rights: hand-built packets, every possible truncation, random damage.
- `Xdp.FilterAgreesWithTheParser` lets the kernel run the filter on 20,000 damaged packets and compares it with the parser.
- `Xdp.OtherTrafficStillReachesTheKernel` and `Xdp.ClosingGivesTheCardBack`: we do not break the network for others.
- `Xdp.*` is skipped with a reason where root or AF_XDP is missing. A skipped test proves nothing, so look for `SKIPPED` in the output.
