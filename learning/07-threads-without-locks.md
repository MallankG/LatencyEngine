# 7. Threads without locks

Code: [spsc_queue.hpp](../engine/include/le/concurrent/spsc_queue.hpp). It is short. Every line matters.

## The job

The network thread passes commands to the matching thread. A `std::mutex` with a queue works, but if a thread has to sleep and be woken by the kernel, that costs microseconds. It also makes both threads fight over the same memory.

Our case is simpler: exactly **one** writer and **one** reader. That is **SPSC** (single producer, single consumer), and it needs no lock.

## A ring buffer

```
        head (reader's next)      tail (writer's next)
              v                        v
 slots: [ ][ ][C][D][E][F][G][H][I][J][ ][ ]
```

- Writer: fill `slots[tail]`, then add 1 to `tail`.
- Reader: read `slots[head]`, then add 1 to `head`.
- Empty when `head == tail`. Full when `tail - head == Capacity`.

Only the writer changes `tail`. Only the reader changes `head`. Nobody ever writes the same variable.

The numbers only grow. `& kMask` turns them into a slot, which is why the capacity is a power of two.

## The hidden problem: reordering

The writer does two things:

```cpp
slots_[t] = v;      // 1. write the data
tail_ = t + 1;      // 2. say "it is ready"
```

You would think step 1 happens before step 2. For **another thread**, it may not. The compiler and the CPU are both allowed to reorder them, because in one thread you could not tell. The reader could see the new `tail` and read a slot that is not written yet.

## Acquire and release

```cpp
// writer                                          // reader
slots_[t] = v;                                     if (tail_.load(acquire) != h)
tail_.store(t + 1, release);                           out = slots_[h];
```

- **release** store: "everything I wrote before this is visible to whoever sees this value."
- **acquire** load: "if I see that value, I also see everything written before it."

Think of a parcel. *Release* is sealing the box and then putting up the flag. *Acquire* is checking the flag before opening the box.

| Order | Promise | Use here |
|:---|:---|:---|
| `relaxed` | The value itself is never torn. No promise about other memory | Reading your *own* index |
| `acquire` / `release` | The pair above | Reading or publishing across threads |
| `seq_cst` (the default) | Also one global order for all such operations | Not needed. A `seq_cst` store costs extra on x86 |

On x86, `acquire` and `release` compile to normal loads and stores, so they are free. The compiler still must not reorder them. ARM really does reorder, so a bug that stays hidden on your PC may appear there. ThreadSanitizer (chapter 11) finds these on any machine.

## False sharing

Only one core at a time can have the right to write a cache line. If `head` and `tail` sit on the same line, each write by one thread takes the line away from the other, even though they use different variables. This is **false sharing**, and it can make code many times slower.

`alignas(kNoShare)` puts them on separate lines. We use 128 bytes, not 64, because Intel CPUs often fetch lines in pairs.

## Cached indices: the best trick here

To check for "full", the writer needs `head`. But reading `head` pulls that line from the reader's core every time.

So the writer keeps its own old copy, `head_cache_`. An old `head` is always **safe**: the reader can only have moved forward, so there is at least as much room as we think. Only when the queue *looks* full do we read the real one.

One expensive read now covers many pushes.

## Spinning

A waiting thread runs a loop checking the queue (**busy polling**). It burns a full core, even with nothing to do. In return, it reacts in tens of nanoseconds, where waking a sleeping thread takes microseconds.

## Labs and exercises

`lab02_false_sharing`, `lab06_atomics_cost`, and `bench/bench_queue`.

1. **Break it:** change the `release` to `relaxed` and run the tests with ThreadSanitizer. Then run without it. Does the normal test notice?
2. **Change it:** delete both `alignas`. Run `bench_queue`.
3. **Think:** what breaks first if two threads push?

## Questions

1. Why may a thread read its own index with `relaxed`?
2. Why is an out-of-date `head_cache_` harmless?
3. Two threads write to different variables and both get slower. What is happening?
