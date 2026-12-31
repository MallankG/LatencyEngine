# 026: Restart from the journal

## Problem

After a crash, the journal ([015](015-mmap-journal.md)) could show what had happened, but a new exchange still started with empty books. And after a power failure, nobody could tell where the good part of the file ended.

## Options

**Getting the state back**

| Option | Good | Bad |
|---|---|---|
| Start empty | Simple | All resting orders are gone |
| **Replay the whole journal** | Uses only code we have and test: the engine is deterministic | Takes longer the longer the day was |
| Save the state from time to time, replay only the rest | Fast restart | A second format that must match the first exactly |
| A second machine that takes over | Hardly any break | Agreement between machines is a large topic |

**Finding the good end**

| Option | Good | Bad |
|---|---|---|
| Trust the count in the header | Nothing to do | After a power failure, the count can be on the disk before the records it counts |
| **Number and checksum in every record** | Finds missing, old and half-written records | 16 more bytes for each command |

## Choice

`le_exchange --journal=FILE --recover=1`:

1. Read records until the first one with a wrong number or checksum. **Cut the file there.**
2. Replay the good part through a fresh engine.
3. Cancel the orders of accounts that did not ask to keep them, or that are no longer in the accounts file. The exchange was down, so everybody was disconnected, and this is what a disconnect does.
4. Go on writing to the same file.
5. Publish the remaining orders as new "add" messages in a new feed session, best queue place first.

A record is now 64 bytes, exactly one cache line. A login that changes `keep_orders` writes a small note into the journal, so step 3 knows the last wish of each account.

## Why

A process crash loses nothing: the written pages belong to the kernel. The order IDs continue where they were, because the counter is part of the replayed state.

A **power failure** can lose commands whose IDs clients have already seen. Using such an ID again would be dangerous. So after every run that was not closed properly, the ID counter jumps ahead by 16 million. This jump is a note in the journal too.

## What it costs us

- The newest commands can still be lost in a power failure. We notice damaged records, but if the header did not reach the disk either, we cannot say how many are missing.
- Good records behind a damaged one are thrown away. They were based on something we no longer know. Copy the file first if you want to study it.
- The jump needs `MatchingEngine::skip_ids`.
- Restart time grows with the journal. The symbols and `--max-orders` must be the same as before.
- Clients must log in again and compare the list of open orders with their own.
- The feed session is new. Traders must start again with an empty book.

## When it would be the wrong choice

When a break of some seconds is too long, or no order may ever be lost. Then you need more machines that follow along: the cluster mode ([032](032-raft.md)).

## How to check it

`Recovery.BooksIdsAndOwnersSurviveACrash` restarts from a copy of the file taken while the exchange was running, which is what `kill -9` leaves behind. `Recovery.DamagedEndIsCutAtEveryPlace` breaks each record in turn. `Journal.EveryChangedBitOfARecordIsNoticed` flips every single bit of a record.
