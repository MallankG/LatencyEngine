# 4. The order book

Code: [side_ladder.hpp](../engine/include/le/book/side_ladder.hpp). This is the most important data structure in the project.

## What it must do

| Operation | How often |
|:---|:---|
| Find the best price | On every order |
| Add an order at the back of a price's queue | Very often |
| Remove an order from the middle of a queue | Very often (most orders are cancelled) |

## The textbook answer, and its problem

`std::map<Price, std::list<Order>>`. It is correct, and we use it as our reference ([reference_engine.hpp](../engine/include/le/baseline/reference_engine.hpp)). But each new price allocates memory, and each lookup follows pointers.

## Idea 1: use the price as an array index

Prices are whole ticks and most activity is near the best price. So keep an array where each slot is one tick:

```
index = (price - base) / tick        no search at all
```

## Idea 2: a bitmap to find the best price

When the best level empties, where is the next one? Scanning the array could be slow. So keep one bit per level: 1 means "has orders". Finding the best is then "find the highest 1 bit", which is one CPU instruction for 64 bits.

4096 levels need 64 words. Add a **summary** word where bit w says "word w is not zero":

```
summary   0 0 1 0 ... 1          highest set bit -> word 61
words[61] 0 ... 1 0 1 1          highest set bit -> bit 3
best index = 61 * 64 + 3
```

Two steps, always. No loop.

## Idea 3: a bigger key is always better

Best bid = highest price. Best ask = lowest price. That normally means two versions of everything, or an `if (buy)` everywhere. Instead, asks store `key = -price`. Now "best" means "highest key" on both sides, and one class serves both.

```
bid 100.01 -> key  1000100
ask 100.02 -> key -1000200      ask 100.03 -> key -1000300 (smaller = worse)
```

## Idea 4: a window that moves

An array for every possible price would be huge. So the array (the **hot window**) covers 4096 ticks, about $41, near the best price. Orders far away go to a small sorted vector (**cold**).

Three rules, called **invariants**, are always true between calls:

- **I1:** if this side has any orders, the hot window has some.
- **I2:** every cold price is worse than every price in the window.
- **I3:** a bit is 1 exactly when its level has orders.

I1 and I2 together mean: **the best price is always in the window**. So finding the best never has to look at cold.

What keeps them true:

| What happens | What we do |
|:---|:---|
| New price inside the window | Array access |
| New price below the window | Insert into cold |
| New price better than everything and outside | **Recenter** the window around it |
| The window empties but cold has orders | Recenter around the best cold price |

Recentering moves every level, so it is slow, but it should be rare. This is a common trade: make the usual case very fast, and accept a slower rare case. The weakness is that someone could cause it on purpose. See [SECURITY.md](../docs/SECURITY.md).

## The queue at each price

Orders at one price form a doubly linked list. Two changes from `std::list`:

- **Intrusive:** `prev` and `next` are inside `OrderNode`. No separate node, no extra allocation. If you have the order, you can unlink it in O(1).
- **Indices, not pointers:** 4 bytes instead of 8. This is part of how an order fits in 32 bytes.

## Sub-penny prices

US stocks under $1 can trade in steps of $0.0001. The first time such a price appears, the ladder switches that side to 1/100-cent rows (`refine`) and rebuilds. The matching engine only accepts whole cents. This is for reading real market data.

## Walk through it

Bids at 100.00 and 99.99. A sell for all of 100.00 arrives:

1. `best_key()`: summary, word, bit. Gives 100.00.
2. Take the `head` order, trade it, `remove` it.
3. The level's `head` is now 0, so clear its bit. If the word is now 0, clear the summary bit.
4. `best_key()` again: gives 99.99. Nothing was searched.

## Lab and exercises

Run `lab05_map_vs_ladder`.

1. **Break it:** comment out the `recenter` call in `remove`. Which test fails, and which invariant broke?
2. **Break it:** in `clear_bit`, never clear the summary bit. What happens in `best_index()`?
3. **Change it:** set `kWindow` to 512 (you must change the bitmap too). What gets faster? What gets slower?

## Questions

1. Why is the best price never in cold?
2. How does `offset()` check both ends of the window with one comparison?
3. When would `std::map` be the better choice?
