# 13. Coming back after a crash

Code: [accounts.hpp](../engine/include/le/exchange/accounts.hpp), [journal.hpp](../engine/include/le/exchange/journal.hpp), [exchange.hpp](../engine/include/le/exchange/exchange.hpp), [snapshot.hpp](../engine/include/le/exchange/snapshot.hpp)

Everything so far worked while all programs stayed alive. This chapter is about what happens when they do not.

## Who are you?

At first, a client *was* its TCP connection. Then the cable is pulled for a second, the client reconnects, and it is a stranger. Its old orders belong to nobody.

So the first message is now a **login**: account number and secret. Orders belong to the **account**. After the login, the exchange sends the list of orders the account still has. The client compares it with its own list and knows the truth.

Two details that interviewers like:

- **Constant-time compare.** A normal compare stops at the first wrong letter. By measuring the time, an attacker could guess a secret letter by letter. Ours always looks at every byte.
- **The secret is sent as plain text.** Anyone who can record the network sees it. Real systems use encryption. Knowing the limits of your own system is part of the job.

## Is the other side still there?

TCP does not tell you that the other program is frozen, or that the cable is out. Silence looks like "nothing to say".

So both sides send a small **heartbeat** when they have nothing else to send. No sign of life for about 5 seconds means dead.

## The journal becomes useful

From [chapter 9](09-the-whole-system.md): each command is written to a file before it is handled. And the engine is **deterministic**: the same commands give the same result.

Together that gives you recovery almost for free. Start a fresh engine, run all old commands through it, and you have the same books, the same order ids and the same owners.

```
journal:  [new][new][cancel][new]...   --replay-->   the same books as before
```

There is no second "save format" that could disagree with the engine. The engine *is* the loader.

## Where does the good part end?

If only the program crashed, the file is complete. If the **power** failed, it may not be: the disk may have the newest page but not the one before it.

So each record is 64 bytes: the command, its number, and a **checksum**, a short value computed from the other bytes. If one bit changes, the checksum no longer fits. On restart we read until the first bad record and cut there.

**A subtle trap.** After a power failure, some lost commands may have created orders whose ids clients already saw. If the restarted exchange gave out the same ids again, a client could cancel somebody's new order by mistake, or its own wrong one. So the id counter jumps ahead by 16 million.

## Joining late

A trader that starts at noon has missed all messages since the morning. It could ask for each one, but the exchange keeps only the last million.

The answer is a **snapshot**: all resting orders right now, plus the number of the next message. The hard part is joining it to the live feed without a hole:

1. **First** listen to the live feed, and keep the messages without using them.
2. **Then** ask for the snapshot. It says: "valid up to message 5,000".
3. Load it. Throw away kept messages up to 5,000. Apply the rest.

Swap steps 1 and 2 and you may lose the messages in between. This pattern is everywhere: database replicas, chat apps and caches all join a snapshot with a stream in this way.

The snapshot comes from a **separate program**. The exchange does no extra work, and if the snapshot program crashes, trading goes on.

## Exercises

1. **Crash it:** start the exchange with `--journal=/tmp/day.journal`, send orders with `le_loadgen`, then `kill -9` the exchange. Start it again with `--recover=1` and read what it prints.
2. **Damage it:** change one byte in the middle of the journal. Guess what `le_journal_replay` says, then try. Try again with `--cut=1`.
3. **Think:** recovery reads the whole day. How would you make it faster, and what new risk would that bring?

## Questions

1. Why can the engine rebuild its state from commands alone?
2. Why throw away *good* records that come after a bad one?
3. Why must the trader listen to the live feed before it asks for the snapshot?
