# 3. How a market works

## The basics

- A **bid** is an offer to buy. An **ask** (or offer) is an offer to sell.
- The **best bid** is the highest one. The **best ask** is the lowest one. Together they are the **BBO** (best bid and offer).
- The **spread** is best ask minus best bid.
- A **tick** is the smallest price step. Here it is 1 cent for the matching engine.

```
          SELL side (asks)
 100.03   500 shares
 100.02   200 shares    <- best ask
 ------------------------  spread = 0.01
 100.01   300 shares    <- best bid
 100.00   900 shares
          BUY side (bids)
```

The full list is the **order book**. Two orders trade when a buyer will pay at least what a seller asks.

## Who goes first

**Price-time priority:**

1. The better price trades first.
2. At the same price, the older order trades first.

The order already in the book is the **maker**. The arriving one is the **taker**. The trade happens at the **maker's** price. If you bid 100.05 and someone is selling at 100.02, you pay 100.02.

Rule 2 is why speed matters: at the same price, being first in the queue means trading first.

## Order types

| Type | What it does | In the code |
|:---|:---|:---|
| Limit | Trade up to this price, leave the rest in the book | `OrdType::Limit` |
| Market | Trade at any price, never rest | `OrdType::Market` |
| IOC (immediate or cancel) | Trade what you can now, cancel the rest | `OrdType::Ioc` |
| FOK (fill or kill) | All of it now, or nothing | `OrdType::Fok` |
| Post-only | Only join the book. Reject if it would trade at once | `OrdType::PostOnly` |

## What a market maker does

A market maker keeps a bid and an ask in the book at the same time. If both trade, it earns the spread.

Its main danger is **being too slow**. News arrives, the real price jumps to 100.10, and your old ask at 100.02 is still there. Someone faster buys it and you lose 8 cents a share. This is **adverse selection**. So a market maker cares most about how quickly it can change its quotes. That time is **tick-to-trade**: from receiving market data to sending an order.

The second danger is **inventory**: buying a lot while the price falls. Our strategy moves both quotes down when it holds too many shares, so it becomes more likely to sell than buy.

## The microprice

The middle of 100.01 and 100.02 is 100.015. But suppose 9000 shares want to buy and only 100 want to sell. The price will probably go up. The **microprice** weighs each price by the size on the *other* side:

```
micro = (bid * ask_qty + ask * bid_qty) / (bid_qty + ask_qty)
      = (100.01 * 100 + 100.02 * 9000) / 9100
      = 100.0199
```

Close to the ask, as expected.

## What this project is not

The strategy exists to give the system real work. It has never been tested on a real market and makes no claim of profit.

## Questions

1. Bids: 300 @ 100.01 (older), 200 @ 100.01 (newer). A sell order for 400 @ 100.00 arrives. Who gets what, and at what price?
2. Why would a market maker use post-only orders?
3. The bid has 100 shares and the ask has 900. Is the microprice nearer the bid or the ask?
