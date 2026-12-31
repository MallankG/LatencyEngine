# 015: A journal in a memory-mapped file

## Problem

If the exchange stops, we want to know exactly what happened. Matching is deterministic ([009](009-single-threaded-matching.md)), so it is enough to save the **commands**. Running them again gives the same trades and the same book. The question is how to save them without slowing down matching.

## Options

There are two kinds of crash. In a **process crash** our program dies but the machine lives. In a **machine crash** the power fails or the kernel dies.

| Option | Survives process crash | Survives machine crash | Cost on the hot path |
|---|---|---|---|
| `printf` / buffered file | Loses the buffer | No | Low, with random pauses |
| `write()` per command | Yes | No | One system call per command |
| `write()` + `fsync()` per command | Yes | Yes | Waits for the disk: far longer than matching |
| `fsync()` per group of commands | Yes | Yes, if replies wait for it | Smaller per command, but replies are delayed |
| **`mmap` file, copy into it** | Yes | Only what the kernel already wrote out | One 64-byte copy, a small checksum and one store |
| Replication to a second machine | Yes | Yes | A network round trip, or a small risk window if you do not wait |

## Choice

The matching thread appends each `Command` to a memory-mapped file, then runs it. `mmap` makes a file look like memory. When we copy bytes in, the kernel keeps them in its **page cache** (file data held in RAM) and writes them to disk later. The code is in [journal.hpp](../../../engine/include/le/exchange/journal.hpp).

- The whole file is created at startup with real disk blocks (`posix_fallocate`), and its pages are loaded then (`MAP_POPULATE`). So a full disk is found before trading, and page faults happen before trading.
- The header holds the number of symbols, the pool size and a command count. The count goes up with a **release** store after the command is written. So after a process crash, a half-written command is never counted.
- The last part of the file is kept for cancels: one place for each order that could be resting. When only that part is left, new orders and changes get `JournalFull`, but clients can still take their orders out. In this part only cancels that succeed are written, so a flood of failing cancels cannot use it up.
- An existing file is never overwritten. It may be the only record of a crash.

`le_journal_replay` reads the file, runs a fresh engine twice, and compares the two state hashes.

## Why

It is the cheapest way to survive a process crash. The page cache belongs to the kernel, so our program can die right after the copy and the data is still there.

The command is saved before it is processed. So there is never a trade without a record of what caused it.

## What it costs us

- **Power loss can lose the newest commands**, even ones that clients already got replies for. We say this openly. Real exchanges replicate to other machines first. So does our cluster mode ([032](032-raft.md)).
- After the kernel writes a page to disk, the next write to that page can cause a small page fault. The kernel may also make us wait while the write is in progress. So the journal adds some tail latency.
- Fixed capacity. When it is used up, trading stops and only cancels work.
- After a power loss, the count may have reached the disk before the commands it counts. So each record has a sequence number and a checksum (added with [026](026-warm-restart.md)), and a damaged end is noticed.
- The journal is tied to the struct layout and the engine version. If the matching rules change, old journals give different results.
- The file is large: 64 bytes for every command, including rejected ones.

## When it would be the wrong choice

Whenever a client has been promised that the order is safe after a power failure. Then you need replication, or group `fsync` before sending replies.

## How to check it

- Run the exchange with `--journal=FILE`. At exit it prints a state hash. `le_journal_replay --journal=FILE` must print the same one.
- Kill the exchange with `kill -9` while it is busy, then replay.
- Cut the file short. The reader must refuse it with a clear error, because the header promises more commands than the file holds. `--cut=1` accepts it up to the last good command.
