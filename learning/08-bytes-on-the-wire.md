# 8. Bytes on the wire

Code: [codec.hpp](../engine/include/le/itch/codec.hpp), [mold_udp.hpp](../engine/include/le/net/mold_udp.hpp), [order_entry.hpp](../engine/include/le/net/order_entry.hpp)

## Two kinds of traffic

| | Market data (exchange to everyone) | Orders (one client and the exchange) |
|:---|:---|:---|
| Transport | UDP | TCP |
| Why | One packet can reach many receivers. Nobody waits for a slow one | Must arrive, in order |
| Format | ITCH 5.0, the real Nasdaq format | Our own small binary format |

**TCP** resends lost data and keeps order. The price: if one packet is lost, everything after it waits (**head-of-line blocking**). **UDP** just sends. Packets may be lost, doubled or out of order, and we deal with it.

**Multicast** means the sender sends once and the network copies the packet to everyone who joined the group.

## ITCH: a feed of changes

ITCH does not send the book. It sends every *change*, and you build the book yourself.

| Type | Meaning |
|:---|:---|
| `R` | This number means this stock (the "stock locate") |
| `A`, `F` | New order: id, side, shares, price |
| `E`, `C` | Part of an order traded |
| `X` | Part of an order was cancelled |
| `D` | Order deleted |
| `U` | Order replaced by a new id |

Note that `E`, `X` and `D` carry only an order id. No price, no side. That is why the trader needs the hash map from chapter 5.

An `A` message is 36 bytes:

```
 0     1-2     3-4       5-10       11-18     19    20-23   24-31  32-35
'A'  locate  tracking  timestamp  order id  B or S  shares  stock  price
```

Every field is always in the same place, so parsing is just reading. There is no text and no searching for commas. That is the point of a binary format.

**Prices** are whole numbers of 1/10000 dollar: $150.25 is 1502500. Never use `double` for money that must compare exactly: 0.1 + 0.2 is not 0.3.

**Byte order:** ITCH is **big-endian** (biggest byte first). Your CPU is little-endian. Each number needs its bytes swapped, which is one cheap instruction. Our own order format is little-endian, so it needs no swap.

## MoldUDP64: numbering the messages

UDP loses packets, so how would you know? Each packet starts with:

```
session (10 bytes) | sequence number of the first message (8) | message count (2)
```

If you expect 501 and receive 505, then 501 to 504 are missing. That is a **gap**. You *must* handle it: if you miss one delete, your book is wrong for the rest of the day and you do not know it.

Three defences:

1. **Two copies.** The same packets go out on feed A and feed B. Use whichever comes first and ignore the other. Both feeds simply go into one `MoldReceiver`: the second copy has an old number, so it is a duplicate.
2. **Ask again.** If both are lost, request the missing messages over a separate UDP port. Packets that arrive early wait in a **reorder buffer** until the hole is filled. The simpler way is **go-back-N**: throw away everything after the gap and ask for all of it again. Our first version did that. [Decision 027](../docs/architecture/decisions/027-reorder-buffer.md) says why we changed it.
3. **Heartbeats.** What if the *last* packet is lost and then it goes quiet? Empty packets carry the next sequence number, so you still notice.

While there is a gap, the trader cancels its quotes. Not trading is better than trading on a wrong book.

## Never trust the bytes

Any program can send anything to your port. The parser checks the type, the exact length, and that price and size make sense, **before** using them. The fuzz test throws random bytes at it to be sure.

## TCP is a stream, not messages

If a client sends two 48-byte messages, `recv` may give you 30 bytes, then 66. The decoder must collect bytes until a full message is there. Most first socket programs get this wrong, because on one machine it nearly always works.

Two settings that matter: `TCP_NODELAY` turns off Nagle's algorithm, which holds back small packets to group them. **Nonblocking** sockets return at once when there is nothing to read.

## Batching without waiting

One packet per message is wasteful. Waiting to fill a packet adds delay. The answer is **natural batching**: put in everything that is ready *now*, and send as soon as there is nothing more. Quiet market: one message per packet, lowest delay. Busy market: full packets, best throughput. No timer needed.

## Exercises

1. **By hand:** write the 19 bytes of a delete message for order 258. Check with `encode_delete`.
2. **Run it:** start the exchange so that it drops packets (see `--help`) and watch the trader recover.
3. **Think:** the reorder buffer holds 4,096 messages. What should happen when the gap is larger? Check your answer in `Mold.AGapLargerThanTheBufferIsRepairedStepByStep`.

## Questions

1. Why UDP for prices and TCP for orders?
2. How do you notice that the very last packet was lost?
3. Why is parsing ITCH so much faster than parsing JSON?
