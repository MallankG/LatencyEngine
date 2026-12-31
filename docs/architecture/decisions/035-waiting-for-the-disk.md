# 035: With or without waiting for the disk

## Problem

"The follower has the order" can mean two things: it is in the memory of that machine, or it is on its disk. Memory is much faster. But what happens when the power fails?

## Options

| | Without waiting | Waiting (`--wait-for-disk=1`) |
|---|---|---|
| A copy confirms an order when | it is in the kernel's memory | `fdatasync` has returned |
| A program crashes (any number of them) | Nothing is lost | Nothing is lost |
| **One** machine of three loses power | Nothing is lost: the other two have it | Nothing is lost |
| **Two or three** lose power together | The last orders can be lost, **although clients got replies** | Nothing is lost |
| Cost | A network round trip | The same, and a trip to the disk on every copy |

A program crash is harmless in both modes. What a program wrote into the file belongs to the kernel, even if the program dies a moment later.

## Choice

Both, chosen at start. The default is not to wait.

**Votes always wait for the disk, in both modes.** A copy that forgets its vote could vote again in the same term, and then there are two leaders. Elections are rare, so this costs nothing in normal trading.

Without waiting there is one more trap, and it is not in the paper. The paper assumes that a copy never forgets what it confirmed. Here is what goes wrong if it does:

1. Copies A and B have order 100, so it is agreed. C does not have it yet.
2. B loses power for a second and comes back without order 100.
3. A dies. B and C are more than half. Neither has order 100, and they elect a leader. The order is gone, although only one machine lost power.

So a copy that comes back after a power failure **has no voice at first**. It does not vote and does not stand for election. It asks the leader how far the list goes, takes everything up to there, and only then counts again. In step 3, B stays silent, C has no majority alone, and the exchange stops instead of losing the order.

How does a copy know that the power failed? The journal header holds the kernel's `boot_id`, which is new at every start of the machine, and a mark that says whether the program was closed properly. Another `boot_id` and no mark: something may be missing.

**The two modes write in different ways.** Without waiting, the journal is a memory-mapped file ([015](015-mmap-journal.md)): saving an entry is one copy in memory, without a system call. The first version did the same with waiting, and called `msync`. Order to reply took about 1,900 µs. The reason: after a change through a mapping, ext4 must also save the time of the change, and that is a second, slow trip to the disk. A small test with three programs on one disk showed 680 µs for one wait with a mapping and 80 µs with `pwrite` + `fdatasync`. So with waiting, entries are written with `pwrite`, into space that was filled with zeros before.

## Why

The choice depends on the building. Three machines in three places rarely lose power together. Three machines on one power supply do.

## What it costs us

- Two modes to test. The simulation picks one at random for each run.
- Without waiting, a copy that comes back needs a living leader. **If all copies lose power together, none has a voice, and the cluster does not start by itself.** A person must look and decide (`--accept-loss=1`). That is on purpose: a program should not decide alone that lost orders are acceptable.
- We trust `fdatasync`. A disk that lies about it breaks the promise.

## When it would be the wrong choice

Waiting: when all copies have their own power supply and speed matters. Not waiting: when they share one.

## How to check it

The planted bugs `ack-before-disk` and `vote-after-loss` ([033](033-simulated-cluster.md)) break exactly these two promises, and must be noticed. `Raft.NoVoiceUntilTheLostEntriesAreBack` plays the story above. The measured cost is in the [benchmarks](../../BENCHMARKS.md).
