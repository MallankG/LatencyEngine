# 021: Normal kernel sockets, not kernel bypass

## Problem

A packet normally goes from the network card, through the Linux kernel, to our program. The kernel's part (interrupt, protocol processing, copy, system call) usually takes much longer than all of our own code.

**Kernel bypass** means that the program talks to the network card directly.

## Options

| Option | What it is | Good | Bad |
|---|---|---|---|
| **Kernel sockets** | The normal `send` and `recv` | Work on any Linux machine; kernel does TCP; normal tools work | System call and copy for each packet |
| Sockets + tuning | Busy polling in the kernel, moved interrupts, isolated cores | Same code, better tail | Needs root and careful setup |
| `AF_XDP` | A Linux socket type that shares packet memory with the program | Part of the kernel; works with many drivers | You build Ethernet, IP and UDP yourself; no TCP |
| DPDK | A user-space driver framework | Very fast; wide hardware support | Takes over the whole card; large library; no TCP included |
| `ef_vi` / Onload | Interfaces for AMD Solarflare cards | Standard in trading; Onload runs normal socket code | Needs that hardware |
| FPGA | Logic on the card itself | Fastest and very steady | A different skill, long development |

## Choice

Kernel sockets: non-blocking UDP and TCP, with `TCP_NODELAY` on order connections. See [socket.hpp](../../../engine/include/le/net/socket.hpp). `TCP_NODELAY` turns off Nagle's algorithm, which would hold back small messages to join them together. We also ask for `SO_BUSY_POLL`, which lets the kernel check the network card directly instead of waiting for an interrupt. It is only a hint: it often needs extra rights, and it does nothing on loopback.

## Why

- Anyone can build and run the project on a laptop, a container or a cloud machine.
- Everything above the socket (book, engine, protocols, risk) is the same with bypass.
- It keeps the project honest. We measure each part, and say clearly that the kernel is the largest part of the network path.

## What it costs us

- End-to-end latency is mostly kernel time. Work on our own code can hardly change it.
- The tail depends on what else the machine does.
- Results over loopback (inside one machine) do not include a network card or a cable. They cannot be compared with published numbers for real networks.

## When it would be the wrong choice

In real low-latency trading. There, bypass is usually the first big improvement, before any work on data structures. The socket code is kept separate from the logic, so a UDP receive path with `AF_XDP` was the natural first experiment. It now exists as an option: see [029](029-af-xdp-receive.md).

## How to check it

Compare the engine's own time per command with the full round trip in [BENCHMARKS.md](../../BENCHMARKS.md). The difference is mostly kernel, sockets and thread hand-offs. `perf trace` or `strace -c` shows how many system calls are made.
