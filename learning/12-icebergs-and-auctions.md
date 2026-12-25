# 12. Icebergs and auctions

Code: [matching_engine.hpp](../engine/include/le/match/matching_engine.hpp), and the simple version in [reference_engine.hpp](../engine/include/le/baseline/reference_engine.hpp)

## Iceberg orders

You want to sell 10,000 shares. If everybody sees that, buyers wait for the price to fall. So you show only a small part, like the tip of an iceberg:

```
order: 10,000 shares, show 100

book shows:    100 @ $150.00
really there:  10,000 @ $150.00
```

When the visible 100 are sold, the next 100 appear. They get a **new order id** and go to the **back of the queue**. That is the price of hiding: only shares that everybody can see may keep a good place.

**How it is stored.** An order takes 32 bytes, so two fit in one cache line. Adding "hidden shares" to every order would destroy that, and nearly all orders are plain. So the hidden part is in a **second array** with the same slot numbers. A plain order never touches it.

This is a general idea: put data that is always used together in one place, and rarely used data somewhere else. It is called a **hot/cold split**.

**A trap: one order, endless work.** An iceberg of 1,000,000 shares that shows 1 at a time would need a million refills if one big order hits it. All others would wait. So an order may have at most 1,000 parts.

## Auctions

At the start of the day, thousands of orders arrive before anything may trade. Matching them one by one, in the order they came, would give wild prices.

Instead, the exchange collects orders without matching. The book may now be **crossed**: somebody bids more than somebody else asks. Then all of it trades at once, at **one price**. That moment is the **uncross**.

### Which price?

The one that trades the most shares. Example:

| Price | Buyers willing to pay this | Sellers willing to accept this | Can trade |
|:--|:--|:--|:--|
| $10.03 | 100 | 900 | 100 |
| $10.02 | 400 | 700 | 400 |
| **$10.01** | **600** | **500** | **500** |
| $10.00 | 800 | 200 | 200 |

A lower price brings more buyers and fewer sellers. What can trade is the smaller of the two. The best price here is $10.01.

If several prices trade equally much, more rules decide. They are in [decision 024](../docs/architecture/decisions/024-auctions.md). What matters is that the answer is always the same for the same book.

### How the code finds it

Trying every price would be slow. Instead, walk both sides from their best prices towards each other, and pair up shares until the prices no longer cross. This visits each level once. It is the two-pointer method you know from array problems.

Then the trades happen: best price first, oldest first, all at the auction price.

## What the public sees

In a normal trade, only the resting order was visible, so one message is enough. In an auction, **both** orders were in the book, so two messages go out, one for each. Forget one, and every trader's book is wrong from then on.

While a stock is in an auction, the trader does not quote. A crossed book has no useful "fair price".

## How we know it is right

The fast engine and the simple one get the same random orders, now with icebergs and auctions mixed in. Every event must be equal. See [chapter 11](11-proving-it-is-correct.md).

## Exercises

1. **By hand:** bids 300 @ $5.02 and 200 @ $5.00, asks 100 @ $4.99 and 300 @ $5.01. Which price trades the most? How many shares?
2. **Run it:** start the demo and look for "market operator" in the output.
3. **Break it:** let an iceberg keep its place in the queue after a refill. Which tests fail?

## Questions

1. Why does the next part of an iceberg go to the back of the queue?
2. Why is an auction better than normal matching at the start of the day?
3. Who gains when all trades happen at one price?
