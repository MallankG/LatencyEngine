# 024: Auctions

## Problem

When a day starts, or after a stock was stopped, many orders arrive at once. Normal matching would give the best prices to whoever is a microsecond faster, and the price would jump. In an **auction** the exchange first only collects orders. Then it trades all of them at **one** price, in one step. That step is called the **uncross**, because during the collecting the book may be crossed: buyers offer more than sellers ask.

We must choose the price, the partners, and what to do with rare cases.

## Options: which price

The price must give the largest number of traded shares. Often several prices do. Example: one buyer for 100 at $10.20, one seller for 100 at $9.90. Every price between them trades 100 shares.

| Option for equal prices | Good | Bad |
|---|---|---|
| Lowest price | Simplest | Always a gift to the buyers |
| Nearest to the last trade | Common on real exchanges; the price stays calm | The engine must store a price on every trade, on the hot path. There is no last trade on the first day |
| **Middle of the equal prices** | Fair to both sides; needs only the book | Ignores what the stock was worth before |

## Options: how to find it

| Option | Good | Bad |
|---|---|---|
| Try every price, count buyers and sellers each time | Obviously right | Slow: levels × levels |
| Build running totals for both sides, then compare | Fast | Needs memory for the totals |
| **Pair the best buyers with the best sellers until they no longer agree** | One pass, no memory | You must see why it is right (below) |

## Options: two orders of the same owner

| Option | Good | Bad |
|---|---|---|
| Prevent, as in normal matching | No trade with yourself | There is no "incoming" order to cancel. If both stay, the book stays crossed |
| **Allow** | One simple rule; the book is never crossed afterwards | A client can trade with itself |

## Choice

`StartAuction` and `Uncross` are commands for one stock. Only the exchange itself (`kOperator`) may send them. Everybody else gets `NotAllowed`. So does the operator who starts twice, or uncrosses when no auction is running.

**While collecting:** new limit orders, icebergs, cancels and replaces work, but nothing trades. The other order types are refused with `AuctionOnly`, because they are all about trading right now.

**The price**, in this order:

1. the most shares traded, hidden shares included;
2. the fewest shares left over at that price;
3. the middle of the prices that are still equal, rounded down to a cent.

**The trades:** best price first, then queue order, on both sides. Everybody trades at the one price. A hidden share trades after all visible shares at its own limit price, but before every worse price. When a tip runs out, the next one goes to the back, as in [023](023-iceberg-orders.md). When a buy tip and a sell tip run out in the same trade, the sell order is refilled first.

After the last trade comes `Uncrossed` with the price and the total. Both are 0 when nothing could trade. Then normal matching goes on.

## Why the pairing works

Line up the buyers from the highest price down, and the sellers from the lowest price up. Pair them while the buyer pays at least what the seller asks. Say the last good pair is a buyer at `hi` and a seller at `lo`.

- Every price from `lo` to `hi` suits all pairs. So all these prices trade the same number of shares.
- No price can trade more: the next buyer pays less than the next seller asks.

So `find_cross` in [matching_engine.hpp](../../../engine/include/le/match/matching_engine.hpp) needs only `lo`, `hi`, and the first shares without a partner on each side. Those shares decide rule 2: a price strictly between them leaves nobody over.

Two more details:

- The check "is there an auction?" costs one byte per stock and one branch for a new order. The matching loop itself has no extra check: during an auction its price limit is a value that no order can reach.
- Trading with yourself is a problem because it can fake a price. In an auction nobody chooses a partner, and all orders together make the price.

## Market data

| Event | ITCH messages |
|---|---|
| `AuctionStarted` | `H` with state `Q` (quotes only) |
| auction `Trade` | `C` for the sell order and `C` for the buy order, with the auction price and the same match number |
| `Uncrossed` | `Q` (cross trade: price and total), then `H` with state `T` (trading) |

In normal trading only one order of a trade is on the book. In an auction both are, so both need a message. The `C` messages are marked "not printable": a reader who adds up volume counts only the `Q`.

`MarketBook::trading(symbol)` tells a strategy whether the book is a normal one.

## What it costs us

- One uncross is one long command. While it runs, all other stocks wait: we have one matching thread ([009](009-single-threaded-matching.md)).
- `find_cross` looks at every order in the crossed levels, to add hidden shares. Then the trades look at them again.
- The total in `Uncrossed` is a 32-bit number. It stops at 4,294,967,295 shares.
- Clients see no expected price while the orders collect. Real exchanges publish one every few seconds (ITCH message `I`).

## When it would be the wrong choice

- If more buyers than sellers are left over at every equal price, many real exchanges take the **highest** equal price, because buyers push the price up. The middle ignores this pressure.
- If the stock already has a price, "nearest to the last trade" gives smaller jumps.
- If self-trades are forbidden without exception, the clients must cancel one side before the uncross.

## How to check it

- The rules are tests in [test_matching.cpp](../../../engine/tests/test_matching.cpp), from `Matching.DuringAnAuctionOrdersOnlyCollect` to `Matching.AnAuctionMayTradeTwoOrdersOfTheSameOwner`.
- The reference engine does it the slow way: it tries every price where something can change. `MatchingFuzz.Auctions` and `MatchingFuzz.TinyAuctions` compare the two.
- The tests also check that the book is never crossed outside an auction.
- `ItchEncode.*` in [test_itch.cpp](../../../engine/tests/test_itch.cpp) checks the messages byte by byte.
