# Product, on one page

## What it is

LatencyEngine is a small stock exchange and a small automated trader, written in C++20 for Linux. A web page runs the same code in the browser. They talk over real network protocols on one machine or on a local network. You can run the whole system with one script, change any part, and measure the effect.

## Who it is for

- **The owner**, who knows data structures and algorithms, and wants to learn how low-latency systems work by building one.
- **Readers** who want small, complete examples: an order book, a lock-free queue, a UDP feed with recovery.

## The problem

Low-latency ideas are often taught one at a time: a queue here, a cache trick there. It is hard to see how they work together, what each one costs, and whether it helped. Real systems that show this are private.

## What you can do with it

| You want to | You use |
|---|---|
| Try it without installing anything | The web page in `frontend/` |
| See everything run together | `engine/scripts/demo.sh` |
| Run your own exchange, trader and load | `le_exchange`, `le_trader`, `le_loadgen` |
| Build books from a real Nasdaq file | `le_itch_replay` |
| Prove that a run can be repeated exactly | `le_exchange --journal=...`, then `le_journal_replay` |
| See what happens when packets are lost | `le_exchange --drop-a=... --drop-b=...` |
| Start again after a crash, with the same orders | `le_exchange --recover=1` |
| Go on trading when a machine dies | `le_exchange --cluster=...`, three times |
| Try that under random crashes | `le_cluster_sim`, `le_cluster_lab` |
| Join late without reading the whole day | `le_snapshot`, then `le_trader --snapshot=...` |
| Run an auction | `le_admin` |
| Learn one hardware effect at a time | The programs in `engine/labs/` and the [learning folder](../learning/README.md) |
| Understand why something is built this way | The [decision pages](architecture/README.md#index-of-decisions) |

## What makes it good

1. **Correct first.** A simple second engine checks the fast one, event by event.
2. **Measured, not claimed.** Results come from programs in this repository, with their conditions. See [BENCHMARKS.md](BENCHMARKS.md).
3. **Honest about limits.** Every decision page says what it costs and when it would be wrong.
4. **Small enough to read.** One person can read all of it.

## What it is not

It is not a real exchange, not a way to make money, and not safe to put on the internet. See [SECURITY.md](SECURITY.md). The profit that the trader prints is simulated, against random orders.
