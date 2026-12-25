# 15. The same code in a browser

The web page in `frontend/` runs our exchange. Not a copy in JavaScript: the same C++ files. This chapter shows how, and how we know that it is the same.

## WebAssembly

A C++ compiler normally writes instructions for one kind of CPU, such as x86. **WebAssembly** is an instruction set for a CPU that does not exist. Browsers translate it into instructions for the real one. **Emscripten** is a compiler that writes it.

A WebAssembly program gets one block of memory and can touch nothing else: no files, no sockets, no other memory. So a browser can run code from strangers.

That is why we cannot take everything along:

| Part | In the browser |
|---|---|
| Engine, order book, ITCH, packet repair, strategy, risk | The same code |
| `mmap` for the order pool | `calloc`, in a small `#if` |
| CPU cycle counter | The normal clock |
| Sockets, threads, journal file | Left out. Something simple takes their place |

Look at [mapped_array.hpp](../engine/include/le/memory/mapped_array.hpp) to see how small such a change is. It was easy because the engine never knew about sockets. That was decided long before anybody thought of a browser.

## Simulated time

On Linux, a packet needs time because the world is slow. In the page, we decide how long it needs.

This is called a **discrete-event simulation**. Everything that will happen waits in a queue together with its time:

```
now = 9:30:00.000
queue: [ .001 packet on cable A ] [ .002 order reaches the exchange ] [ .002 packet on cable B ]
```

The loop is short: take the earliest entry, set the clock to its time, do it, and that may add new entries. Losing a packet means not adding it.

It has a big advantage over real networks: **the same start gives the same run.** A failure that needs three lost packets and a crash in the right millisecond can be repeated as often as you like.

Find `next_time()` and `run_due()` in [simulator.hpp](../engine/include/le/demo/simulator.hpp).

## Does it really do the same?

We say "the same code", but compilers have bugs and platforms differ. In WebAssembly a pointer has 32 bits, not 64. So we check:

1. Run one fixed market: lost packets, an auction, a crash.
2. Turn the final state into one number, a **hash**. One different share gives another number.
3. The test on Linux and the test in the browser must both get the number written in [golden.hpp](../engine/include/le/demo/golden.hpp).

This is called a **golden test**. It works only because the engine reads no clock and no random numbers.

One trap: `std::uniform_int_distribution` may give different numbers with different standard libraries. The generator `std::mt19937_64` may not. So the simulated traders use the generator directly.

## Two workers, one page

JavaScript in a page has one main thread. It draws, and it reacts to clicks. If the C++ ran there, a slow moment in one would stop the other. So it runs in a **Web Worker**, a second thread that shares no memory with the page. They send messages to each other.

You know this design from chapter 7: one owner for each piece of data, and queues in between.

## Playing the past

The second tab plays a file of market messages. Watch out for a common mistake here. It is tempting to let our market maker "trade" in it and count the profit. But the people in that file never saw our orders. If our quote had really been there, they might have done something else.

So we count a trade only if the market went *past* our price, and we call it an estimate.

## Exercises

1. **Try it:** set both cables to 40% and watch "Times it had to wait". Then set only cable A to 60% and B to 0%. Why does every wait now last only about a millisecond?
2. **Break it:** change `kOrderDelay` in `simulator.hpp` from 2 to 3 milliseconds. Which test fails, and why is that right?
3. **Build it:** add a button that sends one order of 50,000 shares. How far does the price move, and does it come back?

## Questions

1. Why can the same commands give the same state on two very different machines?
2. What would go wrong if the C++ ran in the page's main thread?
3. Why is `std::mt19937_64` allowed, but not `std::uniform_int_distribution`?
4. Why is profit in a replay only an estimate?
